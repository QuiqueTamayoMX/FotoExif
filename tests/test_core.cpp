#include "exif_jpeg.h"
#include "image_ops.h"

#include <cassert>
#include <cstdio>
#include <cstring>
#include <iostream>
#include <vector>

using namespace fotoexif;

static std::vector<uint8_t> make_minimal_jpeg(const std::vector<uint8_t>& scan_payload) {
    std::vector<uint8_t> jpg;
    // SOI
    jpg.push_back(0xFF); jpg.push_back(0xD8);
    // APP0 JFIF (length 16)
    const uint8_t app0[] = {
        0xFF, 0xE0, 0x00, 0x10,
        'J', 'F', 'I', 'F', 0x00,
        0x01, 0x01, 0x00, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00
    };
    jpg.insert(jpg.end(), app0, app0 + sizeof(app0));
    // SOS marker + dummy header + scan payload + EOI
    jpg.push_back(0xFF); jpg.push_back(0xDA);
    jpg.push_back(0x00); jpg.push_back(0x08);
    jpg.push_back(0x01); jpg.push_back(0x01); jpg.push_back(0x00);
    jpg.push_back(0x00); jpg.push_back(0x3F); jpg.push_back(0x00);
    jpg.insert(jpg.end(), scan_payload.begin(), scan_payload.end());
    jpg.push_back(0xFF); jpg.push_back(0xD9);
    return jpg;
}

static size_t find_sos(const std::vector<uint8_t>& jpg) {
    for (size_t i = 2; i + 1 < jpg.size(); ++i) {
        if (jpg[i] == 0xFF && jpg[i + 1] == 0xDA) return i;
    }
    return std::string::npos;
}

static void test_insert_and_read_spanish_exif_lossless() {
    std::vector<uint8_t> scan = {0x12, 0x34, 0x56, 0x78, 0x9A, 0xBC, 0xDE, 0xF0, 0x11, 0x22};
    auto orig = make_minimal_jpeg(scan);

    ExifPatch patch;
    patch.author = "José Núñez";
    patch.title = "Atardecer en Mazatlán";
    patch.date_taken = "15/08/2024 17:30:05";
    patch.keywords = "familia;playa;verano";
    patch.comments = "Foto tomada con cámara clásica en el malecón.";
    patch.copyright = "© 2024 José Núñez";
    patch.rating = 5;

    std::vector<uint8_t> out;
    std::string err;
    assert(patch_jpeg_exif_in_memory(orig, patch, out, err));

    // Verify lossless: everything from SOS to EOI is byte-for-byte identical
    size_t orig_sos = find_sos(orig);
    size_t out_sos = find_sos(out);
    assert(orig_sos != std::string::npos && out_sos != std::string::npos);
    assert(orig.size() - orig_sos == out.size() - out_sos);
    assert(std::memcmp(orig.data() + orig_sos, out.data() + out_sos, orig.size() - orig_sos) == 0);

    // Verify reading back UTF-8 Spanish strings
    ExifData read;
    assert(read_exif_from_memory(out.data(), out.size(), read));
    assert(read.has_exif);
    assert(read.author == "José Núñez");
    assert(read.title == "Atardecer en Mazatlán");
    assert(read.date_taken == "2024:08:15 17:30:05");
    assert(read.keywords == "familia;playa;verano");
    assert(read.comments == "Foto tomada con cámara clásica en el malecón.");
    assert(read.copyright == "(c) 2024 Jose Nunez");
    assert(read.rating == 5);

    // Partial batch update: only change author and rating, preserve everything else
    ExifPatch patch2;
    patch2.author = "Enrique Tamayo";
    patch2.rating = 4;

    std::vector<uint8_t> out2;
    assert(patch_jpeg_exif_in_memory(out, patch2, out2, err));
    ExifData read2;
    assert(read_exif_from_memory(out2.data(), out2.size(), read2));
    assert(read2.author == "Enrique Tamayo");
    assert(read2.rating == 4);
    assert(read2.title == "Atardecer en Mazatlán");
    assert(read2.keywords == "familia;playa;verano");
    assert(read2.date_taken == "2024:08:15 17:30:05");
}

