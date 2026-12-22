#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace fotoexif {

struct ExifData {
    // Editable fields (UTF-8 encoded)
    std::string author;      // Artist (0x013B) / XPAuthor (0x9C9D)
    std::string title;       // ImageDescription (0x010E) / XPTitle (0x9C9B)
    std::string date_taken;  // DateTimeOriginal (0x9003) "YYYY:MM:DD HH:MM:SS"
    std::string keywords;    // XPKeywords (0x9C9E) separated by ';'
    std::string comments;    // XPComment (0x9C9C)
    std::string copyright;   // Copyright (0x8298)
    int rating = 0;          // 0..5 (Rating 0x4746 + RatingPercent 0x4749)

    // Read-only camera / image info
    std::string camera_make;   // Make (0x010F)
    std::string camera_model;  // Model (0x0110)
    std::string exposure_time; // e.g. "1/250 s"
    std::string f_number;      // e.g. "f/2.8"
    std::string iso;           // e.g. "ISO 200"
    std::string focal_length;  // e.g. "50 mm"
    uint16_t orientation = 1;  // Orientation (0x0112), 1..8
    bool has_exif = false;
};

struct ExifPatch {
    std::optional<std::string> author;
    std::optional<std::string> title;
    std::optional<std::string> date_taken;
    std::optional<std::string> keywords;
    std::optional<std::string> comments;
    std::optional<std::string> copyright;
    std::optional<int> rating;
    std::optional<uint16_t> orientation;
};

// Reads EXIF metadata from a JPEG byte buffer (can be partial prefix >= 64KB for fast scanning).
bool read_exif_from_memory(const uint8_t* data, size_t size, ExifData& out);

// Fast EXIF reader from file (reads only JPEG headers, never decodes image).
bool read_exif_from_file(const std::string& path_utf8, ExifData& out);

// Losslessly updates EXIF metadata in a JPEG byte buffer.
// Preserves all image scan data, ICC/XMP/IPTC segments, and all other EXIF/GPS/camera tags.
bool patch_jpeg_exif_in_memory(const std::vector<uint8_t>& input_jpeg,
                               const ExifPatch& patch,
                               std::vector<uint8_t>& output_jpeg,
                               std::string& error_msg);

// Losslessly updates EXIF metadata in a JPEG file on disk (atomic temp-file replace).
bool patch_jpeg_exif_file(const std::string& path_utf8,
                          const ExifPatch& patch,
                          std::string& error_msg);

// Copies the raw Exif APP1 segment from src_jpeg into dst_jpeg (used after image edits/watermarks).
bool copy_exif_segment_in_memory(const std::vector<uint8_t>& src_jpeg,
                                 const std::vector<uint8_t>& dst_jpeg,
                                 std::vector<uint8_t>& output_jpeg);

// Utility: normalizes user date input like "2024-05-10 14:30:00" or "2024/05/10" to EXIF "YYYY:MM:DD HH:MM:SS".
std::string normalize_exif_date(const std::string& input);

// Utility: UTF-8 <-> UTF-16LE conversions (for Windows XP* EXIF tags and Win32 APIs).
std::vector<uint8_t> utf8_to_utf16le_bytes(const std::string& utf8, bool null_terminate = true);
std::string utf16le_bytes_to_utf8(const uint8_t* bytes, size_t byte_len);

} // namespace fotoexif
