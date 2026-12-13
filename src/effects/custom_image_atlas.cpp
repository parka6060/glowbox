#include "effects/custom_image_atlas.hpp"
#include "effects/perceptual_color.hpp"

#include <graphics/graphics.h>
#include <util/bmem.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <sstream>

namespace glowbox {
namespace {

namespace fs = std::filesystem;

struct LinearRgba {
    float r = 0.f;
    float g = 0.f;
    float b = 0.f;
    float a = 0.f;
};

struct CandidateFile {
    std::string utf8_path;
    std::string sort_key;
    std::string exact_name;
    uintmax_t size = 0;
    long long mtime = 0;
};

std::string to_lower_ascii(std::string text) {
    for (char &ch : text)
        ch = char(std::tolower(static_cast<unsigned char>(ch)));
    return text;
}

fs::path path_from_utf8(const std::string &utf8) {
    return utf8.empty() ? fs::path{} : fs::u8path(utf8);
}

std::vector<CandidateFile> gather_candidates(int source_mode, const std::string &file_path,
                                             const std::string &folder_path) {
    std::vector<CandidateFile> out;
    std::error_code ec;

    if (source_mode == 0) {
        if (file_path.empty()) return out;
        const fs::path p = path_from_utf8(file_path);
        const fs::file_status st = fs::status(p, ec);
        if (ec || !fs::is_regular_file(st)) return out;
        const uintmax_t size = fs::file_size(p, ec);
        if (ec) return out;
        const auto mtime = fs::last_write_time(p, ec);
        const long long ticks = ec ? 0LL : static_cast<long long>(mtime.time_since_epoch().count());
        const std::string name = p.filename().u8string();
        out.push_back({file_path, to_lower_ascii(name), name, size, ticks});
        return out;
    }

    if (folder_path.empty()) return out;
    const fs::path dir = path_from_utf8(folder_path);
    const fs::file_status dir_st = fs::status(dir, ec);
    if (ec || !fs::is_directory(dir_st)) return out;

    fs::directory_iterator it(dir, fs::directory_options::skip_permission_denied, ec);
    if (ec) return out;
    for (; !ec && it != fs::directory_iterator(); it.increment(ec)) {
        const auto &entry = *it;
        std::error_code entry_ec;
        if (!entry.is_regular_file(entry_ec) || entry_ec) continue;
        const fs::path &ep = entry.path();
        const std::string ext = to_lower_ascii(ep.extension().u8string());
        if (!is_supported_custom_image_extension(ext)) continue;
        const uintmax_t size = entry.file_size(entry_ec);
        if (entry_ec) continue;
        const auto mtime = entry.last_write_time(entry_ec);
        const long long ticks = entry_ec ? 0LL : static_cast<long long>(mtime.time_since_epoch().count());
        const std::string name = ep.filename().u8string();
        out.push_back({ep.u8string(), to_lower_ascii(name), name, size, ticks});
    }

    std::sort(out.begin(), out.end(), [](const CandidateFile &a, const CandidateFile &b) {
        if (a.sort_key != b.sort_key) return a.sort_key < b.sort_key;
        return a.exact_name < b.exact_name;
    });
    return out;
}

LinearRgba read_decoded_texel(const uint8_t *raw, gs_color_format format, size_t index) {
    float r_srgb = 0.f;
    float g_srgb = 0.f;
    float b_srgb = 0.f;
    float a = 0.f;
    bool already_opaque = false;

    if (format == GS_RGBA16) {
        const uint16_t *p = reinterpret_cast<const uint16_t *>(raw) + index * 4;
        r_srgb = float(p[0]) / 65535.f;
        g_srgb = float(p[1]) / 65535.f;
        b_srgb = float(p[2]) / 65535.f;
        a = float(p[3]) / 65535.f;
    } else {
        const uint8_t *p = raw + index * 4;
        switch (format) {
        case GS_RGBA:
        case GS_RGBA_UNORM:
            r_srgb = float(p[0]) / 255.f;
            g_srgb = float(p[1]) / 255.f;
            b_srgb = float(p[2]) / 255.f;
            a = float(p[3]) / 255.f;
            break;
        case GS_BGRX:
        case GS_BGRX_UNORM:
            already_opaque = true;
            b_srgb = float(p[0]) / 255.f;
            g_srgb = float(p[1]) / 255.f;
            r_srgb = float(p[2]) / 255.f;
            a = 1.f;
            break;
        case GS_BGRA:
        case GS_BGRA_UNORM:
        default:
            b_srgb = float(p[0]) / 255.f;
            g_srgb = float(p[1]) / 255.f;
            r_srgb = float(p[2]) / 255.f;
            a = float(p[3]) / 255.f;
            break;
        }
    }

    a = std::clamp(a, 0.f, 1.f);
    if (a <= 0.f) return {};

    // OBS premultiplies sRGB bytes during decode, so recover straight sRGB before converting to linear.
    if (!already_opaque && a < 1.f) {
        r_srgb = std::clamp(r_srgb / a, 0.f, 1.f);
        g_srgb = std::clamp(g_srgb / a, 0.f, 1.f);
        b_srgb = std::clamp(b_srgb / a, 0.f, 1.f);
    }
    return {
        color::decode(std::clamp(r_srgb, 0.f, 1.f)) * a,
        color::decode(std::clamp(g_srgb, 0.f, 1.f)) * a,
        color::decode(std::clamp(b_srgb, 0.f, 1.f)) * a,
        a,
    };
}

bool decode_to_linear_tile(const std::string &path, std::vector<LinearRgba> &tile_out, bool symbol_tile = false) {
    gs_color_format format = GS_UNKNOWN;
    uint32_t src_w = 0;
    uint32_t src_h = 0;
    std::unique_ptr<uint8_t, decltype(&bfree)> raw(gs_create_texture_file_data2(path.c_str(), GS_IMAGE_ALPHA_PREMULTIPLY,
                                                &format, &src_w, &src_h), bfree);
    if (!raw) return false;
    if (!src_w || !src_h || src_w > 16384 || src_h > 16384 ||
        (format != GS_BGRA && format != GS_BGRA_UNORM && format != GS_RGBA &&
         format != GS_RGBA_UNORM && format != GS_BGRX && format != GS_BGRX_UNORM &&
         format != GS_RGBA16)) {
        return false;
    }

    const int tile = int(symbol_tile ? custom_symbol_tile_size : custom_image_tile_size);
    tile_out.assign(size_t(tile) * size_t(tile), LinearRgba{});

    const int pad = symbol_tile ? int(custom_symbol_tile_size / 4) : custom_image_tile_pad;
    const float inner = float(tile - 2 * pad);
    const float scale = std::min(inner / float(src_w), inner / float(src_h));
    const float dst_w = float(src_w) * scale;
    const float dst_h = float(src_h) * scale;
    const float offset_x = (float(tile) - dst_w) * .5f;
    const float offset_y = (float(tile) - dst_h) * .5f;

    const auto sample_src_bilinear = [&](float sx, float sy) -> LinearRgba {
        if (sx < -.5f || sy < -.5f || sx > float(src_w) - .5f || sy > float(src_h) - .5f)
            return {};
        const float cx = std::clamp(sx, 0.f, float(src_w - 1));
        const float cy = std::clamp(sy, 0.f, float(src_h - 1));
        const int x0 = int(std::floor(cx));
        const int y0 = int(std::floor(cy));
        const int x1 = std::min(x0 + 1, int(src_w - 1));
        const int y1 = std::min(y0 + 1, int(src_h - 1));
        const float fx = cx - float(x0);
        const float fy = cy - float(y0);
        const auto p00 = read_decoded_texel(raw.get(), format, size_t(y0) * src_w + x0);
        const auto p10 = read_decoded_texel(raw.get(), format, size_t(y0) * src_w + x1);
        const auto p01 = read_decoded_texel(raw.get(), format, size_t(y1) * src_w + x0);
        const auto p11 = read_decoded_texel(raw.get(), format, size_t(y1) * src_w + x1);
        const float w00 = (1.f - fx) * (1.f - fy);
        const float w10 = fx * (1.f - fy);
        const float w01 = (1.f - fx) * fy;
        const float w11 = fx * fy;
        return {
            p00.r * w00 + p10.r * w10 + p01.r * w01 + p11.r * w11,
            p00.g * w00 + p10.g * w10 + p01.g * w01 + p11.g * w11,
            p00.b * w00 + p10.b * w10 + p01.b * w01 + p11.b * w11,
            p00.a * w00 + p10.a * w10 + p01.a * w01 + p11.a * w11,
        };
    };

    const float inv_scale = 1.f / std::max(scale, 1e-6f);
    for (int y = pad; y < tile - pad; ++y) {
        const float sy0 = (float(y) - offset_y) * inv_scale;
        const float sy1 = (float(y + 1) - offset_y) * inv_scale;
        if (sy1 <= 0.f || sy0 >= float(src_h)) continue;
        for (int x = pad; x < tile - pad; ++x) {
            const float sx0 = (float(x) - offset_x) * inv_scale;
            const float sx1 = (float(x + 1) - offset_x) * inv_scale;
            if (sx1 <= 0.f || sx0 >= float(src_w)) continue;

            LinearRgba accum{};
            if (inv_scale > 1.f) {
                const int iy0 = std::max(0, int(std::floor(sy0)));
                const int iy1 = std::min(int(src_h) - 1, int(std::floor(sy1 - 1e-4f)));
                const int ix0 = std::max(0, int(std::floor(sx0)));
                const int ix1 = std::min(int(src_w) - 1, int(std::floor(sx1 - 1e-4f)));
                float weight_sum = 0.f;
                for (int iy = iy0; iy <= iy1; ++iy) {
                    const float wy = std::min(sy1, float(iy + 1)) - std::max(sy0, float(iy));
                    if (wy <= 0.f) continue;
                    for (int ix = ix0; ix <= ix1; ++ix) {
                        const float wx = std::min(sx1, float(ix + 1)) - std::max(sx0, float(ix));
                        if (wx <= 0.f) continue;
                        const float w = wx * wy;
                        const auto s = read_decoded_texel(raw.get(), format, size_t(iy) * src_w + ix);
                        accum.r += s.r * w;
                        accum.g += s.g * w;
                        accum.b += s.b * w;
                        accum.a += s.a * w;
                        weight_sum += w;
                    }
                }
                if (weight_sum > 0.f) {
                    // Divide by full pixel footprint in source coordinates so edges feather cleanly.
                    const float full_area = (sx1 - sx0) * (sy1 - sy0);
                    const float norm = 1.f / std::max(weight_sum, full_area);
                    accum.r *= norm;
                    accum.g *= norm;
                    accum.b *= norm;
                    accum.a *= norm;
                }
            } else {
                const float cx = (sx0 + sx1) * .5f - .5f;
                const float cy = (sy0 + sy1) * .5f - .5f;
                accum = sample_src_bilinear(cx, cy);
                const float cov_x = std::clamp(std::min(sx1, float(src_w)) - std::max(sx0, 0.f), 0.f, sx1 - sx0) /
                                    std::max(sx1 - sx0, 1e-6f);
                const float cov_y = std::clamp(std::min(sy1, float(src_h)) - std::max(sy0, 0.f), 0.f, sy1 - sy0) /
                                    std::max(sy1 - sy0, 1e-6f);
                const float cov = cov_x * cov_y;
                accum.r *= cov;
                accum.g *= cov;
                accum.b *= cov;
                accum.a *= cov;
            }
            tile_out[size_t(y) * tile + x] = accum;
        }
    }
    return true;
}

inline void add_scaled(LinearRgba &acc, const LinearRgba &s, float w) {
    acc.r += s.r * w;
    acc.g += s.g * w;
    acc.b += s.b * w;
    acc.a += s.a * w;
}

inline void add_scaled(float &acc, float s, float w) {
    acc += s * w;
}

inline LinearRgba scale_sample(const LinearRgba &s, float k) {
    return {s.r * k, s.g * k, s.b * k, s.a * k};
}

inline float scale_sample(float s, float k) {
    return s * k;
}

std::vector<float> make_gaussian_kernel(float sigma, float radius_mult, int max_radius) {
    const int radius = std::min(max_radius, std::max(1, int(std::ceil(sigma * radius_mult))));
    std::vector<float> kernel(size_t(radius * 2 + 1));
    float sum = 0.f;
    const float inv_2s2 = 1.f / (2.f * sigma * sigma);
    for (int i = -radius; i <= radius; ++i) {
        const float w = std::exp(-float(i * i) * inv_2s2);
        kernel[size_t(i + radius)] = w;
        sum += w;
    }
    for (float &w : kernel) w /= sum;
    return kernel;
}

template <class Sample>
std::vector<Sample> separable_gaussian_blur(const std::vector<Sample> &src, int tile, float sigma,
                                            float radius_mult, bool fade_border) {
    const auto kernel = make_gaussian_kernel(sigma, radius_mult, tile - 1);
    const int radius = int(kernel.size() - 1) / 2;
    std::vector<Sample> temp(size_t(tile) * size_t(tile), Sample{});
    for (int y = 0; y < tile; ++y) {
        const size_t row = size_t(y) * size_t(tile);
        for (int x = 0; x < tile; ++x) {
            Sample acc{};
            const int lo = std::max(0, x - radius);
            const int hi = std::min(tile - 1, x + radius);
            for (int k = lo; k <= hi; ++k)
                add_scaled(acc, src[row + size_t(k)], kernel[size_t(k - x + radius)]);
            temp[row + size_t(x)] = acc;
        }
    }
    std::vector<Sample> dst(size_t(tile) * size_t(tile), Sample{});
    for (int y = 0; y < tile; ++y) {
        float edge_y = 1.f;
        if (fade_border) {
            const float ty = std::clamp(float(std::min(y, tile - 1 - y)) / 8.f, 0.f, 1.f);
            edge_y = ty * ty * (3.f - 2.f * ty);
        }
        for (int x = 0; x < tile; ++x) {
            Sample acc{};
            const int lo = std::max(0, y - radius);
            const int hi = std::min(tile - 1, y + radius);
            for (int k = lo; k <= hi; ++k)
                add_scaled(acc, temp[size_t(k) * size_t(tile) + size_t(x)], kernel[size_t(k - y + radius)]);
            if (fade_border) {
                const float tx = std::clamp(float(std::min(x, tile - 1 - x)) / 8.f, 0.f, 1.f);
                const float edge_x = tx * tx * (3.f - 2.f * tx);
                acc = scale_sample(acc, edge_x * edge_y);
            }
            dst[size_t(y) * size_t(tile) + size_t(x)] = acc;
        }
    }
    return dst;
}

void blur_tile_separable(const std::vector<LinearRgba> &src, float sigma, std::vector<LinearRgba> &dst) {
    constexpr int tile = int(custom_image_tile_size);
    if (sigma <= .01f) {
        dst = src;
        return;
    }
    // Keep outermost tile border transparent so shader UV clamping never reveals a box seam.
    dst = separable_gaussian_blur(src, tile, sigma, 2.5f, true);
}

uint8_t float_to_u8(float v) {
    return uint8_t(std::clamp(std::lround(std::clamp(v, 0.f, 1.f) * 255.f), 0L, 255L));
}

uint16_t float_to_half(float value) {
    uint32_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    const uint32_t sign = (bits >> 16) & 0x8000U;
    int exponent = int((bits >> 23) & 0xffU) - 127 + 15;
    uint32_t mantissa = bits & 0x7fffffU;
    if (exponent <= 0) {
        if (exponent < -10) return uint16_t(sign);
        mantissa = (mantissa | 0x800000U) >> unsigned(1 - exponent);
        return uint16_t(sign | ((mantissa + 0x1000U) >> 13));
    }
    if (exponent >= 31) return uint16_t(sign | 0x7bffU);
    mantissa += 0x1000U;
    if (mantissa & 0x800000U) { mantissa = 0; ++exponent; }
    if (exponent >= 31) return uint16_t(sign | 0x7bffU);
    return uint16_t(sign | (uint32_t(exponent) << 10) | (mantissa >> 13));
}

std::vector<float> blur_alpha(const std::vector<float> &source, float sigma) {
    constexpr int tile = int(custom_symbol_tile_size);
    if (sigma < .001f) return source;
    return separable_gaussian_blur(source, tile, sigma, 4.f, false);
}

void append_symbol_material(const std::vector<LinearRgba> &tile,
                            std::vector<uint16_t> &atlas, unsigned image_index) {
    constexpr int size = int(custom_symbol_tile_size);
    std::vector<float> alpha(size_t(size) * size);
    for (size_t i = 0; i < alpha.size(); ++i) alpha[i] = tile[i].a;
    const size_t image_base = size_t(image_index) * custom_symbol_atlas_width * size * 2;
    for (unsigned level = 0; level < custom_symbol_blur_levels; ++level) {
        const float sigma = float(level) * .09f * (float(size) / 5.f);
        const auto stroke = blur_alpha(alpha, sigma);
        const auto halo = blur_alpha(alpha, std::sqrt(sigma * sigma + std::pow(.18f * size / 5.f, 2.f)));
        for (int y = 0; y < size; ++y) for (int x = 0; x < size; ++x) {
            const size_t src = size_t(y) * size + x;
            const size_t dst = image_base + (size_t(y) * custom_symbol_atlas_width +
                                               size_t(level) * size + x) * 2;
            atlas[dst] = float_to_half(stroke[src]);
            atlas[dst + 1] = float_to_half(halo[src] * .16f);
        }
    }
}

std::string selection_signature(int mode, const std::string &path, const std::vector<CandidateFile> &candidates) {
    std::ostringstream signature;
    signature << mode << '|' << path << '|' << candidates.size();
    for (const auto &file : candidates)
        signature << '|' << file.exact_name << ':' << file.size << ':' << file.mtime;
    return signature.str();
}

} // namespace

bool is_supported_custom_image_extension(const std::string &ext_lower) {
    return ext_lower == ".png" || ext_lower == ".webp" || ext_lower == ".jpg" ||
           ext_lower == ".jpeg" || ext_lower == ".bmp" || ext_lower == ".tga";
}

std::string compute_custom_image_signature(int source_mode, const std::string &file_path,
                                           const std::string &folder_path) {
    const int mode = source_mode == 1 ? 1 : 0;
    const auto candidates = gather_candidates(mode, file_path, folder_path);
    return selection_signature(mode, mode == 0 ? file_path : folder_path, candidates);
}

std::shared_ptr<CustomImageAtlasData> build_custom_image_atlas(int source_mode, const std::string &file_path,
                                                               const std::string &folder_path,
                                                               uint64_t revision) {
    return build_custom_image_atlas_with_symbols(source_mode, file_path, folder_path, revision, false);
}

std::shared_ptr<CustomImageAtlasData> build_custom_image_atlas_with_symbols(
    int source_mode, const std::string &file_path, const std::string &folder_path,
    uint64_t revision, bool include_symbol_materials, std::function<bool()> cancelled) {
    const int mode = source_mode == 1 ? 1 : 0;
    auto atlas = std::make_shared<CustomImageAtlasData>();
    atlas->revision = revision;
    const auto candidates = gather_candidates(mode, file_path, folder_path);
    atlas->signature = selection_signature(mode, mode == 0 ? file_path : folder_path, candidates);

    if ((mode == 0 && file_path.empty()) || (mode == 1 && folder_path.empty()))
        return atlas;

    std::vector<std::vector<LinearRgba>> decoded_tiles;
    std::vector<std::vector<LinearRgba>> symbol_tiles;
    decoded_tiles.reserve(std::min<size_t>(candidates.size(), custom_image_max_count));
    symbol_tiles.reserve(std::min<size_t>(candidates.size(), custom_image_max_count));

    for (const auto &c : candidates) {
        if (cancelled && cancelled()) return {};
        if (decoded_tiles.size() >= custom_image_max_count)
            break;
        std::vector<LinearRgba> base_tile;
        std::vector<LinearRgba> symbol_tile;
        if (decode_to_linear_tile(c.utf8_path, base_tile) &&
            (!include_symbol_materials || decode_to_linear_tile(c.utf8_path, symbol_tile, true))) {
            decoded_tiles.push_back(std::move(base_tile));
            if (include_symbol_materials) symbol_tiles.push_back(std::move(symbol_tile));
        } else {
            ++atlas->skipped_count;
            if (atlas->first_skipped_path.empty()) atlas->first_skipped_path = c.utf8_path;
        }
    }

    if (decoded_tiles.empty()) {
        atlas->error = mode == 0 ? "Image file could not be loaded."
                                 : "No readable images found in folder.";
        return atlas;
    }

    const unsigned count = unsigned(decoded_tiles.size());
    atlas->image_count = count;
    atlas->width = custom_image_atlas_width;
    atlas->height = custom_image_tile_size * count;
    atlas->pixels.resize(size_t(atlas->width) * size_t(atlas->height) * 4, 0);
    if (include_symbol_materials)
        atlas->symbol_material_pixels.resize(size_t(custom_symbol_atlas_width) * custom_symbol_tile_size * count * 2);

    constexpr std::array<float, custom_image_blur_levels> sigmas = {0.f, 2.2f, 5.4f, 10.5f};
    std::vector<LinearRgba> blurred;
    for (unsigned idx = 0; idx < count; ++idx) {
        if (cancelled && cancelled()) return {};
        if (include_symbol_materials)
            append_symbol_material(symbol_tiles[idx], atlas->symbol_material_pixels, idx);
        const size_t y_base = size_t(idx) * custom_image_tile_size;
        if (std::none_of(decoded_tiles[idx].begin(), decoded_tiles[idx].end(),
                         [](const LinearRgba &p) { return float_to_u8(p.a) != 0; }))
            atlas->empty_tiles |= 1u << idx;
        for (uint32_t level = 0; level < custom_image_blur_levels; ++level) {
            blur_tile_separable(decoded_tiles[idx], sigmas[level], blurred);
            const size_t x_base = size_t(level) * custom_image_tile_size;
            for (uint32_t y = 0; y < custom_image_tile_size; ++y) {
                for (uint32_t x = 0; x < custom_image_tile_size; ++x) {
                    const LinearRgba &p = blurred[size_t(y) * custom_image_tile_size + x];
                    const size_t out_i = ((y_base + y) * atlas->width + (x_base + x)) * 4;
                    atlas->pixels[out_i + 0] = float_to_u8(color::encode(p.r));
                    atlas->pixels[out_i + 1] = float_to_u8(color::encode(p.g));
                    atlas->pixels[out_i + 2] = float_to_u8(color::encode(p.b));
                    atlas->pixels[out_i + 3] = float_to_u8(p.a);
                }
            }
        }
    }

    return atlas;
}

} // namespace glowbox
