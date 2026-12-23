#pragma once

#include <cstdint>
#include <string>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <objidl.h>
#include <algorithm>
using std::min;
using std::max;
#include <gdiplus.h>
#endif

namespace fotoexif {

struct CropRect {
    float x = 0.0f;
    float y = 0.0f;
    float w = 1.0f;
    float h = 1.0f;

    bool is_full() const {
        return x <= 0.001f && y <= 0.001f && w >= 0.999f && h >= 0.999f;
    }
};

struct ImageAdjustments {
    using CropRect = fotoexif::CropRect;

    int brightness  = 0;  // -100 .. +100
    int exposure    = 0;  // -100 .. +100
    int contrast    = 0;  // -100 .. +100
    int highlights  = 0;  // -100 .. +100
    int shadows     = 0;  // -100 .. +100
    int saturation  = 0;  // -100 .. +100
    int temperature = 0;  // -100 .. +100 (negative=cooler blue, positive=warmer amber)
    int sharpen     = 0;  // 0 .. 100 (fast lightweight 3x3 unsharp mask)
    bool flip_h     = false;
    bool flip_v     = false;
    CropRect crop;

    bool has_pixel_adjustments() const {
        return brightness != 0 || exposure != 0 || contrast != 0 ||
               highlights != 0 || shadows != 0 || saturation != 0 ||
               temperature != 0 || sharpen > 0;
    }

    bool is_identity() const {
        return !has_pixel_adjustments() && !flip_h && !flip_v && crop.is_full();
    }
};

enum class WatermarkPosition {
    BottomRight = 0,
    BottomLeft  = 1,
    TopRight    = 2,
    TopLeft     = 3,
    Center      = 4,
    DiagonalTile = 5
};

enum class WatermarkColor {
    WhiteWithShadow = 0,
    BlackWithShadow = 1,
    LightGray       = 2
};

struct WatermarkOptions {
    std::string text;
    WatermarkPosition position = WatermarkPosition::BottomRight;
    int opacity_percent = 55;     // 10 .. 100
    int size_preset = 1;          // 0=Small, 1=Medium, 2=Large, 3=ExtraLarge
    WatermarkColor color = WatermarkColor::WhiteWithShadow;
    bool overwrite_originals = false; // false -> save in subfolder "con_marca"
};

// Cross-platform fast BGRA pixel adjustment (32bpp PixelFormat32bppARGB / BGRA).
void apply_adjustments_bgra(uint8_t* pixels, int width, int height, int stride,
                            const ImageAdjustments& adj);

#ifdef _WIN32

// Loads an image into a GDI+ Bitmap via memory stream (never locks file on disk),
// applies EXIF orientation automatically, and optionally downscales so max(w,h) <= max_dim.
// Sets orig_w and orig_h to the true oriented image dimensions.
Gdiplus::Bitmap* load_bitmap_for_preview(const std::string& path_utf8,
                                         int max_dim,
                                         int& orig_w,
                                         int& orig_h);

// Clones a bitmap, optionally rotates by (rotate_90_steps % 4), flips, crops (when apply_crop is true),
// and applies tonal/color/sharpen adjustments.
Gdiplus::Bitmap* create_adjusted_bitmap(Gdiplus::Bitmap* src,
                                        int rotate_90_steps,
                                        const ImageAdjustments& adj,
                                        bool apply_crop = true);

// Clones src and renders the watermark preview onto the clone (caller deletes).
Gdiplus::Bitmap* create_watermarked_preview(Gdiplus::Bitmap* src,
                                            const WatermarkOptions& opts);

// Saves an edited full-resolution JPEG preserving EXIF metadata (with Orientation reset to 1).
bool save_edited_image_file(const std::string& src_path_utf8,
                            const std::string& dst_path_utf8,
                            int rotate_90_steps,
                            const ImageAdjustments& adj,
                            int jpeg_quality,
                            std::string& error_msg);

// Applies a text watermark to a full-resolution photo and saves as JPEG preserving EXIF.
bool apply_watermark_to_file(const std::string& src_path_utf8,
                             const std::string& dst_path_utf8,
                             const WatermarkOptions& opts,
                             int jpeg_quality,
                             std::string& error_msg);

// Creates a centered, EXIF-oriented, framed thumbnail HBITMAP (size x size) for ListView large icons.
// Caller owns the returned HBITMAP (DeleteObject after adding to ImageList).
HBITMAP create_thumbnail_hbitmap(const std::string& path_utf8, int size, bool dark_mode);
HBITMAP create_folder_thumbnail_hbitmap(int size, bool dark_mode);
HBITMAP create_placeholder_thumbnail_hbitmap(int size, bool dark_mode);

#endif // _WIN32

} // namespace fotoexif
