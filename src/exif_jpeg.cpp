#include "exif_jpeg.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <map>
#include <sstream>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace fotoexif {

namespace {

// TIFF data types
constexpr uint16_t TYPE_BYTE      = 1;
constexpr uint16_t TYPE_ASCII     = 2;
constexpr uint16_t TYPE_SHORT     = 3;
constexpr uint16_t TYPE_LONG      = 4;
constexpr uint16_t TYPE_RATIONAL  = 5;
constexpr uint16_t TYPE_SBYTE     = 6;
constexpr uint16_t TYPE_UNDEFINED = 7;
constexpr uint16_t TYPE_SSHORT    = 8;
constexpr uint16_t TYPE_SLONG     = 9;
constexpr uint16_t TYPE_SRATIONAL = 10;
constexpr uint16_t TYPE_FLOAT     = 11;
constexpr uint16_t TYPE_DOUBLE    = 12;

// IFD0 tags
constexpr uint16_t TAG_IMAGE_DESCRIPTION = 0x010E;
constexpr uint16_t TAG_MAKE              = 0x010F;
constexpr uint16_t TAG_MODEL             = 0x0110;
constexpr uint16_t TAG_ORIENTATION       = 0x0112;
constexpr uint16_t TAG_DATETIME          = 0x0132;
constexpr uint16_t TAG_ARTIST            = 0x013B;
constexpr uint16_t TAG_RATING            = 0x4746;
constexpr uint16_t TAG_RATING_PERCENT    = 0x4749;
constexpr uint16_t TAG_COPYRIGHT         = 0x8298;
constexpr uint16_t TAG_EXIF_IFD          = 0x8769;
constexpr uint16_t TAG_GPS_IFD           = 0x8825;
constexpr uint16_t TAG_XP_TITLE          = 0x9C9B;
constexpr uint16_t TAG_XP_COMMENT        = 0x9C9C;
constexpr uint16_t TAG_XP_AUTHOR         = 0x9C9D;
constexpr uint16_t TAG_XP_KEYWORDS       = 0x9C9E;
constexpr uint16_t TAG_XP_SUBJECT        = 0x9C9F;

// Exif SubIFD tags
constexpr uint16_t TAG_EXPOSURE_TIME     = 0x829A;
constexpr uint16_t TAG_F_NUMBER          = 0x829D;
constexpr uint16_t TAG_ISO_SPEED         = 0x8827;
constexpr uint16_t TAG_DATETIME_ORIG     = 0x9003;
constexpr uint16_t TAG_DATETIME_DIG      = 0x9004;
constexpr uint16_t TAG_FOCAL_LENGTH      = 0x920A;
constexpr uint16_t TAG_INTEROP_IFD       = 0xA005;

// IFD1 thumbnail tags
constexpr uint16_t TAG_JPEG_INTERCHANGE_FORMAT     = 0x0201;
constexpr uint16_t TAG_JPEG_INTERCHANGE_FORMAT_LEN = 0x0202;

size_t type_size(uint16_t type) {
    switch (type) {
        case TYPE_BYTE:
        case TYPE_ASCII:
        case TYPE_SBYTE:
        case TYPE_UNDEFINED: return 1;
        case TYPE_SHORT:
        case TYPE_SSHORT:    return 2;
        case TYPE_LONG:
        case TYPE_SLONG:
        case TYPE_FLOAT:     return 4;
        case TYPE_RATIONAL:
        case TYPE_SRATIONAL:
        case TYPE_DOUBLE:    return 8;
        default:             return 0;
    }
}

uint16_t read_u16(const uint8_t* p, bool le) {
    if (le) return static_cast<uint16_t>(p[0] | (p[1] << 8));
    return static_cast<uint16_t>((p[0] << 8) | p[1]);
}

uint32_t read_u32(const uint8_t* p, bool le) {
    if (le) {
        return static_cast<uint32_t>(p[0]) |
               (static_cast<uint32_t>(p[1]) << 8) |
               (static_cast<uint32_t>(p[2]) << 16) |
               (static_cast<uint32_t>(p[3]) << 24);
    }
    return (static_cast<uint32_t>(p[0]) << 24) |
           (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8) |
           static_cast<uint32_t>(p[3]);
}

void write_u16_le(std::vector<uint8_t>& buf, uint16_t v) {
    buf.push_back(static_cast<uint8_t>(v & 0xFF));
    buf.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
}

void write_u32_le(std::vector<uint8_t>& buf, uint32_t v) {
    buf.push_back(static_cast<uint8_t>(v & 0xFF));
    buf.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
    buf.push_back(static_cast<uint8_t>((v >> 16) & 0xFF));
    buf.push_back(static_cast<uint8_t>((v >> 24) & 0xFF));
}

void patch_u32_le(std::vector<uint8_t>& buf, size_t offset, uint32_t v) {
    buf[offset + 0] = static_cast<uint8_t>(v & 0xFF);
    buf[offset + 1] = static_cast<uint8_t>((v >> 8) & 0xFF);
    buf[offset + 2] = static_cast<uint8_t>((v >> 16) & 0xFF);
    buf[offset + 3] = static_cast<uint8_t>((v >> 24) & 0xFF);
}

std::string trim_nulls_and_spaces(const std::string& s) {
    size_t end = s.size();
    while (end > 0 && (s[end - 1] == '\0' || s[end - 1] == ' ' || s[end - 1] == '\r' || s[end - 1] == '\n')) {
        --end;
    }
    size_t start = 0;
    while (start < end && (s[start] == ' ' || s[start] == '\r' || s[start] == '\n')) {
        ++start;
    }
    return s.substr(start, end - start);
}

// Convert UTF-8 string to ASCII/Latin-1 best-effort for standard EXIF ASCII tags
// (Windows Explorer reads UTF-16LE XP* tags for full Unicode, while older tools read ASCII tags)
std::string utf8_to_ascii_fallback(const std::string& utf8) {
    std::string out;
    out.reserve(utf8.size());
    size_t i = 0;
    while (i < utf8.size()) {
        uint8_t c = static_cast<uint8_t>(utf8[i]);
        if (c < 0x80) {
            out.push_back(static_cast<char>(c));
            ++i;
        } else if ((c & 0xE0) == 0xC0 && i + 1 < utf8.size()) {
            uint32_t cp = ((c & 0x1F) << 6) | (static_cast<uint8_t>(utf8[i + 1]) & 0x3F);
            i += 2;
            switch (cp) {
                case 0x00E1: case 0x00E0: case 0x00E4: case 0x00E2: out.push_back('a'); break;
                case 0x00C1: case 0x00C0: case 0x00C4: case 0x00C2: out.push_back('A'); break;
                case 0x00E9: case 0x00E8: case 0x00EB: case 0x00EA: out.push_back('e'); break;
                case 0x00C9: case 0x00C8: case 0x00CB: case 0x00CA: out.push_back('E'); break;
                case 0x00ED: case 0x00EC: case 0x00EF: case 0x00EE: out.push_back('i'); break;
                case 0x00CD: case 0x00CC: case 0x00CF: case 0x00CE: out.push_back('I'); break;
                case 0x00F3: case 0x00F2: case 0x00F6: case 0x00F4: out.push_back('o'); break;
                case 0x00D3: case 0x00D2: case 0x00D6: case 0x00D4: out.push_back('O'); break;
                case 0x00FA: case 0x00F9: case 0x00FC: case 0x00FB: out.push_back('u'); break;
                case 0x00DA: case 0x00D9: case 0x00DC: case 0x00DB: out.push_back('U'); break;
                case 0x00F1: out.push_back('n'); break;
                case 0x00D1: out.push_back('N'); break;
                case 0x00A9: out += "(c)"; break;
                default: out.push_back('?'); break;
            }
        } else if ((c & 0xF0) == 0xE0 && i + 2 < utf8.size()) {
            i += 3;
            out.push_back('?');
        } else if ((c & 0xF8) == 0xF0 && i + 3 < utf8.size()) {
            i += 4;
            out.push_back('?');
        } else {
            ++i;
        }
    }
    return out;
}

struct IfdEntry {
    uint16_t tag = 0;
    uint16_t type = 0;
    uint32_t count = 0;
    std::vector<uint8_t> data; // Always normalized to Little-Endian!
};

using IfdMap = std::map<uint16_t, IfdEntry>;

std::vector<uint8_t> normalize_entry_data_to_le(const uint8_t* raw, uint16_t type, uint32_t count, bool src_le) {
    size_t elem = type_size(type);
    size_t total = elem * count;
    std::vector<uint8_t> out(total);
    if (total == 0) return out;
    if (src_le || elem == 1) {
        std::memcpy(out.data(), raw, total);
        return out;
    }
    if (type == TYPE_RATIONAL || type == TYPE_SRATIONAL) {
        for (uint32_t i = 0; i < count; ++i) {
            const uint8_t* s = raw + i * 8;
            uint8_t* d = out.data() + i * 8;
            d[0] = s[3]; d[1] = s[2]; d[2] = s[1]; d[3] = s[0];
            d[4] = s[7]; d[5] = s[6]; d[6] = s[5]; d[7] = s[4];
        }
        return out;
    }
    for (uint32_t i = 0; i < count; ++i) {
        const uint8_t* s = raw + i * elem;
        uint8_t* d = out.data() + i * elem;
        for (size_t b = 0; b < elem; ++b) {
            d[b] = s[elem - 1 - b];
        }
    }
    return out;
}

bool parse_ifd(const uint8_t* tiff, size_t tiff_size, uint32_t ifd_offset, bool le,
               IfdMap& out_map, uint32_t* next_ifd_out = nullptr) {
    if (ifd_offset + 2 > tiff_size) return false;
    uint16_t count = read_u16(tiff + ifd_offset, le);
    size_t entries_end = static_cast<size_t>(ifd_offset) + 2 + static_cast<size_t>(count) * 12;
    if (entries_end + 4 > tiff_size) return false;

    for (uint16_t i = 0; i < count; ++i) {
        const uint8_t* ep = tiff + ifd_offset + 2 + i * 12;
        uint16_t tag = read_u16(ep, le);
        uint16_t type = read_u16(ep + 2, le);
        uint32_t cnt = read_u32(ep + 4, le);
        size_t elem = type_size(type);
        if (elem == 0) continue;
        uint64_t byte_len = static_cast<uint64_t>(elem) * cnt;
        if (byte_len > tiff_size) continue;

        const uint8_t* val_ptr = nullptr;
        if (byte_len <= 4) {
            val_ptr = ep + 8;
        } else {
            uint32_t val_off = read_u32(ep + 8, le);
            if (static_cast<uint64_t>(val_off) + byte_len > tiff_size) continue;
            val_ptr = tiff + val_off;
        }

        IfdEntry entry;
        entry.tag = tag;
        entry.type = type;
        entry.count = cnt;
        entry.data = normalize_entry_data_to_le(val_ptr, type, cnt, le);
        out_map[tag] = std::move(entry);
    }

    if (next_ifd_out) {
        *next_ifd_out = read_u32(tiff + entries_end, le);
    }
    return true;
}

std::string get_ascii_tag(const IfdMap& m, uint16_t tag) {
    auto it = m.find(tag);
    if (it == m.end() || it->second.data.empty()) return "";
    std::string s(reinterpret_cast<const char*>(it->second.data.data()), it->second.data.size());
    return trim_nulls_and_spaces(s);
}

std::string get_xp_tag(const IfdMap& m, uint16_t tag) {
    auto it = m.find(tag);
    if (it == m.end() || it->second.data.size() < 2) return "";
    return trim_nulls_and_spaces(utf16le_bytes_to_utf8(it->second.data.data(), it->second.data.size()));
}

uint32_t get_uint_tag(const IfdMap& m, uint16_t tag, uint32_t def_val = 0) {
    auto it = m.find(tag);
    if (it == m.end()) return def_val;
    const auto& e = it->second;
    if (e.type == TYPE_SHORT && e.data.size() >= 2) {
        return read_u16(e.data.data(), true);
    }
    if (e.type == TYPE_LONG && e.data.size() >= 4) {
        return read_u32(e.data.data(), true);
    }
    return def_val;
}

bool get_rational_tag(const IfdMap& m, uint16_t tag, uint32_t& num, uint32_t& den) {
    auto it = m.find(tag);
    if (it == m.end() || it->second.type != TYPE_RATIONAL || it->second.data.size() < 8) return false;
    num = read_u32(it->second.data.data(), true);
    den = read_u32(it->second.data.data() + 4, true);
    return den != 0;
}

void set_ascii_tag(IfdMap& m, uint16_t tag, const std::string& val) {
    if (val.empty()) {
        m.erase(tag);
        return;
    }
    IfdEntry e;
    e.tag = tag;
    e.type = TYPE_ASCII;
    e.data.assign(val.begin(), val.end());
    e.data.push_back(0);
    e.count = static_cast<uint32_t>(e.data.size());
    m[tag] = std::move(e);
}

void set_xp_tag(IfdMap& m, uint16_t tag, const std::string& utf8) {
    if (utf8.empty()) {
        m.erase(tag);
        return;
    }
    IfdEntry e;
    e.tag = tag;
    e.type = TYPE_BYTE;
    e.data = utf8_to_utf16le_bytes(utf8, true);
    e.count = static_cast<uint32_t>(e.data.size());
    m[tag] = std::move(e);
}

void set_short_tag(IfdMap& m, uint16_t tag, uint16_t val) {
    IfdEntry e;
    e.tag = tag;
    e.type = TYPE_SHORT;
    e.count = 1;
    e.data = {static_cast<uint8_t>(val & 0xFF), static_cast<uint8_t>((val >> 8) & 0xFF)};
    m[tag] = std::move(e);
}

void set_long_tag(IfdMap& m, uint16_t tag, uint32_t val) {
    IfdEntry e;
    e.tag = tag;
    e.type = TYPE_LONG;
    e.count = 1;
    e.data = {
        static_cast<uint8_t>(val & 0xFF),
        static_cast<uint8_t>((val >> 8) & 0xFF),
        static_cast<uint8_t>((val >> 16) & 0xFF),
        static_cast<uint8_t>((val >> 24) & 0xFF)
    };
    m[tag] = std::move(e);
}

// Finds Exif APP1 segment inside JPEG buffer.
// Returns true if found, setting seg_start (index of 0xFF 0xE1), seg_total_len (including 0xFF 0xE1 + 2-byte len + payload),
// and tiff_start/tiff_len pointing to the TIFF header inside the APP1 segment.
bool find_exif_app1(const uint8_t* data, size_t size,
                    size_t& seg_start, size_t& seg_total_len,
                    size_t& tiff_start, size_t& tiff_len) {
    if (size < 4 || data[0] != 0xFF || data[1] != 0xD8) return false;
    size_t pos = 2;
    while (pos + 4 <= size) {
        if (data[pos] != 0xFF) return false;
        while (pos < size && data[pos] == 0xFF) ++pos;
        if (pos >= size) return false;
        uint8_t marker = data[pos++];
        if (marker == 0xDA || marker == 0xD9) {
            return false; // Reached Start of Scan or End of Image
        }
        if (marker == 0x01 || (marker >= 0xD0 && marker <= 0xD7)) {
            continue; // Standalone markers
        }
        if (pos + 2 > size) return false;
        uint16_t len = static_cast<uint16_t>((data[pos] << 8) | data[pos + 1]);
        if (len < 2) return false;
        size_t payload_start = pos + 2;
        size_t payload_len = len - 2;
        if (marker == 0xE1 && payload_len >= 14 && payload_start + payload_len <= size) {
            if (std::memcmp(data + payload_start, "Exif\0\0", 6) == 0) {
                seg_start = pos - 2;
                seg_total_len = 2 + len;
                tiff_start = payload_start + 6;
                tiff_len = payload_len - 6;
                return true;
            }
        }
        pos = payload_start + payload_len;
    }
    return false;
}

struct SerializedIfdSlot {
    size_t entry_offset_pos = 0; // Where to patch the 4-byte offset if needed
};

// Serializes an IFD into `out` starting at current `out.size()`.
// Returns the byte offset of the `next_ifd_offset` field so caller can patch it.
size_t serialize_ifd_le(std::vector<uint8_t>& out, const IfdMap& m,
                        std::map<uint16_t, size_t>* ptr_patch_positions = nullptr) {
    write_u16_le(out, static_cast<uint16_t>(m.size()));
    std::vector<std::pair<size_t, const IfdEntry*>> overflow_entries;

    for (const auto& kv : m) {
        const IfdEntry& e = kv.second;
        write_u16_le(out, e.tag);
        write_u16_le(out, e.type);
        write_u32_le(out, e.count);

        size_t val_pos = out.size();
        if (ptr_patch_positions &&
            (e.tag == TAG_EXIF_IFD || e.tag == TAG_GPS_IFD || e.tag == TAG_INTEROP_IFD ||
             e.tag == TAG_JPEG_INTERCHANGE_FORMAT)) {
            (*ptr_patch_positions)[e.tag] = val_pos;
        }

        if (e.data.size() <= 4) {
            for (size_t i = 0; i < 4; ++i) {
                out.push_back(i < e.data.size() ? e.data[i] : 0);
            }
        } else {
            overflow_entries.push_back({val_pos, &e});
            write_u32_le(out, 0); // Placeholder offset
        }
    }

    size_t next_ifd_pos = out.size();
    write_u32_le(out, 0); // Next IFD offset placeholder

    for (const auto& item : overflow_entries) {
        if (out.size() & 1) out.push_back(0); // Word-align
        uint32_t data_off = static_cast<uint32_t>(out.size());
        patch_u32_le(out, item.first, data_off);
        out.insert(out.end(), item.second->data.begin(), item.second->data.end());
    }
    if (out.size() & 1) out.push_back(0);
    return next_ifd_pos;
}

std::vector<uint8_t> build_tiff_le(const IfdMap& ifd0_in,
                                   const IfdMap& exif_ifd_in,
                                   const IfdMap& gps_ifd,
                                   const IfdMap& interop_ifd,
                                   const IfdMap& ifd1_in,
                                   const std::vector<uint8_t>& thumb_bytes,
                                   bool include_thumbnail) {
    IfdMap ifd0 = ifd0_in;
    IfdMap exif_ifd = exif_ifd_in;

    if (!interop_ifd.empty()) {
        set_long_tag(exif_ifd, TAG_INTEROP_IFD, 0);
    } else {
        exif_ifd.erase(TAG_INTEROP_IFD);
    }

    if (!exif_ifd.empty()) {
        set_long_tag(ifd0, TAG_EXIF_IFD, 0);
    } else {
        ifd0.erase(TAG_EXIF_IFD);
    }

    if (!gps_ifd.empty()) {
        set_long_tag(ifd0, TAG_GPS_IFD, 0);
    } else {
        ifd0.erase(TAG_GPS_IFD);
    }

    std::vector<uint8_t> tiff;
    tiff.reserve(4096);
    // TIFF Header: "II", 42, offset to IFD0 = 8
    tiff.push_back('I');
    tiff.push_back('I');
    write_u16_le(tiff, 42);
    write_u32_le(tiff, 8);

    std::map<uint16_t, size_t> ifd0_ptrs;
    size_t ifd0_next_pos = serialize_ifd_le(tiff, ifd0, &ifd0_ptrs);

    if (!exif_ifd.empty()) {
        uint32_t exif_off = static_cast<uint32_t>(tiff.size());
        patch_u32_le(tiff, ifd0_ptrs[TAG_EXIF_IFD], exif_off);
        std::map<uint16_t, size_t> exif_ptrs;
        serialize_ifd_le(tiff, exif_ifd, &exif_ptrs);

        if (!interop_ifd.empty()) {
            uint32_t interop_off = static_cast<uint32_t>(tiff.size());
            patch_u32_le(tiff, exif_ptrs[TAG_INTEROP_IFD], interop_off);
            serialize_ifd_le(tiff, interop_ifd);
        }
    }

    if (!gps_ifd.empty()) {
        uint32_t gps_off = static_cast<uint32_t>(tiff.size());
        patch_u32_le(tiff, ifd0_ptrs[TAG_GPS_IFD], gps_off);
        serialize_ifd_le(tiff, gps_ifd);
    }

    if (include_thumbnail && !ifd1_in.empty() && !thumb_bytes.empty()) {
        IfdMap ifd1 = ifd1_in;
        set_long_tag(ifd1, TAG_JPEG_INTERCHANGE_FORMAT, 0);
        set_long_tag(ifd1, TAG_JPEG_INTERCHANGE_FORMAT_LEN, static_cast<uint32_t>(thumb_bytes.size()));

        uint32_t ifd1_off = static_cast<uint32_t>(tiff.size());
        patch_u32_le(tiff, ifd0_next_pos, ifd1_off);

        std::map<uint16_t, size_t> ifd1_ptrs;
        serialize_ifd_le(tiff, ifd1, &ifd1_ptrs);

        uint32_t thumb_off = static_cast<uint32_t>(tiff.size());
        patch_u32_le(tiff, ifd1_ptrs[TAG_JPEG_INTERCHANGE_FORMAT], thumb_off);
        tiff.insert(tiff.end(), thumb_bytes.begin(), thumb_bytes.end());
    }

    return tiff;
}

#ifdef _WIN32
std::wstring utf8_to_wide(const std::string& utf8) {
    if (utf8.empty()) return L"";
    int n = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
    if (n <= 0) return L"";
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), &w[0], n);
    return w;
}
#endif

