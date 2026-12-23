#include "image_ops.h"
#include "exif_jpeg.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace fotoexif {

static float smoothstep(float edge0, float edge1, float x) {
    float t = std::clamp((x - edge0) / (edge1 - edge0), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

void apply_adjustments_bgra(uint8_t* pixels, int width, int height, int stride,
                            const ImageAdjustments& adj) {
    if (!pixels || width <= 0 || height <= 0 || !adj.has_pixel_adjustments()) return;

    const bool do_lut = (adj.brightness != 0 || adj.exposure != 0 ||
                         adj.contrast != 0 || adj.highlights != 0 || adj.shadows != 0);
    const bool do_temp = (adj.temperature != 0);
    const bool do_sat = (adj.saturation != 0);
    const bool do_sharpen = (adj.sharpen > 0 && width >= 3 && height >= 3);

    if (do_lut || do_temp || do_sat) {
        // Exposure: -100..+100 -> -2.0 .. +2.0 EV stops
        const float exp_mul = std::pow(2.0f, adj.exposure / 50.0f);

        // Brightness: -100..+100 -> smooth additive lift
        const float b_off = (adj.brightness / 100.0f) * 0.45f;

        // Highlights / Shadows: -100..+100
        const float hi_amt = (adj.highlights / 100.0f) * 0.42f;
        const float sh_amt = (adj.shadows / 100.0f) * 0.42f;

        // Contrast: -100..+100 -> standard smooth contrast curve
        const float c_raw = adj.contrast * 2.55f;
        const float c_fac = (259.0f * (c_raw + 255.0f)) / (255.0f * (259.0f - c_raw));

        // Temperature: -100..+100 -> smooth R/B warm-cool balance preserving luminance
        const float t_norm = std::clamp(adj.temperature, -100, 100) / 100.0f;
        const float tr_gain = 1.0f + 0.25f * t_norm;
        const float tg_gain = 1.0f + 0.03f * t_norm;
        const float tb_gain = 1.0f - 0.25f * t_norm;

        // Saturation: -100..+100 -> 0.0 .. 2.0
        const float s_fac = 1.0f + (adj.saturation / 100.0f);

        // Precompute 256-entry tonal LUT for Brightness + Exposure + Highlights + Shadows + Contrast
        uint8_t bc_lut[256];
        if (do_lut) {
            for (int i = 0; i < 256; ++i) {
                float t = static_cast<float>(i) / 255.0f;
                if (adj.exposure != 0) {
                    t *= exp_mul;
                }
                if (adj.brightness != 0) {
                    t += b_off;
                }
                float tc = std::clamp(t, 0.0f, 1.0f);
                if (adj.highlights != 0) {
                    float w_hi = smoothstep(0.35f, 1.0f, tc);
                    t += hi_amt * w_hi;
                }
                if (adj.shadows != 0) {
                    float w_sh = smoothstep(0.65f, 0.0f, tc);
                    t += sh_amt * w_sh;
                }
                if (adj.contrast != 0) {
                    t = c_fac * (t - 0.5f) + 0.5f;
                }
                int iv = static_cast<int>(std::round(std::clamp(t, 0.0f, 1.0f) * 255.0f));
                bc_lut[i] = static_cast<uint8_t>(std::clamp(iv, 0, 255));
            }
        } else {
            for (int i = 0; i < 256; ++i) {
                bc_lut[i] = static_cast<uint8_t>(i);
            }
        }

        for (int y = 0; y < height; ++y) {
            uint8_t* row = pixels + static_cast<size_t>(y) * stride;
            if (!do_temp && !do_sat) {
                for (int x = 0; x < width; ++x) {
                    uint8_t* p = row + x * 4;
                    p[0] = bc_lut[p[0]];
                    p[1] = bc_lut[p[1]];
                    p[2] = bc_lut[p[2]];
                }
            } else {
                for (int x = 0; x < width; ++x) {
                    uint8_t* p = row + x * 4;
                    float b = static_cast<float>(bc_lut[p[0]]);
                    float g = static_cast<float>(bc_lut[p[1]]);
                    float r = static_cast<float>(bc_lut[p[2]]);

                    if (do_temp) {
                        float luma_before = 0.299f * r + 0.587f * g + 0.114f * b;
                        float nr = r * tr_gain;
                        float ng = g * tg_gain;
                        float nb = b * tb_gain;
                        float luma_after = 0.299f * nr + 0.587f * ng + 0.114f * nb;
                        if (luma_after > 1e-4f) {
                            float scale = luma_before / luma_after;
                            nr *= scale;
                            ng *= scale;
                            nb *= scale;
                        }
                        r = std::clamp(nr, 0.0f, 255.0f);
                        g = std::clamp(ng, 0.0f, 255.0f);
                        b = std::clamp(nb, 0.0f, 255.0f);
                    }

                    if (do_sat) {
                        float luma = 0.299f * r + 0.587f * g + 0.114f * b;
                        r = luma + (r - luma) * s_fac;
                        g = luma + (g - luma) * s_fac;
                        b = luma + (b - luma) * s_fac;
                    }

                    p[0] = static_cast<uint8_t>(std::clamp(static_cast<int>(std::round(b)), 0, 255));
                    p[1] = static_cast<uint8_t>(std::clamp(static_cast<int>(std::round(g)), 0, 255));
                    p[2] = static_cast<uint8_t>(std::clamp(static_cast<int>(std::round(r)), 0, 255));
                }
            }
        }
    }

    if (do_sharpen) {
        // Lightweight 3x3 Gaussian-weighted unsharp mask; single contiguous copy buffer freed on scope exit.
        const size_t row_bytes = static_cast<size_t>(width) * 4;
        std::vector<uint8_t> src(row_bytes * static_cast<size_t>(height));
        for (int y = 0; y < height; ++y) {
            std::memcpy(src.data() + static_cast<size_t>(y) * row_bytes,
                        pixels + static_cast<size_t>(y) * stride,
                        row_bytes);
        }

        // Map sharpen 0..100 -> fixed-point 0..512 (strength 0.0 .. 2.0)
        const int amount_256 = static_cast<int>(std::round(std::clamp(adj.sharpen, 0, 100) * 5.12f));

        for (int y = 1; y < height - 1; ++y) {
            const uint8_t* row_u = src.data() + static_cast<size_t>(y - 1) * row_bytes;
            const uint8_t* row_c = src.data() + static_cast<size_t>(y) * row_bytes;
            const uint8_t* row_d = src.data() + static_cast<size_t>(y + 1) * row_bytes;
            uint8_t* dst_row = pixels + static_cast<size_t>(y) * stride;

            for (int x = 1; x < width - 1; ++x) {
                const size_t x4 = static_cast<size_t>(x) * 4;
                for (int c = 0; c < 3; ++c) {
                    const int center = row_c[x4 + c];
                    const int blur16 =
                        row_u[x4 - 4 + c] + 2 * row_u[x4 + c] + row_u[x4 + 4 + c] +
                        2 * row_c[x4 - 4 + c] + 4 * center + 2 * row_c[x4 + 4 + c] +
                        row_d[x4 - 4 + c] + 2 * row_d[x4 + c] + row_d[x4 + 4 + c];
                    const int blur = (blur16 + 8) >> 4;
                    const int diff = center - blur;
                    const int val = center + ((diff * amount_256) >> 8);
                    dst_row[x4 + c] = static_cast<uint8_t>(std::clamp(val, 0, 255));
                }
            }
        }
    }
}

#ifdef _WIN32

namespace {

std::wstring utf8_to_wide_img(const std::string& utf8) {
    if (utf8.empty()) return L"";
    int n = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
    if (n <= 0) return L"";
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), &w[0], n);
    return w;
}

bool read_all_bytes_win(const std::string& path_utf8, std::vector<uint8_t>& out) {
    std::wstring wpath = utf8_to_wide_img(path_utf8);
    FILE* f = _wfopen(wpath.c_str(), L"rb");
    if (!f) return false;
    std::fseek(f, 0, SEEK_END);
    long sz = std::ftell(f);
    std::fseek(f, 0, SEEK_SET);
    if (sz <= 0) {
        std::fclose(f);
        return false;
    }
    out.resize(static_cast<size_t>(sz));
    size_t n = std::fread(out.data(), 1, out.size(), f);
    std::fclose(f);
    out.resize(n);
    return n > 0;
}

bool write_all_bytes_atomic_win(const std::string& path_utf8, const std::vector<uint8_t>& data, std::string& err) {
    std::string tmp_path = path_utf8 + ".fotoexif.tmp";
    std::wstring wtmp = utf8_to_wide_img(tmp_path);
    std::wstring wdst = utf8_to_wide_img(path_utf8);
    FILE* f = _wfopen(wtmp.c_str(), L"wb");
    if (!f) {
        err = "No se pudo crear el archivo destino (verifica permisos).";
        return false;
    }
    size_t w = std::fwrite(data.data(), 1, data.size(), f);
    std::fflush(f);
    std::fclose(f);
    if (w != data.size()) {
        DeleteFileW(wtmp.c_str());
        err = "Error al escribir la imagen en disco.";
        return false;
    }
    if (!MoveFileExW(wtmp.c_str(), wdst.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(wtmp.c_str());
        err = "No se pudo guardar el archivo destino.";
        return false;
    }
    return true;
}

void apply_exif_orientation(Gdiplus::Bitmap* bmp, uint16_t orientation) {
    if (!bmp) return;
    switch (orientation) {
        case 2: bmp->RotateFlip(Gdiplus::RotateNoneFlipX); break;
        case 3: bmp->RotateFlip(Gdiplus::Rotate180FlipNone); break;
        case 4: bmp->RotateFlip(Gdiplus::Rotate180FlipX); break;
        case 5: bmp->RotateFlip(Gdiplus::Rotate90FlipX); break;
        case 6: bmp->RotateFlip(Gdiplus::Rotate90FlipNone); break;
        case 7: bmp->RotateFlip(Gdiplus::Rotate270FlipX); break;
        case 8: bmp->RotateFlip(Gdiplus::Rotate270FlipNone); break;
        default: break;
    }
}

void apply_user_rotation(Gdiplus::Bitmap* bmp, int rotate_90_steps) {
    if (!bmp) return;
    int s = ((rotate_90_steps % 4) + 4) % 4;
    if (s == 1) bmp->RotateFlip(Gdiplus::Rotate90FlipNone);
    else if (s == 2) bmp->RotateFlip(Gdiplus::Rotate180FlipNone);
    else if (s == 3) bmp->RotateFlip(Gdiplus::Rotate270FlipNone);
}

void apply_user_flips(Gdiplus::Bitmap* bmp, bool flip_h, bool flip_v) {
    if (!bmp) return;
    if (flip_h) bmp->RotateFlip(Gdiplus::RotateNoneFlipX);
    if (flip_v) bmp->RotateFlip(Gdiplus::RotateNoneFlipY);
}

Gdiplus::Bitmap* crop_bitmap_normalized(Gdiplus::Bitmap* bmp, const CropRect& crop) {
    if (!bmp || crop.is_full()) return bmp;
    int bw = static_cast<int>(bmp->GetWidth());
    int bh = static_cast<int>(bmp->GetHeight());
    if (bw <= 8 && bh <= 8) return bmp;

    float nx = std::clamp(crop.x, 0.0f, 1.0f);
    float ny = std::clamp(crop.y, 0.0f, 1.0f);
    float nw = std::clamp(crop.w, 0.0f, 1.0f - nx);
    float nh = std::clamp(crop.h, 0.0f, 1.0f - ny);

    int rx = static_cast<int>(std::round(nx * bw));
    int ry = static_cast<int>(std::round(ny * bh));
    int rw = static_cast<int>(std::round(nw * bw));
    int rh = static_cast<int>(std::round(nh * bh));

    int min_w = std::min(8, bw);
    int min_h = std::min(8, bh);
    if (rw < min_w) rw = min_w;
    if (rh < min_h) rh = min_h;

    if (rx < 0) rx = 0;
    if (ry < 0) ry = 0;
    if (rx + rw > bw) rx = std::max(0, bw - rw);
    if (ry + rh > bh) ry = std::max(0, bh - rh);
    rw = std::min(rw, bw - rx);
    rh = std::min(rh, bh - ry);
    if (rw <= 0 || rh <= 0) return bmp;

    Gdiplus::Bitmap* cropped = bmp->Clone(rx, ry, rw, rh, PixelFormat32bppARGB);
    if (!cropped || cropped->GetLastStatus() != Gdiplus::Ok) {
        delete cropped;
        return bmp;
    }
    delete bmp;
    return cropped;
}

bool get_jpeg_encoder_clsid(CLSID& clsid) {
    UINT num = 0, size = 0;
    Gdiplus::GetImageEncodersSize(&num, &size);
    if (size == 0) return false;
    std::vector<uint8_t> buf(size);
    auto* info = reinterpret_cast<Gdiplus::ImageCodecInfo*>(buf.data());
    Gdiplus::GetImageEncoders(num, size, info);
    for (UINT i = 0; i < num; ++i) {
        if (info[i].MimeType && wcscmp(info[i].MimeType, L"image/jpeg") == 0) {
            clsid = info[i].Clsid;
            return true;
        }
    }
    return false;
}

Gdiplus::Bitmap* load_full_bitmap_from_bytes(const std::vector<uint8_t>& raw, uint16_t orientation) {
    if (raw.empty()) return nullptr;
    HGLOBAL hMem = GlobalAlloc(GMEM_MOVEABLE, raw.size());
    if (!hMem) return nullptr;
    void* pMem = GlobalLock(hMem);
    if (!pMem) {
        GlobalFree(hMem);
        return nullptr;
    }
    std::memcpy(pMem, raw.data(), raw.size());
    GlobalUnlock(hMem);

    IStream* stream = nullptr;
    if (CreateStreamOnHGlobal(hMem, TRUE, &stream) != S_OK) {
        GlobalFree(hMem);
        return nullptr;
    }

    Gdiplus::Bitmap* src = Gdiplus::Bitmap::FromStream(stream);
    if (!src || src->GetLastStatus() != Gdiplus::Ok) {
        delete src;
        stream->Release();
        return nullptr;
    }

    // Copy into an independent 32bpp ARGB bitmap so we can release the stream immediately
    int w = static_cast<int>(src->GetWidth());
    int h = static_cast<int>(src->GetHeight());
    Gdiplus::Bitmap* copy = new Gdiplus::Bitmap(w, h, PixelFormat32bppARGB);
    {
        Gdiplus::Graphics g(copy);
        g.SetCompositingMode(Gdiplus::CompositingModeSourceCopy);
        g.DrawImage(src, 0, 0, w, h);
    }
    delete src;
    stream->Release();

    apply_exif_orientation(copy, orientation);
    return copy;
}

bool encode_bitmap_to_jpeg_bytes(Gdiplus::Bitmap* bmp, int quality, std::vector<uint8_t>& out_bytes) {
    CLSID jpgClsid;
    if (!get_jpeg_encoder_clsid(jpgClsid)) return false;

    IStream* outStream = nullptr;
    if (CreateStreamOnHGlobal(nullptr, TRUE, &outStream) != S_OK) return false;

    ULONG q = static_cast<ULONG>(std::clamp(quality, 50, 100));
    Gdiplus::EncoderParameters params;
    params.Count = 1;
    params.Parameter[0].Guid = Gdiplus::EncoderQuality;
    params.Parameter[0].Type = Gdiplus::EncoderParameterValueTypeLong;
    params.Parameter[0].NumberOfValues = 1;
    params.Parameter[0].Value = &q;

    Gdiplus::Status st = bmp->Save(outStream, &jpgClsid, &params);
    if (st != Gdiplus::Ok) {
        outStream->Release();
        return false;
    }

    STATSTG stat{};
    outStream->Stat(&stat, STATFLAG_NONAME);
    size_t sz = static_cast<size_t>(stat.cbSize.QuadPart);
    out_bytes.resize(sz);
    LARGE_INTEGER zero{};
    outStream->Seek(zero, STREAM_SEEK_SET, nullptr);
    ULONG read_bytes = 0;
    outStream->Read(out_bytes.data(), static_cast<ULONG>(sz), &read_bytes);
    outStream->Release();
    out_bytes.resize(read_bytes);
    return !out_bytes.empty();
}

void draw_watermark_on_bitmap(Gdiplus::Bitmap* bmp, const WatermarkOptions& opts) {
    if (!bmp || opts.text.empty()) return;
    std::wstring wtext = utf8_to_wide_img(opts.text);
    int w = static_cast<int>(bmp->GetWidth());
    int h = static_cast<int>(bmp->GetHeight());
    int min_dim = std::min(w, h);

    static constexpr float kSizeScales[4] = {0.032f, 0.048f, 0.070f, 0.098f};
    int preset = std::clamp(opts.size_preset, 0, 3);
    float font_px = std::max(14.0f, min_dim * kSizeScales[preset]);

    Gdiplus::Graphics g(bmp);
    g.SetTextRenderingHint(Gdiplus::TextRenderingHintAntiAliasGridFit);
    g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);

    Gdiplus::FontFamily fontFamily(L"Segoe UI");
    Gdiplus::Font font(&fontFamily, font_px, Gdiplus::FontStyleBold, Gdiplus::UnitPixel);

    Gdiplus::RectF bounds;
    g.MeasureString(wtext.c_str(), -1, &font, Gdiplus::PointF(0, 0), &bounds);

    BYTE alpha = static_cast<BYTE>(std::clamp(opts.opacity_percent, 10, 100) * 255 / 100);
    BYTE shadow_alpha = static_cast<BYTE>(std::min<int>(255, alpha * 85 / 100));

    Gdiplus::Color fgColor(alpha, 255, 255, 255);
    Gdiplus::Color shadowColor(shadow_alpha, 0, 0, 0);
    bool draw_shadow = true;

    if (opts.color == WatermarkColor::BlackWithShadow) {
        fgColor = Gdiplus::Color(alpha, 15, 15, 15);
        shadowColor = Gdiplus::Color(shadow_alpha, 255, 255, 255);
    } else if (opts.color == WatermarkColor::LightGray) {
        fgColor = Gdiplus::Color(alpha, 220, 220, 220);
        draw_shadow = false;
    }

    Gdiplus::SolidBrush fgBrush(fgColor);
    Gdiplus::SolidBrush shadowBrush(shadowColor);
    float shadow_off = std::max(1.5f, font_px * 0.06f);

    if (opts.position == WatermarkPosition::DiagonalTile) {
        float step_x = std::max(bounds.Width * 1.45f, w * 0.28f);
        float step_y = std::max(bounds.Height * 2.8f, h * 0.22f);
        g.TranslateTransform(w * 0.5f, h * 0.5f);
        g.RotateTransform(-30.0f);
        float diag = std::sqrt(static_cast<float>(w * w + h * h));
        for (float y = -diag * 0.6f; y < diag * 0.6f; y += step_y) {
            for (float x = -diag * 0.6f; x < diag * 0.6f; x += step_x) {
                if (draw_shadow) {
                    g.DrawString(wtext.c_str(), -1, &font, Gdiplus::PointF(x + shadow_off, y + shadow_off), &shadowBrush);
                }
                g.DrawString(wtext.c_str(), -1, &font, Gdiplus::PointF(x, y), &fgBrush);
            }
        }
        g.ResetTransform();
        return;
    }

    float margin = std::max(16.0f, min_dim * 0.03f);
    float x = margin;
    float y = margin;
    switch (opts.position) {
        case WatermarkPosition::BottomRight:
            x = w - bounds.Width - margin;
            y = h - bounds.Height - margin;
            break;
        case WatermarkPosition::BottomLeft:
            x = margin;
            y = h - bounds.Height - margin;
            break;
        case WatermarkPosition::TopRight:
            x = w - bounds.Width - margin;
            y = margin;
            break;
        case WatermarkPosition::TopLeft:
            x = margin;
            y = margin;
            break;
        case WatermarkPosition::Center:
            x = (w - bounds.Width) * 0.5f;
            y = (h - bounds.Height) * 0.5f;
            break;
        default:
            break;
    }

    if (draw_shadow) {
        g.DrawString(wtext.c_str(), -1, &font, Gdiplus::PointF(x + shadow_off, y + shadow_off), &shadowBrush);
    }
    g.DrawString(wtext.c_str(), -1, &font, Gdiplus::PointF(x, y), &fgBrush);
}

} // namespace