static void test_big_endian_exif_preservation() {
    // Construct a minimal Big-Endian ("MM") EXIF segment with Make="Canon" and Orientation=6
    std::vector<uint8_t> tiff = {
        'M', 'M', 0x00, 0x2A, 0x00, 0x00, 0x00, 0x08,
        // IFD0: 2 entries
        0x00, 0x02,
        // Tag 0x010F (Make), ASCII (2), count 6, offset 38 (0x26)
        0x01, 0x0F, 0x00, 0x02, 0x00, 0x00, 0x00, 0x06, 0x00, 0x00, 0x00, 0x26,
        // Tag 0x0112 (Orientation), SHORT (3), count 1, value 6 (in top 2 bytes for BE)
        0x01, 0x12, 0x00, 0x03, 0x00, 0x00, 0x00, 0x01, 0x00, 0x06, 0x00, 0x00,
        // Next IFD = 0
        0x00, 0x00, 0x00, 0x00,
        // Offset 38: "Canon\0"
        'C', 'a', 'n', 'o', 'n', 0x00
    };

    auto base = make_minimal_jpeg({0xAA, 0xBB, 0xCC});
    uint16_t app1_len = static_cast<uint16_t>(2 + 6 + tiff.size());
    std::vector<uint8_t> jpg;
    jpg.push_back(0xFF); jpg.push_back(0xD8);
    jpg.push_back(0xFF); jpg.push_back(0xE1);
    jpg.push_back(static_cast<uint8_t>(app1_len >> 8));
    jpg.push_back(static_cast<uint8_t>(app1_len & 0xFF));
    const char hdr[6] = {'E', 'x', 'i', 'f', '\0', '\0'};
    jpg.insert(jpg.end(), hdr, hdr + 6);
    jpg.insert(jpg.end(), tiff.begin(), tiff.end());
    jpg.insert(jpg.end(), base.begin() + 2, base.end());

    ExifData before;
    assert(read_exif_from_memory(jpg.data(), jpg.size(), before));
    assert(before.camera_make == "Canon");
    assert(before.orientation == 6);

    ExifPatch patch;
    patch.author = "Papá";
    std::vector<uint8_t> patched;
    std::string err;
    assert(patch_jpeg_exif_in_memory(jpg, patch, patched, err));

    ExifData after;
    assert(read_exif_from_memory(patched.data(), patched.size(), after));
    assert(after.camera_make == "Canon");
    assert(after.orientation == 6);
    assert(after.author == "Papá");
}

static void test_copy_exif_segment_and_file_roundtrip() {
    auto src = make_minimal_jpeg({0x01, 0x02});
    ExifPatch p;
    p.author = "Autor Original";
    std::vector<uint8_t> src_with_exif;
    std::string err;
    assert(patch_jpeg_exif_in_memory(src, p, src_with_exif, err));

    auto dst_no_exif = make_minimal_jpeg({0x99, 0x88, 0x77});
    std::vector<uint8_t> merged;
    assert(copy_exif_segment_in_memory(src_with_exif, dst_no_exif, merged));

    ExifData r;
    assert(read_exif_from_memory(merged.data(), merged.size(), r));
    assert(r.author == "Autor Original");

    // File roundtrip
    const std::string path = "/tmp/fotoexif_test_sample.jpg";
    FILE* f = std::fopen(path.c_str(), "wb");
    assert(f != nullptr);
    std::fwrite(merged.data(), 1, merged.size(), f);
    std::fclose(f);

    ExifPatch p2;
    p2.title = "Título en disco";
    assert(patch_jpeg_exif_file(path, p2, err));

    ExifData from_disk;
    assert(read_exif_from_file(path, from_disk));
    assert(from_disk.author == "Autor Original");
    assert(from_disk.title == "Título en disco");
    std::remove(path.c_str());
}