bool read_file_bytes(const std::string& path_utf8, std::vector<uint8_t>& out, size_t max_bytes = 0) {
#ifdef _WIN32
    std::wstring wpath = utf8_to_wide(path_utf8);
    FILE* f = _wfopen(wpath.c_str(), L"rb");
#else
    FILE* f = std::fopen(path_utf8.c_str(), "rb");
#endif
    if (!f) return false;
    std::fseek(f, 0, SEEK_END);
    long sz = std::ftell(f);
    std::fseek(f, 0, SEEK_SET);
    if (sz <= 0) {
        std::fclose(f);
        return false;
    }
    size_t to_read = static_cast<size_t>(sz);
    if (max_bytes > 0 && to_read > max_bytes) to_read = max_bytes;
    out.resize(to_read);
    size_t n = std::fread(out.data(), 1, to_read, f);
    std::fclose(f);
    out.resize(n);
    return n > 0;
}

bool write_file_atomic(const std::string& path_utf8, const std::vector<uint8_t>& data, std::string& error_msg) {
    std::string tmp_path = path_utf8 + ".fotoexif.tmp";
#ifdef _WIN32
    std::wstring wtmp = utf8_to_wide(tmp_path);
    std::wstring wdst = utf8_to_wide(path_utf8);
    FILE* f = _wfopen(wtmp.c_str(), L"wb");
    if (!f) {
        error_msg = "No se pudo crear archivo temporal (verifica permisos o si es de solo lectura).";
        return false;
    }
    size_t written = std::fwrite(data.data(), 1, data.size(), f);
    std::fflush(f);
    std::fclose(f);
    if (written != data.size()) {
        DeleteFileW(wtmp.c_str());
        error_msg = "Error al escribir datos en disco (espacio insuficiente).";
        return false;
    }
    if (!MoveFileExW(wtmp.c_str(), wdst.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(wtmp.c_str());
        error_msg = "No se pudo reemplazar el archivo original (puede estar abierto en otra app o ser de solo lectura).";
        return false;
    }
    return true;
#else
    FILE* f = std::fopen(tmp_path.c_str(), "wb");
    if (!f) {
        error_msg = "No se pudo crear archivo temporal.";
        return false;
    }
    size_t written = std::fwrite(data.data(), 1, data.size(), f);
    std::fflush(f);
    std::fclose(f);
    if (written != data.size()) {
        std::remove(tmp_path.c_str());
        error_msg = "Error al escribir datos en disco.";
        return false;
    }
    if (std::rename(tmp_path.c_str(), path_utf8.c_str()) != 0) {
        std::remove(tmp_path.c_str());
        error_msg = "No se pudo reemplazar el archivo original.";
        return false;
    }
    return true;
#endif
}

} // namespace