Gdiplus::Bitmap* load_bitmap_for_preview(const std::string& path_utf8,
                                         int max_dim,
                                         int& orig_w,
                                         int& orig_h) {
    orig_w = 0;
    orig_h = 0;
    std::vector<uint8_t> raw;
    if (!read_all_bytes_win(path_utf8, raw)) return nullptr;

    ExifData exif;
    read_exif_from_memory(raw.data(), std::min<size_t>(raw.size(), 131072), exif);

    HGLOBAL hMem = GlobalAlloc(GMEM_MOVEABLE, raw.size());
    if (!hMem) return nullptr;
    void* pMem = GlobalLock(hMem);
    if (!pMem) {
        GlobalFree(hMem);
        return nullptr;
    }
    std::memcpy(pMem, raw.data(), raw.size());
    GlobalUnlock(hMem);

    IStream* stream = nullptr;
    if (CreateStreamOnHGlobal(hMem, TRUE, &stream) != S_OK) {
        GlobalFree(hMem);
        return nullptr;
    }

    Gdiplus::Bitmap* src = Gdiplus::Bitmap::FromStream(stream);
    if (!src || src->GetLastStatus() != Gdiplus::Ok) {
        delete src;
        stream->Release();
        return nullptr;
    }

    int sw = static_cast<int>(src->GetWidth());
    int sh = static_cast<int>(src->GetHeight());
    if (exif.orientation >= 5 && exif.orientation <= 8) {
        orig_w = sh;
        orig_h = sw;
    } else {
        orig_w = sw;
        orig_h = sh;
    }

    int dw = sw;
    int dh = sh;
    if (max_dim > 0 && (sw > max_dim || sh > max_dim)) {
        double scale = static_cast<double>(max_dim) / std::max(sw, sh);
        dw = std::max(1, static_cast<int>(std::round(sw * scale)));
        dh = std::max(1, static_cast<int>(std::round(sh * scale)));
    }

    Gdiplus::Bitmap* out = new Gdiplus::Bitmap(dw, dh, PixelFormat32bppARGB);
    {
        Gdiplus::Graphics g(out);
        g.SetInterpolationMode(Gdiplus::InterpolationModeHighQualityBilinear);
        g.SetCompositingMode(Gdiplus::CompositingModeSourceCopy);
        g.DrawImage(src, 0, 0, dw, dh);
    }

    delete src;
    stream->Release();

    apply_exif_orientation(out, exif.orientation);
    return out;
}

