#pragma once

#include "effects/perceptual_color.hpp"
#include "compositor/compositor.hpp"

namespace glowbox::move {
struct Animation {
    std::vector<std::pair<float, float>> values;
    color::Transition colors[7];
    bool rim = false, layers = false, light = true;
    bool interpolate_rim = false, interpolate_shadow = false, interpolate_reactive = false,
         interpolate_screen = false;
};

float move_eased(float t, int easing, int curve);
Animation animation_between(const Compositor *a, const Compositor *b);
void animate(Compositor *f, const Animation &animation, float progress);
bool equal_settings(obs_data_t *a, obs_data_t *b, bool continuous = false);
} // namespace glowbox::move