std::vector<uint8_t> utf8_to_utf16le_bytes(const std::string& utf8, bool null_terminate) {
    std::vector<uint8_t> out;
    out.reserve((utf8.size() + 1) * 2);
    size_t i = 0;
    while (i < utf8.size()) {
        uint32_t cp = 0;
        uint8_t c = static_cast<uint8_t>(utf8[i]);
        if (c < 0x80) {
            cp = c;
            ++i;
        } else if ((c & 0xE0) == 0xC0 && i + 1 < utf8.size()) {
            cp = ((c & 0x1F) << 6) | (static_cast<uint8_t>(utf8[i + 1]) & 0x3F);
            i += 2;
        } else if ((c & 0xF0) == 0xE0 && i + 2 < utf8.size()) {
            cp = ((c & 0x0F) << 12) |
                 ((static_cast<uint8_t>(utf8[i + 1]) & 0x3F) << 6) |
                 (static_cast<uint8_t>(utf8[i + 2]) & 0x3F);
            i += 3;
        } else if ((c & 0xF8) == 0xF0 && i + 3 < utf8.size()) {
            cp = ((c & 0x07) << 18) |
                 ((static_cast<uint8_t>(utf8[i + 1]) & 0x3F) << 12) |
                 ((static_cast<uint8_t>(utf8[i + 2]) & 0x3F) << 6) |
                 (static_cast<uint8_t>(utf8[i + 3]) & 0x3F);
            i += 4;
        } else {
            ++i;
            continue;
        }

        if (cp <= 0xFFFF) {
            out.push_back(static_cast<uint8_t>(cp & 0xFF));
            out.push_back(static_cast<uint8_t>((cp >> 8) & 0xFF));
        } else {
            cp -= 0x10000;
            uint16_t hi = static_cast<uint16_t>(0xD800 + (cp >> 10));
            uint16_t lo = static_cast<uint16_t>(0xDC00 + (cp & 0x3FF));
            out.push_back(static_cast<uint8_t>(hi & 0xFF));
            out.push_back(static_cast<uint8_t>((hi >> 8) & 0xFF));
            out.push_back(static_cast<uint8_t>(lo & 0xFF));
            out.push_back(static_cast<uint8_t>((lo >> 8) & 0xFF));
        }
    }
    if (null_terminate) {
        out.push_back(0);
        out.push_back(0);
    }
    return out;
}