Gdiplus::Bitmap* create_adjusted_bitmap(Gdiplus::Bitmap* src,
                                        int rotate_90_steps,
                                        const ImageAdjustments& adj,
                                        bool apply_crop) {
    if (!src) return nullptr;
    int w = static_cast<int>(src->GetWidth());
    int h = static_cast<int>(src->GetHeight());
    Gdiplus::Bitmap* copy = src->Clone(0, 0, w, h, PixelFormat32bppARGB);
    if (!copy || copy->GetLastStatus() != Gdiplus::Ok) {
        delete copy;
        return nullptr;
    }

    apply_user_rotation(copy, rotate_90_steps);
    apply_user_flips(copy, adj.flip_h, adj.flip_v);
    if (apply_crop && !adj.crop.is_full()) {
        copy = crop_bitmap_normalized(copy, adj.crop);
    }

    if (adj.has_pixel_adjustments()) {
        int cw = static_cast<int>(copy->GetWidth());
        int ch = static_cast<int>(copy->GetHeight());
        Gdiplus::Rect rect(0, 0, cw, ch);
        Gdiplus::BitmapData bd{};
        if (copy->LockBits(&rect, Gdiplus::ImageLockModeRead | Gdiplus::ImageLockModeWrite,
                           PixelFormat32bppARGB, &bd) == Gdiplus::Ok) {
            apply_adjustments_bgra(static_cast<uint8_t*>(bd.Scan0), cw, ch, bd.Stride, adj);
            copy->UnlockBits(&bd);
        }
    }
    return copy;
}

