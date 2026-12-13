#pragma once
#include "scene/scene_depth.hpp"
#include <obs-module.h>
#include <graphics/matrix4.h>
#include <graphics/vec2.h>
#include <graphics/vec4.h>
#include <algorithm>
#include <cmath>
#include <string>

namespace glowbox {
constexpr unsigned max_particles = 1500;
constexpr float min_blink_rate = .25f;
enum class ParticleMode {
    Dust = 0,
    Fireflies = 1,
    Rain = 2,
    Snow = 3,
    Ember = 4,
    Custom = 5,
    Hearts = 6,
    Stars = 7,
    CustomImage = 8,
};
// Append IDs: saved scenes and the particle shader share these values.
enum class ParticleShape {
    SoftRound = 0,
    Grain = 1,
    Flake = 2,
    Firefly = 3,
    Rain = 4,
    Snow = 5,
    Heart = 6,
    Star = 7,
    CustomImage = 8,
    Fleck = 9,
};
enum class ParticleBlend { Normal = 0, Screen = 1, Overlay = 2 };
constexpr bool is_symbol_shape(int shape) {
    return shape == int(ParticleShape::Heart) || shape == int(ParticleShape::Star);
}
constexpr bool is_custom_image_shape(int shape) {
    return shape == int(ParticleShape::CustomImage);
}
constexpr bool uses_firefly_motion(int shape) {
    return shape == int(ParticleShape::Firefly) || is_symbol_shape(shape);
}
enum class CustomImageSource {
    SingleImage = 0,
    EmoteFolder = 1,
};
enum class CustomMotionStyle {
    RainDown = 0,
    FallDrift = 1,
    FloatSpawn = 2,
    Rise = 3,
};
enum class PlaybackMode {
    Continuous = 0,
    OneShotBurst = 1,
};
enum class MoveMorphMode {
    AutoMorph = 0,
    CrossFadeOnly = 1,
    CustomLinkName = 2,
};
enum class CastLightDepth {
    Soft3D = 0,
    AllPlanes2D = 1,
};
enum class DepthPlacement {
    FullScene = 0,
    BehindSubject = 1,
    AroundSubject = 2,
    InFrontOfSubject = 3,
    CustomRange = 4,
    AtSubjectPlane = 5,
    FollowBehind = 6,
    FollowAround = 7,
    FollowInFront = 8,
};
enum class BounceEnd {
    FadeOut = 0,
    FallOffScreen = 1,
};
enum class ParticleAreaMode {
    SpawnArea = 0,
    ClipToBox = 1,
};
struct ParticleAreaRegion {
    bool active = false;
    vec2 origin = {0.f, 0.f};
    vec2 axis_u = {1920.f, 0.f};
    vec2 axis_v = {0.f, 1080.f};
};
constexpr unsigned max_subject_boxes = 8;
constexpr float particle_cooling_end_age(float strength) {
    return .32f + (.92f - .32f) * strength;
}

struct SubjectAvoidBoxes {
    unsigned count = 0;
    float subject_plane = 1.f;
    vec4 boxes[max_subject_boxes] = {};
};
struct ParticleSettings {
    int mode = 0;
    unsigned count = 160, seed = 17;
    int shape = 0;
    // -1 preserves legacy behavior for callers that only set the appearance shape.
    int motion_shape = -1;
    int motion_artwork() const { return motion_shape >= 0 ? motion_shape : shape; }
    bool symbol_style = false;
    bool motion_style_override = false;
    int blink_override = -1; // Old callers inherit blinking from their selected artwork.
    uint32_t end_color = 0xff0a0a0bU; // OBS packed ABGR
    bool fleck = false;
    bool heat_updraft = false;
    bool cool_glow = false;
    bool cool_to_ash = false;
    bool has_burn_lifetime() const {
        // A cinder burns out and is replaced even when its own glow is steady or off.
        return heat_updraft || fleck;
    }
    bool has_ash_body() const { return fleck && cool_to_ash && body > 0.f; }
    float size = 1.4f, speed = .35f, response = .6f;
    float shadow_darkening = 0;
    float depth_scale = 1.f;
    float avoid_subject = 0.f;
    bool show_depth_guide = false;
    float size_variation = 1, turbulence = 1, swirl_size = 1;
    float direction = 90, drift = 0, opacity = 1;
    float near_depth = .74545455f, far_depth = .85454545f;
    int depth_placement = int(DepthPlacement::CustomRange);
    float behind_subject_weight = 1.f;
    float softness = 1, emission = 0, body = 0, pulse = 0;
    ParticleBlend material_blend = ParticleBlend::Normal;
    float cast_light = 0, light_range = 160;
    int cast_light_depth = int(CastLightDepth::Soft3D);
    float rain_splashes = 0, splash_size = 3.5f;
    float impact_width = 4.f, splash_variation = .35f;
    float rain_speed = 600, rain_length = 24, rain_sheen = .6f, rain_shape_variation = .7f;
    float rain_shimmer = 1.f;
    float snow_speed = 120;
    float heat = .75f; // Initial warmth and fallback for looks saved before the controls split.
    float fade_end_age = -1.f, lift_strength = -1.f;
    float fade_age() const { return fade_end_age < 0.f ? particle_cooling_end_age(heat) : fade_end_age; }
    float rise_lift() const { return lift_strength < 0.f ? heat : lift_strength; }
    float updraft_speed = 110.f;
    float blink_rhythm = 1.f, wander = .6f;
    float depth = .8f;
    bool volume = false;
    bool legacy_drift = true;
    int area_mode = int(ParticleAreaMode::SpawnArea);
    float area_concentration = 1.f, area_feather = .35f;
    ParticleAreaRegion area;
    SubjectAvoidBoxes subject_boxes;
    int custom_image_source = int(CustomImageSource::SingleImage);
    std::string custom_image_path;
    std::string custom_image_folder;
    int custom_motion_style = int(CustomMotionStyle::RainDown);
    float subject_bounce = 0.f;
    bool uses_subject_bounce() const { return shape != int(ParticleShape::Rain) && subject_bounce > 0.f; }
    int bounce_end = int(BounceEnd::FadeOut);
    float subject_knock = 0.f;
    int playback_mode = int(PlaybackMode::Continuous);
    float burst_duration = 2.5f;
    int move_morph_mode = 0;
    std::string move_link_name;
    vec4 color = {1, 1, 1, 1}; // display RGB
};
using AtmosphereBurstTriggerFn = void (*)(obs_source_t *);
using AtmosphereImageStatusFn = std::string (*)(obs_source_t *);
void set_atmosphere_ui_hooks(AtmosphereBurstTriggerFn trigger_fn, AtmosphereImageStatusFn status_fn);
bool equal_area_region(const ParticleAreaRegion &a, const ParticleAreaRegion &b);
bool particle_area_covers_canvas(const ParticleAreaRegion &region);
ParticleAreaRegion compute_particle_area_region(const matrix4 &transform, const obs_sceneitem_crop &crop,
                                                uint32_t scene_width, uint32_t scene_height);
ParticleAreaRegion lerp_area_region(const ParticleAreaRegion &a, const ParticleAreaRegion &b, float t);
int infer_particle_mode(obs_data_t *);
bool sync_particle_mode_bank(obs_data_t *);
ParticleSettings read_particle_settings(obs_data_t *);
inline bool is_at_subject_plane(const ParticleSettings &s) {
    return s.depth_placement == int(DepthPlacement::AtSubjectPlane);
}
inline bool follows_subject(int placement) {
    return placement >= int(DepthPlacement::AtSubjectPlane) && placement <= int(DepthPlacement::FollowInFront);
}
inline void resolve_at_subject_plane_depth(float subject_plane, float &near_depth, float &far_depth) {
    const float near_plane = std::clamp(subject_plane - .026f, .45f, 1.f);
    const float far_plane = std::clamp(subject_plane - .014f, .45f, 1.f);
    near_depth = std::clamp((near_plane - .45f) / .55f, 0.f, 1.f);
    far_depth = std::clamp((far_plane - .45f) / .55f, 0.f, 1.f);
    if (near_depth > far_depth) std::swap(near_depth, far_depth);
}
inline void place_particle_depth(ParticleSettings &s, float plane) {
    if (!follows_subject(s.depth_placement)) return;
    s.volume = true;
    if (is_at_subject_plane(s)) {
        resolve_at_subject_plane_depth(plane, s.near_depth, s.far_depth);
        return;
    }
    // The available volume ends at the background. Preserve depth order as it narrows.
    float near_plane = plane - .12f, far_plane = plane + .12f;
    if (s.depth_placement == int(DepthPlacement::FollowBehind)) {
        near_plane = plane + .025f;
        far_plane = 1.f;
    } else if (s.depth_placement == int(DepthPlacement::FollowInFront)) {
        near_plane = .45f;
        far_plane = plane - .025f;
    }
    s.near_depth = std::clamp((near_plane - .45f) / .55f, 0.f, 1.f);
    s.far_depth = std::clamp((far_plane - .45f) / .55f, 0.f, 1.f);
}
inline float bounce_contact_depth(float plane, float subject_plane) {
    const auto smoothstep_f = [](float edge0, float edge1, float value) {
        const float t = std::clamp((value - edge0) / std::max(edge1 - edge0, .00001f), 0.f, 1.f);
        return t * t * (3.f - 2.f * t);
    };
    const float diff = plane - subject_plane;
    const float near_in = smoothstep_f(-.038f, -.030f, diff);
    const float far_out = 1.f - smoothstep_f(.004f, .012f, diff);
    return near_in * far_out;
}
ParticleSettings lerp_particle_settings(const ParticleSettings &a, const ParticleSettings &b, float t);
void build_morph_appearances(const ParticleSettings &start, const ParticleSettings &end, float progress,
                             ParticleSettings out[2]);
bool equal_particle_settings(const ParticleSettings &a, const ParticleSettings &b);
void particle_defaults(obs_data_t *);
obs_properties_t *particle_properties(obs_source_t *);
}