std::string utf16le_bytes_to_utf8(const uint8_t* bytes, size_t byte_len) {
    std::string out;
    out.reserve(byte_len);
    size_t i = 0;
    while (i + 1 < byte_len) {
        uint16_t u1 = static_cast<uint16_t>(bytes[i] | (bytes[i + 1] << 8));
        i += 2;
        if (u1 == 0) break;
        uint32_t cp = u1;
        if (u1 >= 0xD800 && u1 <= 0xDBFF && i + 1 < byte_len) {
            uint16_t u2 = static_cast<uint16_t>(bytes[i] | (bytes[i + 1] << 8));
            if (u2 >= 0xDC00 && u2 <= 0xDFFF) {
                cp = 0x10000 + (((u1 - 0xD800) << 10) | (u2 - 0xDC00));
                i += 2;
            }
        }
        if (cp < 0x80) {
            out.push_back(static_cast<char>(cp));
        } else if (cp < 0x800) {
            out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else if (cp < 0x10000) {
            out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else {
            out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        }
    }
    return out;
}

std::string normalize_exif_date(const std::string& input) {
    std::string s = trim_nulls_and_spaces(input);
    if (s.empty()) return "";
    // Extract digits
    std::vector<int> nums;
    int cur = -1;
    for (char c : s) {
        if (c >= '0' && c <= '9') {
            if (cur < 0) cur = 0;
            cur = cur * 10 + (c - '0');
        } else if (cur >= 0) {
            nums.push_back(cur);
            cur = -1;
        }
    }
    if (cur >= 0) nums.push_back(cur);
    if (nums.size() < 3) return s;

    int y = nums[0], mo = nums[1], d = nums[2];
    // Support DD/MM/YYYY if first number <= 31 and third >= 1000
    if (y <= 31 && d >= 1000) {
        std::swap(y, d);
    }
    int hh = nums.size() > 3 ? nums[3] : 0;
    int mm = nums.size() > 4 ? nums[4] : 0;
    int ss = nums.size() > 5 ? nums[5] : 0;

    char buf[32];
    std::snprintf(buf, sizeof(buf), "%04d:%02d:%02d %02d:%02d:%02d",
                  std::clamp(y, 1900, 9999),
                  std::clamp(mo, 1, 12),
                  std::clamp(d, 1, 31),
                  std::clamp(hh, 0, 23),
                  std::clamp(mm, 0, 59),
                  std::clamp(ss, 0, 59));
    return std::string(buf);
}

bool read_exif_from_memory(const uint8_t* data, size_t size, ExifData& out) {
    out = ExifData{};
    size_t seg_start = 0, seg_total_len = 0, tiff_start = 0, tiff_len = 0;
    if (!find_exif_app1(data, size, seg_start, seg_total_len, tiff_start, tiff_len)) {
        return false;
    }
    if (tiff_len < 8) return false;

    const uint8_t* tiff = data + tiff_start;
    bool le = false;
    if (tiff[0] == 'I' && tiff[1] == 'I') le = true;
    else if (tiff[0] == 'M' && tiff[1] == 'M') le = false;
    else return false;

    if (read_u16(tiff + 2, le) != 42) return false;
    uint32_t ifd0_off = read_u32(tiff + 4, le);

    IfdMap ifd0;
    if (!parse_ifd(tiff, tiff_len, ifd0_off, le, ifd0)) return false;

    out.has_exif = true;

    // Prefer Windows UTF-16LE XP* tags for full Spanish/Unicode fidelity, fallback to ASCII
    out.author = get_xp_tag(ifd0, TAG_XP_AUTHOR);
    if (out.author.empty()) out.author = get_ascii_tag(ifd0, TAG_ARTIST);

    out.title = get_xp_tag(ifd0, TAG_XP_TITLE);
    if (out.title.empty()) out.title = get_ascii_tag(ifd0, TAG_IMAGE_DESCRIPTION);

    out.keywords = get_xp_tag(ifd0, TAG_XP_KEYWORDS);
    out.comments = get_xp_tag(ifd0, TAG_XP_COMMENT);
    out.copyright = get_ascii_tag(ifd0, TAG_COPYRIGHT);

    uint32_t r = get_uint_tag(ifd0, TAG_RATING, 0);
    if (r >= 1 && r <= 5) {
        out.rating = static_cast<int>(r);
    } else {
        uint32_t rp = get_uint_tag(ifd0, TAG_RATING_PERCENT, 0);
        if (rp >= 88) out.rating = 5;
        else if (rp >= 63) out.rating = 4;
        else if (rp >= 38) out.rating = 3;
        else if (rp >= 13) out.rating = 2;
        else if (rp >= 1) out.rating = 1;
    }

    out.camera_make = get_ascii_tag(ifd0, TAG_MAKE);
    out.camera_model = get_ascii_tag(ifd0, TAG_MODEL);
    out.orientation = static_cast<uint16_t>(get_uint_tag(ifd0, TAG_ORIENTATION, 1));
    if (out.orientation < 1 || out.orientation > 8) out.orientation = 1;

    out.date_taken = get_ascii_tag(ifd0, TAG_DATETIME);

    uint32_t exif_off = get_uint_tag(ifd0, TAG_EXIF_IFD, 0);
    if (exif_off > 0 && exif_off < tiff_len) {
        IfdMap exif_ifd;
        if (parse_ifd(tiff, tiff_len, exif_off, le, exif_ifd)) {
            std::string dto = get_ascii_tag(exif_ifd, TAG_DATETIME_ORIG);
            if (!dto.empty()) {
                out.date_taken = dto;
            } else {
                std::string dtd = get_ascii_tag(exif_ifd, TAG_DATETIME_DIG);
                if (!dtd.empty()) out.date_taken = dtd;
            }

            uint32_t num = 0, den = 0;
            if (get_rational_tag(exif_ifd, TAG_EXPOSURE_TIME, num, den) && num > 0) {
                std::ostringstream oss;
                if (num < den) {
                    int inv = static_cast<int>(std::round(static_cast<double>(den) / num));
                    oss << "1/" << inv << " s";
                } else {
                    oss << std::fixed << std::setprecision(1) << (static_cast<double>(num) / den) << " s";
                }
                out.exposure_time = oss.str();
            }
            if (get_rational_tag(exif_ifd, TAG_F_NUMBER, num, den) && num > 0) {
                std::ostringstream oss;
                oss << "f/" << std::fixed << std::setprecision(1) << (static_cast<double>(num) / den);
                out.f_number = oss.str();
            }
            uint32_t iso_val = get_uint_tag(exif_ifd, TAG_ISO_SPEED, 0);
            if (iso_val > 0) {
                out.iso = "ISO " + std::to_string(iso_val);
            }
            if (get_rational_tag(exif_ifd, TAG_FOCAL_LENGTH, num, den) && num > 0) {
                std::ostringstream oss;
                oss << static_cast<int>(std::round(static_cast<double>(num) / den)) << " mm";
                out.focal_length = oss.str();
            }
        }
    }

    return true;
}

bool read_exif_from_file(const std::string& path_utf8, ExifData& out) {
    out = ExifData{};
    std::vector<uint8_t> header;
    // Read up to 128 KB (EXIF APP1 max size is 64 KB; usually right after SOI/APP0)
    if (!read_file_bytes(path_utf8, header, 131072)) {
        return false;
    }
    return read_exif_from_memory(header.data(), header.size(), out);
}

bool patch_jpeg_exif_in_memory(const std::vector<uint8_t>& input_jpeg,
                               const ExifPatch& patch,
                               std::vector<uint8_t>& output_jpeg,
                               std::string& error_msg) {
    if (input_jpeg.size() < 4 || input_jpeg[0] != 0xFF || input_jpeg[1] != 0xD8) {
        error_msg = "El archivo no es un JPEG válido (solo JPEG/JPG soporta edición EXIF sin pérdida).";
        return false;
    }

    size_t seg_start = 0, seg_total_len = 0, tiff_start = 0, tiff_len = 0;
    bool had_exif = find_exif_app1(input_jpeg.data(), input_jpeg.size(),
                                   seg_start, seg_total_len, tiff_start, tiff_len);

    IfdMap ifd0, exif_ifd, gps_ifd, interop_ifd, ifd1;
    std::vector<uint8_t> thumb_bytes;

    if (had_exif && tiff_len >= 8) {
        const uint8_t* tiff = input_jpeg.data() + tiff_start;
        bool le = (tiff[0] == 'I' && tiff[1] == 'I');
        bool be = (tiff[0] == 'M' && tiff[1] == 'M');
        if ((le || be) && read_u16(tiff + 2, le) == 42) {
            uint32_t ifd0_off = read_u32(tiff + 4, le);
            uint32_t ifd1_off = 0;
            if (parse_ifd(tiff, tiff_len, ifd0_off, le, ifd0, &ifd1_off)) {
                uint32_t exif_off = get_uint_tag(ifd0, TAG_EXIF_IFD, 0);
                if (exif_off > 0 && exif_off < tiff_len) {
                    if (parse_ifd(tiff, tiff_len, exif_off, le, exif_ifd)) {
                        uint32_t interop_off = get_uint_tag(exif_ifd, TAG_INTEROP_IFD, 0);
                        if (interop_off > 0 && interop_off < tiff_len) {
                            parse_ifd(tiff, tiff_len, interop_off, le, interop_ifd);
                        }
                    }
                }
                uint32_t gps_off = get_uint_tag(ifd0, TAG_GPS_IFD, 0);
                if (gps_off > 0 && gps_off < tiff_len) {
                    parse_ifd(tiff, tiff_len, gps_off, le, gps_ifd);
                }
                if (ifd1_off > 0 && ifd1_off < tiff_len) {
                    if (parse_ifd(tiff, tiff_len, ifd1_off, le, ifd1)) {
                        uint32_t toff = get_uint_tag(ifd1, TAG_JPEG_INTERCHANGE_FORMAT, 0);
                        uint32_t tlen = get_uint_tag(ifd1, TAG_JPEG_INTERCHANGE_FORMAT_LEN, 0);
                        if (toff > 0 && tlen > 0 && static_cast<uint64_t>(toff) + tlen <= tiff_len) {
                            thumb_bytes.assign(tiff + toff, tiff + toff + tlen);
                        }
                    }
                }
            }
        }
    }

    // Apply patch fields
    if (patch.author.has_value()) {
        std::string v = trim_nulls_and_spaces(*patch.author);
        set_xp_tag(ifd0, TAG_XP_AUTHOR, v);
        set_ascii_tag(ifd0, TAG_ARTIST, utf8_to_ascii_fallback(v));
    }
    if (patch.title.has_value()) {
        std::string v = trim_nulls_and_spaces(*patch.title);
        set_xp_tag(ifd0, TAG_XP_TITLE, v);
        set_ascii_tag(ifd0, TAG_IMAGE_DESCRIPTION, utf8_to_ascii_fallback(v));
    }
    if (patch.keywords.has_value()) {
        std::string v = trim_nulls_and_spaces(*patch.keywords);
        set_xp_tag(ifd0, TAG_XP_KEYWORDS, v);
    }
    if (patch.comments.has_value()) {
        std::string v = trim_nulls_and_spaces(*patch.comments);
        set_xp_tag(ifd0, TAG_XP_COMMENT, v);
    }
    if (patch.copyright.has_value()) {
        std::string v = trim_nulls_and_spaces(*patch.copyright);
        set_ascii_tag(ifd0, TAG_COPYRIGHT, utf8_to_ascii_fallback(v));
    }
    if (patch.date_taken.has_value()) {
        std::string norm = normalize_exif_date(*patch.date_taken);
        set_ascii_tag(ifd0, TAG_DATETIME, norm);
        set_ascii_tag(exif_ifd, TAG_DATETIME_ORIG, norm);
        set_ascii_tag(exif_ifd, TAG_DATETIME_DIG, norm);
    }
    if (patch.rating.has_value()) {
        int r = std::clamp(*patch.rating, 0, 5);
        if (r == 0) {
            ifd0.erase(TAG_RATING);
            ifd0.erase(TAG_RATING_PERCENT);
        } else {
            static constexpr uint16_t kPercent[6] = {0, 1, 25, 50, 75, 99};
            set_short_tag(ifd0, TAG_RATING, static_cast<uint16_t>(r));
            set_short_tag(ifd0, TAG_RATING_PERCENT, kPercent[r]);
        }
    }
    if (patch.orientation.has_value()) {
        uint16_t o = *patch.orientation;
        if (o >= 1 && o <= 8) {
            set_short_tag(ifd0, TAG_ORIENTATION, o);
        }
    }

    // Serialize TIFF; drop embedded EXIF thumbnail only if total APP1 would exceed 65533 bytes
    std::vector<uint8_t> tiff_out = build_tiff_le(ifd0, exif_ifd, gps_ifd, interop_ifd, ifd1, thumb_bytes, true);
    if (tiff_out.size() + 8 > 65535) {
        tiff_out = build_tiff_le(ifd0, exif_ifd, gps_ifd, interop_ifd, ifd1, thumb_bytes, false);
    }
    if (tiff_out.size() + 8 > 65535) {
        error_msg = "Los metadatos EXIF exceden el límite de 64 KB del formato JPEG.";
        return false;
    }

    // Build new APP1 segment
    uint16_t seg_len_field = static_cast<uint16_t>(2 + 6 + tiff_out.size());
    std::vector<uint8_t> new_app1;
    new_app1.reserve(2 + seg_len_field);
    new_app1.push_back(0xFF);
    new_app1.push_back(0xE1);
    new_app1.push_back(static_cast<uint8_t>((seg_len_field >> 8) & 0xFF));
    new_app1.push_back(static_cast<uint8_t>(seg_len_field & 0xFF));
    const char exif_hdr[6] = {'E', 'x', 'i', 'f', '\0', '\0'};
    new_app1.insert(new_app1.end(), exif_hdr, exif_hdr + 6);
    new_app1.insert(new_app1.end(), tiff_out.begin(), tiff_out.end());

    // Splice into output JPEG without touching any other segments or scan data
    output_jpeg.clear();
    output_jpeg.reserve(input_jpeg.size() + new_app1.size());

    if (had_exif) {
        output_jpeg.insert(output_jpeg.end(), input_jpeg.begin(), input_jpeg.begin() + seg_start);
        output_jpeg.insert(output_jpeg.end(), new_app1.begin(), new_app1.end());
        output_jpeg.insert(output_jpeg.end(), input_jpeg.begin() + seg_start + seg_total_len, input_jpeg.end());
    } else {
        // Insert right after SOI (or after APP0 JFIF if present)
        size_t insert_pos = 2;
        if (input_jpeg.size() >= 6 && input_jpeg[2] == 0xFF && input_jpeg[3] == 0xE0) {
            uint16_t app0_len = static_cast<uint16_t>((input_jpeg[4] << 8) | input_jpeg[5]);
            if (static_cast<size_t>(4 + app0_len) <= input_jpeg.size()) {
                insert_pos = 2 + 2 + app0_len;
            }
        }
        output_jpeg.insert(output_jpeg.end(), input_jpeg.begin(), input_jpeg.begin() + insert_pos);
        output_jpeg.insert(output_jpeg.end(), new_app1.begin(), new_app1.end());
        output_jpeg.insert(output_jpeg.end(), input_jpeg.begin() + insert_pos, input_jpeg.end());
    }

    return true;
}

bool patch_jpeg_exif_file(const std::string& path_utf8,
                          const ExifPatch& patch,
                          std::string& error_msg) {
    std::vector<uint8_t> in_bytes;
    if (!read_file_bytes(path_utf8, in_bytes)) {
        error_msg = "No se pudo leer el archivo.";
        return false;
    }
    std::vector<uint8_t> out_bytes;
    if (!patch_jpeg_exif_in_memory(in_bytes, patch, out_bytes, error_msg)) {
        return false;
    }
    return write_file_atomic(path_utf8, out_bytes, error_msg);
}

bool copy_exif_segment_in_memory(const std::vector<uint8_t>& src_jpeg,
                                 const std::vector<uint8_t>& dst_jpeg,
                                 std::vector<uint8_t>& output_jpeg) {
    if (dst_jpeg.size() < 4 || dst_jpeg[0] != 0xFF || dst_jpeg[1] != 0xD8) {
        output_jpeg = dst_jpeg;
        return false;
    }
    size_t s_start = 0, s_len = 0, s_tiff = 0, s_tlen = 0;
    if (!find_exif_app1(src_jpeg.data(), src_jpeg.size(), s_start, s_len, s_tiff, s_tlen)) {
        output_jpeg = dst_jpeg;
        return false;
    }

    size_t d_start = 0, d_len = 0, d_tiff = 0, d_tlen = 0;
    bool dst_has = find_exif_app1(dst_jpeg.data(), dst_jpeg.size(), d_start, d_len, d_tiff, d_tlen);

    output_jpeg.clear();
    output_jpeg.reserve(dst_jpeg.size() + s_len);
    if (dst_has) {
        output_jpeg.insert(output_jpeg.end(), dst_jpeg.begin(), dst_jpeg.begin() + d_start);
        output_jpeg.insert(output_jpeg.end(), src_jpeg.begin() + s_start, src_jpeg.begin() + s_start + s_len);
        output_jpeg.insert(output_jpeg.end(), dst_jpeg.begin() + d_start + d_len, dst_jpeg.end());
    } else {
        size_t insert_pos = 2;
        if (dst_jpeg.size() >= 6 && dst_jpeg[2] == 0xFF && dst_jpeg[3] == 0xE0) {
            uint16_t app0_len = static_cast<uint16_t>((dst_jpeg[4] << 8) | dst_jpeg[5]);
            if (static_cast<size_t>(4 + app0_len) <= dst_jpeg.size()) {
                insert_pos = 2 + 2 + app0_len;
            }
        }
        output_jpeg.insert(output_jpeg.end(), dst_jpeg.begin(), dst_jpeg.begin() + insert_pos);
        output_jpeg.insert(output_jpeg.end(), src_jpeg.begin() + s_start, src_jpeg.begin() + s_start + s_len);
        output_jpeg.insert(output_jpeg.end(), dst_jpeg.begin() + insert_pos, dst_jpeg.end());
    }
    return true;
}

} // namespace fotoexif