Gdiplus::Bitmap* create_watermarked_preview(Gdiplus::Bitmap* src,
                                            const WatermarkOptions& opts) {
    if (!src) return nullptr;
    int w = static_cast<int>(src->GetWidth());
    int h = static_cast<int>(src->GetHeight());
    Gdiplus::Bitmap* copy = src->Clone(0, 0, w, h, PixelFormat32bppARGB);
    if (!copy || copy->GetLastStatus() != Gdiplus::Ok) {
        delete copy;
        return nullptr;
    }
    draw_watermark_on_bitmap(copy, opts);
    return copy;
}

bool save_edited_image_file(const std::string& src_path_utf8,
                            const std::string& dst_path_utf8,
                            int rotate_90_steps,
                            const ImageAdjustments& adj,
                            int jpeg_quality,
                            std::string& error_msg) {
    std::vector<uint8_t> src_raw;
    if (!read_all_bytes_win(src_path_utf8, src_raw)) {
        error_msg = "No se pudo leer la foto original.";
        return false;
    }

    ExifData exif;
    read_exif_from_memory(src_raw.data(), std::min<size_t>(src_raw.size(), 131072), exif);

    Gdiplus::Bitmap* bmp = load_full_bitmap_from_bytes(src_raw, exif.orientation);
    if (!bmp) {
        error_msg = "No se pudo decodificar la imagen.";
        return false;
    }

    apply_user_rotation(bmp, rotate_90_steps);
    apply_user_flips(bmp, adj.flip_h, adj.flip_v);
    if (!adj.crop.is_full()) {
        bmp = crop_bitmap_normalized(bmp, adj.crop);
    }

    if (adj.has_pixel_adjustments()) {
        int cw = static_cast<int>(bmp->GetWidth());
        int ch = static_cast<int>(bmp->GetHeight());
        Gdiplus::Rect rect(0, 0, cw, ch);
        Gdiplus::BitmapData bd{};
        if (bmp->LockBits(&rect, Gdiplus::ImageLockModeRead | Gdiplus::ImageLockModeWrite,
                          PixelFormat32bppARGB, &bd) == Gdiplus::Ok) {
            apply_adjustments_bgra(static_cast<uint8_t*>(bd.Scan0), cw, ch, bd.Stride, adj);
            bmp->UnlockBits(&bd);
        }
    }

    std::vector<uint8_t> encoded;
    bool ok = encode_bitmap_to_jpeg_bytes(bmp, jpeg_quality, encoded);
    delete bmp;
    if (!ok) {
        error_msg = "Error al codificar la imagen JPEG.";
        return false;
    }

    // Re-attach EXIF from original JPEG and normalize Orientation to 1
    std::vector<uint8_t> with_exif;
    if (copy_exif_segment_in_memory(src_raw, encoded, with_exif)) {
        ExifPatch orient_patch;
        orient_patch.orientation = 1;
        std::vector<uint8_t> final_bytes;
        std::string ignored_err;
        if (patch_jpeg_exif_in_memory(with_exif, orient_patch, final_bytes, ignored_err)) {
            encoded = std::move(final_bytes);
        } else {
            encoded = std::move(with_exif);
        }
    }

    return write_all_bytes_atomic_win(dst_path_utf8, encoded, error_msg);
}

