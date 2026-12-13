#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>

namespace glowbox {
constexpr uint32_t capture_max_axis = 8192u;
constexpr uint64_t capture_max_pixels = 4096ULL * 4096ULL;
constexpr uint32_t capture_fallback_axis = 4096u;

struct ClampedExtent {
    uint32_t width = 0;
    uint32_t height = 0;
    bool clamped = false;
};

inline ClampedExtent clamp_capture_extent(uint32_t width, uint32_t height,
                                          uint32_t axis_cap = capture_max_axis) {
    if (!width || !height)
        return {width, height, false};
    const uint32_t effective_cap = std::max(1u, std::min(axis_cap, capture_max_axis));
    double scale = 1.0;
    if (width > effective_cap || height > effective_cap)
        scale = std::min(scale, double(effective_cap) / double(std::max(width, height)));
    const double pixels = double(width) * double(height);
    if (pixels > double(capture_max_pixels))
        scale = std::min(scale, std::sqrt(double(capture_max_pixels) / pixels));
    if (scale >= 1.0)
        return {width, height, false};
    uint32_t cw = std::max(1u, uint32_t(std::floor(double(width) * scale)));
    uint32_t ch = std::max(1u, uint32_t(std::floor(double(height) * scale)));
    cw = std::min(cw, effective_cap);
    ch = std::min(ch, effective_cap);
    while (uint64_t(cw) * uint64_t(ch) > capture_max_pixels) {
        if (cw >= ch && cw > 1u)
            --cw;
        else if (ch > 1u)
            --ch;
        else
            break;
    }
    return {cw, ch, cw != width || ch != height};
}
} // namespace glowbox
