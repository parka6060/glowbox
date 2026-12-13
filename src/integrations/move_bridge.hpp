#pragma once

#include "move_animation.hpp"
#include "effects/atmosphere.hpp"

namespace glowbox::move {
struct AtmosphereMorphState {
    bool active = false;
    obs_source_t *source_a = nullptr, *source_b = nullptr; // retained refs during active transition
    ParticleSettings start_settings, end_settings;
    ParticleMotion motion;
    ParticleMotion target_motion;
    double time = 0;
    float motion_speed = 1;
    uint64_t last_ns = 0, revision = 1;
    AtmosphereMorphOverride overrides[2];
};
// clear() releases the endpoint refs and render targets.
struct TransitionEndpoint {
    RimLightGeometry rim_geometry[2];
    vec2 shadow_pivot[2] = {{.5f, .5f}, {.5f, .5f}};
    ReactiveGeometry spatial_geometry[2];
    obs_scene_t *treatment_scene = nullptr;
    obs_source_t *treatment_filter = nullptr;
    obs_source_t *endpoint_compositor_ref = nullptr;
    gs_texrender_t *output_target = nullptr;
};
struct Bridge {
    obs_source_t *source; // borrowed, OBS owns this filter
    obs_source_t *from = nullptr, *to = nullptr;
    TransitionEndpoint endpoints[2];
    AtmosphereMorphState atmosphere_morph;
    // owns both refs, release_captures() removes the filters and releases them
    std::vector<std::pair<obs_source_t *, obs_source_t *>> tags;
    bool attempted = false, ready = false, warned = false, identical = false;
    int easing = 0, easing_curve = 0;
    bool primed = false, animated = false, one_mode = false, interpolate = false;
    Animation animation;
    gs_effect_t *fade_effect = nullptr;
    gs_texrender_t *placement_replay = nullptr;
    bool replay_placements = false, has_group_inputs = false, has_recursive_groups = false;
    bool one_side_glowbox = false;
    std::vector<obs_source_t *> group_moves; // borrowed from tags
    std::vector<DetachedAtmosphereEmitter> detached_emitters;
    uint64_t detached_last_ns = 0, frame_seq = 0;
    uint64_t completed = 0, pair_start = 0;
};
} // namespace glowbox::move