bool apply_watermark_to_file(const std::string& src_path_utf8,
                             const std::string& dst_path_utf8,
                             const WatermarkOptions& opts,
                             int jpeg_quality,
                             std::string& error_msg) {
    std::vector<uint8_t> src_raw;
    if (!read_all_bytes_win(src_path_utf8, src_raw)) {
        error_msg = "No se pudo leer la foto original.";
        return false;
    }

    ExifData exif;
    read_exif_from_memory(src_raw.data(), std::min<size_t>(src_raw.size(), 131072), exif);

    Gdiplus::Bitmap* bmp = load_full_bitmap_from_bytes(src_raw, exif.orientation);
    if (!bmp) {
        error_msg = "No se pudo decodificar la imagen.";
        return false;
    }

    draw_watermark_on_bitmap(bmp, opts);

    std::vector<uint8_t> encoded;
    bool ok = encode_bitmap_to_jpeg_bytes(bmp, jpeg_quality, encoded);
    delete bmp;
    if (!ok) {
        error_msg = "Error al guardar la foto con marca de agua.";
        return false;
    }

    // Preserve EXIF and reset orientation to 1
    std::vector<uint8_t> with_exif;
    if (copy_exif_segment_in_memory(src_raw, encoded, with_exif)) {
        ExifPatch orient_patch;
        orient_patch.orientation = 1;
        std::vector<uint8_t> final_bytes;
        std::string ignored_err;
        if (patch_jpeg_exif_in_memory(with_exif, orient_patch, final_bytes, ignored_err)) {
            encoded = std::move(final_bytes);
        } else {
            encoded = std::move(with_exif);
        }
    }

    return write_all_bytes_atomic_win(dst_path_utf8, encoded, error_msg);
}