static void test_image_adjustments() {
    // 3 pixels BGRA: dark shadow (30,30,30), mid red (0,0,200), bright highlight (220,220,220)
    uint8_t px[12] = {30, 30, 30, 255, 0, 0, 200, 255, 220, 220, 220, 255};
    uint8_t copy[12];
    std::memcpy(copy, px, 12);

    // Identity should not alter pixels
    apply_adjustments_bgra(copy, 3, 1, 12, ImageAdjustments{});
    assert(std::memcmp(px, copy, 12) == 0);

    // Brightness +50 should brighten mid/dark pixels
    ImageAdjustments b_adj;
    b_adj.brightness = 50;
    apply_adjustments_bgra(copy, 3, 1, 12, b_adj);
    assert(copy[0] > 70 && copy[6] > 230);

    // Exposure +50 (+1 EV) should roughly double dark pixel
    std::memcpy(copy, px, 12);
    ImageAdjustments e_adj;
    e_adj.exposure = 50;
    apply_adjustments_bgra(copy, 3, 1, 12, e_adj);
    assert(copy[0] > 55 && copy[0] < 65);

    // Shadows +80 should lift dark pixel much more than bright highlight
    std::memcpy(copy, px, 12);
    ImageAdjustments sh_adj;
    sh_adj.shadows = 80;
    apply_adjustments_bgra(copy, 3, 1, 12, sh_adj);
    assert(copy[0] > 90);
    assert(copy[8] == 220);

    // Highlights -80 should lower bright pixel without darkening deep shadows
    std::memcpy(copy, px, 12);
    ImageAdjustments hi_adj;
    hi_adj.highlights = -80;
    apply_adjustments_bgra(copy, 3, 1, 12, hi_adj);
    assert(copy[0] == 30);
    assert(copy[8] < 160);

    // Saturation -100 should desaturate red pixel to grayscale (B == G == R)
    std::memcpy(copy, px, 12);
    ImageAdjustments s_adj;
    s_adj.saturation = -100;
    apply_adjustments_bgra(copy, 3, 1, 12, s_adj);
    assert(copy[4] == copy[5] && copy[5] == copy[6]);
}

static void test_crop_rect_and_identity() {
    CropRect full;
    assert(full.is_full());

    CropRect near_full{0.0005f, 0.0005f, 0.9995f, 0.9995f};
    assert(near_full.is_full());

    CropRect shifted_x{0.1f, 0.0f, 0.9f, 1.0f};
    assert(!shifted_x.is_full());

    CropRect narrow{0.0f, 0.0f, 0.8f, 1.0f};
    assert(!narrow.is_full());

    CropRect shifted_y{0.0f, 0.05f, 1.0f, 0.95f};
    assert(!shifted_y.is_full());

    ImageAdjustments adj;
    assert(adj.is_identity());
    assert(!adj.has_pixel_adjustments());

    {
        ImageAdjustments a;
        a.temperature = 25;
        assert(!a.is_identity());
        assert(a.has_pixel_adjustments());
    }
    {
        ImageAdjustments a;
        a.sharpen = 30;
        assert(!a.is_identity());
        assert(a.has_pixel_adjustments());
    }
    {
        ImageAdjustments a;
        a.flip_h = true;
        assert(!a.is_identity());
        assert(!a.has_pixel_adjustments());
    }
    {
        ImageAdjustments a;
        a.flip_v = true;
        assert(!a.is_identity());
        assert(!a.has_pixel_adjustments());
    }
    {
        ImageAdjustments a;
        a.crop = ImageAdjustments::CropRect{0.1f, 0.1f, 0.8f, 0.8f};
        assert(!a.is_identity());
        assert(!a.has_pixel_adjustments());
    }
}

