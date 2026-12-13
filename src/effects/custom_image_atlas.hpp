#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace glowbox {

constexpr uint32_t custom_image_tile_size = 128;
constexpr uint32_t custom_image_blur_levels = 4;
constexpr uint32_t custom_image_atlas_width = custom_image_tile_size * custom_image_blur_levels;
constexpr unsigned custom_image_max_count = 13;
constexpr int custom_image_tile_pad = 14;
constexpr uint32_t custom_symbol_tile_size = 256;
constexpr uint32_t custom_symbol_blur_levels = 8;
constexpr uint32_t custom_symbol_atlas_width = custom_symbol_tile_size * custom_symbol_blur_levels;

struct CustomImageAtlasData {
    uint32_t width = 0;
    uint32_t height = 0;
    unsigned image_count = 0;
    unsigned empty_tiles = 0; // One bit per image with no visible atlas texels.
    unsigned skipped_count = 0;
    uint64_t revision = 0;
    std::string signature;
    std::string error;
    std::string first_skipped_path;
    // RGBA8 premultiplied linear values encoded with sRGB transfer on RGB for hardware sRGB sampling.
    std::vector<uint8_t> pixels;
    // Per image: eight horizontal RG16F tiles (coverage and wide halo).
    std::vector<uint16_t> symbol_material_pixels;

    bool valid() const {
        return image_count > 0 && width > 0 && height > 0 &&
               pixels.size() == size_t(width) * size_t(height) * 4;
    }
};

bool is_supported_custom_image_extension(const std::string &ext_lower);

std::string compute_custom_image_signature(int source_mode, const std::string &file_path,
                                           const std::string &folder_path);

std::shared_ptr<CustomImageAtlasData> build_custom_image_atlas(int source_mode, const std::string &file_path,
                                                               const std::string &folder_path,
                                                               uint64_t revision);
std::shared_ptr<CustomImageAtlasData> build_custom_image_atlas_with_symbols(
    int source_mode, const std::string &file_path, const std::string &folder_path,
    uint64_t revision, bool include_symbol_materials, std::function<bool()> cancelled = {});

} // namespace glowbox