HBITMAP create_thumbnail_hbitmap(const std::string& path_utf8, int size, bool dark_mode) {
    if (size < 32) size = 96;
    int ow = 0, oh = 0;
    Gdiplus::Bitmap* src = load_bitmap_for_preview(path_utf8, size * 2, ow, oh);
    if (!src) return nullptr;

    Gdiplus::Bitmap tile(size, size, PixelFormat32bppARGB);
    {
        Gdiplus::Graphics g(&tile);
        g.SetInterpolationMode(Gdiplus::InterpolationModeHighQualityBilinear);
        g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);

        Gdiplus::Color bg = dark_mode ? Gdiplus::Color(255, 30, 30, 34) : Gdiplus::Color(255, 255, 255, 255);
        g.Clear(bg);

        double sw = static_cast<double>(src->GetWidth());
        double sh = static_cast<double>(src->GetHeight());
        double pad = 4.0;
        double max_d = size - pad * 2.0;
        double scale = std::min(max_d / std::max(1.0, sw), max_d / std::max(1.0, sh));
        double dw = std::max(1.0, sw * scale);
        double dh = std::max(1.0, sh * scale);
        double dx = (size - dw) * 0.5;
        double dy = (size - dh) * 0.5;

        g.DrawImage(src,
                    static_cast<Gdiplus::REAL>(dx),
                    static_cast<Gdiplus::REAL>(dy),
                    static_cast<Gdiplus::REAL>(dw),
                    static_cast<Gdiplus::REAL>(dh));

        Gdiplus::Pen borderPen(dark_mode ? Gdiplus::Color(255, 72, 72, 78) : Gdiplus::Color(255, 200, 200, 205), 1.0f);
        g.DrawRectangle(&borderPen,
                        static_cast<Gdiplus::REAL>(dx),
                        static_cast<Gdiplus::REAL>(dy),
                        static_cast<Gdiplus::REAL>(dw - 1.0),
                        static_cast<Gdiplus::REAL>(dh - 1.0));
    }
    delete src;

    HBITMAP hbm = nullptr;
    Gdiplus::Color bg = dark_mode ? Gdiplus::Color(255, 30, 30, 34) : Gdiplus::Color(255, 255, 255, 255);
    tile.GetHBITMAP(bg, &hbm);
    return hbm;
}

