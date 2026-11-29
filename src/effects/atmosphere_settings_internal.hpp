#pragma once
#include <obs-module.h>

namespace glowbox::atmosphere_detail {

inline constexpr float depth_placement_presets[4][2] = {
    {.05f, .95f}, // Full Scene
    {.82f, .98f}, // Behind Subject
    {.55f, .92f}, // Around Subject
    {.05f, .72f}, // In Front of Subject
};

void effective_depth_bounds(obs_data_t *s, float &near_d, float &far_d);
int infer_depth_placement(float near_d, float far_d);
bool apply_depth_placement(obs_data_t *s, int choice);
bool sync_depth_placement_control(obs_data_t *s);
void set_fade_and_lift_defaults(obs_data_t *settings);
int preset_motion_shape(int mode, int shape);

} // namespace glowbox::atmosphere_detail