static void test_temperature() {
    // 2 pixels BGRA: mid gray (128,128,128) and pure black (0,0,0)
    const uint8_t base[8] = {128, 128, 128, 255, 0, 0, 0, 255};
    uint8_t px[8];

    // Warm (+60): R increases, B decreases, R > B, luminance preserved, black stays black
    std::memcpy(px, base, 8);
    ImageAdjustments warm;
    warm.temperature = 60;
    apply_adjustments_bgra(px, 2, 1, 8, warm);
    assert(px[2] > 128 && px[0] < 128 && px[2] > px[0]);
    float luma_warm = 0.299f * px[2] + 0.587f * px[1] + 0.114f * px[0];
    assert(luma_warm >= 125.0f && luma_warm <= 131.0f);
    assert(px[3] == 255);
    assert(px[4] == 0 && px[5] == 0 && px[6] == 0 && px[7] == 255);

    // Cool (-60): B increases, R decreases, B > R, luminance preserved, black stays black
    std::memcpy(px, base, 8);
    ImageAdjustments cool;
    cool.temperature = -60;
    apply_adjustments_bgra(px, 2, 1, 8, cool);
    assert(px[0] > 128 && px[2] < 128 && px[0] > px[2]);
    float luma_cool = 0.299f * px[2] + 0.587f * px[1] + 0.114f * px[0];
    assert(luma_cool >= 125.0f && luma_cool <= 131.0f);
    assert(px[3] == 255);
    assert(px[4] == 0 && px[5] == 0 && px[6] == 0 && px[7] == 255);

    // Extreme (+100 / -100) on near-white should clamp safely without wraparound
    uint8_t bright[4] = {250, 250, 250, 255};
    ImageAdjustments max_warm;
    max_warm.temperature = 100;
    apply_adjustments_bgra(bright, 1, 1, 4, max_warm);
    assert(bright[2] >= bright[0] && bright[2] <= 255 && bright[3] == 255);
}

static void test_sharpen() {
    // 5x5 image with vertical step edge: x < 2 -> 80, x >= 2 -> 180
    constexpr int W = 5, H = 5, STRIDE = W * 4;
    std::vector<uint8_t> img(STRIDE * H, 255);
    for (int y = 0; y < H; ++y) {
        for (int x = 0; x < W; ++x) {
            uint8_t v = (x < 2) ? 80 : 180;
            size_t idx = static_cast<size_t>(y * STRIDE + x * 4);
            img[idx + 0] = v;
            img[idx + 1] = v;
            img[idx + 2] = v;
            img[idx + 3] = 255;
        }
    }

    ImageAdjustments sh;
    sh.sharpen = 50;
    apply_adjustments_bgra(img.data(), W, H, STRIDE, sh);

    // Check edge pixels on middle row (y = 2)
    const uint8_t dark_edge = img[2 * STRIDE + 1 * 4];
    const uint8_t bright_edge = img[2 * STRIDE + 2 * 4];
    const uint8_t flat_interior = img[2 * STRIDE + 3 * 4];
    assert(dark_edge < 80);
    assert(bright_edge > 180);
    assert((bright_edge - dark_edge) > 100);
    assert(flat_interior == 180);
    assert(img[2 * STRIDE + 1 * 4 + 3] == 255);
    assert(img[2 * STRIDE + 2 * 4 + 3] == 255);

    // Extreme 0/255 step edge with sharpen = 100 must not overflow or underflow
    std::vector<uint8_t> extreme(STRIDE * H, 255);
    for (int y = 0; y < H; ++y) {
        for (int x = 0; x < W; ++x) {
            uint8_t v = (x < 2) ? 0 : 255;
            size_t idx = static_cast<size_t>(y * STRIDE + x * 4);
            extreme[idx + 0] = v;
            extreme[idx + 1] = v;
            extreme[idx + 2] = v;
            extreme[idx + 3] = 255;
        }
    }
    ImageAdjustments sh_max;
    sh_max.sharpen = 100;
    apply_adjustments_bgra(extreme.data(), W, H, STRIDE, sh_max);
    assert(extreme[2 * STRIDE + 1 * 4] == 0);
    assert(extreme[2 * STRIDE + 2 * 4] == 255);
    assert(extreme[2 * STRIDE + 1 * 4 + 3] == 255);
    assert(extreme[2 * STRIDE + 2 * 4 + 3] == 255);
}

int main() {
    test_insert_and_read_spanish_exif_lossless();
    test_big_endian_exif_preservation();
    test_copy_exif_segment_and_file_roundtrip();
    test_image_adjustments();
    test_crop_rect_and_identity();
    test_temperature();
    test_sharpen();
    std::cout << "ALL TESTS PASSED!\n";
    return 0;
}