HBITMAP create_folder_thumbnail_hbitmap(int size, bool dark_mode) {
    if (size < 32) size = 96;
    Gdiplus::Bitmap tile(size, size, PixelFormat32bppARGB);
    {
        Gdiplus::Graphics g(&tile);
        g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
        Gdiplus::Color bg = dark_mode ? Gdiplus::Color(255, 30, 30, 34) : Gdiplus::Color(255, 255, 255, 255);
        g.Clear(bg);

        float s = static_cast<float>(size);
        float mx = s * 0.12f;
        float my = s * 0.22f;
        float fw = s * 0.76f;
        float fh = s * 0.58f;

        // Back tab
        Gdiplus::SolidBrush backBr(Gdiplus::Color(255, 224, 168, 46));
        g.FillRectangle(&backBr, mx, my, fw * 0.42f, fh * 0.24f);
        g.FillRectangle(&backBr, mx, my + fh * 0.14f, fw, fh * 0.86f);

        // Front flap
        Gdiplus::SolidBrush frontBr(Gdiplus::Color(255, 245, 198, 72));
        g.FillRectangle(&frontBr, mx, my + fh * 0.24f, fw, fh * 0.76f);

        Gdiplus::Pen pen(Gdiplus::Color(255, 190, 138, 30), 1.5f);
        g.DrawRectangle(&pen, mx, my + fh * 0.24f, fw, fh * 0.76f);
    }

    HBITMAP hbm = nullptr;
    Gdiplus::Color bg = dark_mode ? Gdiplus::Color(255, 30, 30, 34) : Gdiplus::Color(255, 255, 255, 255);
    tile.GetHBITMAP(bg, &hbm);
    return hbm;
}

HBITMAP create_placeholder_thumbnail_hbitmap(int size, bool dark_mode) {
    if (size < 32) size = 96;
    Gdiplus::Bitmap tile(size, size, PixelFormat32bppARGB);
    {
        Gdiplus::Graphics g(&tile);
        g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
        Gdiplus::Color bg = dark_mode ? Gdiplus::Color(255, 30, 30, 34) : Gdiplus::Color(255, 255, 255, 255);
        g.Clear(bg);

        float s = static_cast<float>(size);
        float m = s * 0.10f;
        float w = s - m * 2.0f;
        float h = s - m * 2.0f;

        Gdiplus::SolidBrush cardBr(dark_mode ? Gdiplus::Color(255, 48, 48, 54) : Gdiplus::Color(255, 236, 238, 242));
        g.FillRectangle(&cardBr, m, m, w, h);

        Gdiplus::Pen borderPen(dark_mode ? Gdiplus::Color(255, 80, 80, 88) : Gdiplus::Color(255, 196, 200, 208), 1.0f);
        g.DrawRectangle(&borderPen, m, m, w, h);

        // Simple mountain + sun glyph
        Gdiplus::SolidBrush glyphBr(dark_mode ? Gdiplus::Color(255, 95, 100, 112) : Gdiplus::Color(255, 175, 182, 194));
        Gdiplus::PointF mtn[3] = {
            {m + w * 0.16f, m + h * 0.78f},
            {m + w * 0.45f, m + h * 0.40f},
            {m + w * 0.74f, m + h * 0.78f}
        };
        g.FillPolygon(&glyphBr, mtn, 3);
        g.FillEllipse(&glyphBr, m + w * 0.62f, m + h * 0.22f, w * 0.16f, h * 0.16f);
    }

    HBITMAP hbm = nullptr;
    Gdiplus::Color bg = dark_mode ? Gdiplus::Color(255, 30, 30, 34) : Gdiplus::Color(255, 255, 255, 255);
    tile.GetHBITMAP(bg, &hbm);
    return hbm;
}

#endif // _WIN32

} // namespace fotoexif
