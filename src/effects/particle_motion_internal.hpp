#pragma once

#include "effects/particle_motion.hpp"

#include <algorithm>
#include <cmath>

namespace glowbox {

struct FrameMotionContext {
    float near_plane = .45f;
    float far_plane = 1.f;
    float plane_span = .55f;
    float swirl = 1.f;
    float freq_base = 1.f;
    float scale_xy = 240.f;
    float radians = 0.f;
    float wind_x = 1.f;
    float wind_y = 0.f;
    float across_x = 0.f;
    float across_y = 1.f;
    float abs_drift = 0.f;
    float t = 0.f;
    double gust_phase = 0.0;
    double flutter_phase = 0.0;
    vec2 entry_flow{};
    bool has_directional_flow = false;
    bool zero_dust_drift = false;
    bool wander_motion = false;
    bool blink = false;
    bool custom_float = false;
    float lift_end_age = .62f;
};

namespace motion_detail {

constexpr float canvas_width = 1920.f;
constexpr float canvas_height = 1080.f;
constexpr double tau = 6.2831853071795864769;
// Material tumble rates use hundredths of the spin phase, wrap only when every harmonic repeats.
constexpr double material_spin_period = 100.0 * tau;
constexpr double petal_clock_period = 256.0;
constexpr float blink_visible_end = .72f;
constexpr float float_visible_end = .88f;

inline bool is_custom_image_active(const ParticleSettings &settings) {
    return is_custom_image_shape(settings.shape) && !settings.fleck;
}

inline bool uses_custom_motion_style(const ParticleSettings &settings) {
    return settings.motion_style_override || is_custom_image_shape(settings.motion_artwork());
}

inline bool uses_wander_motion(const ParticleSettings &settings) {
    return !uses_custom_motion_style(settings) && uses_firefly_motion(settings.motion_artwork());
}

inline bool uses_heat_updraft_motion(const ParticleSettings &settings) {
    // Keep the burn lifetime when the user chooses a different flight path.
    const bool explicit_wander = settings.motion_shape == int(ParticleShape::Firefly);
    return settings.heat_updraft && !settings.motion_style_override && !explicit_wander;
}

inline bool uses_weather_motion(const ParticleSettings &settings, ParticleShape shape) {
    return !uses_custom_motion_style(settings) && settings.motion_artwork() == int(shape) &&
           (!uses_heat_updraft_motion(settings) || settings.fleck);
}

inline bool uses_petal_motion(const ParticleSettings &settings) {
    return !uses_custom_motion_style(settings) && settings.motion_artwork() == int(ParticleShape::Flake) &&
           !uses_heat_updraft_motion(settings);
}

inline bool uses_symbol_bounds(const ParticleSettings &settings) {
    return !settings.fleck && (is_symbol_shape(settings.shape) ||
        (is_custom_image_active(settings) && settings.symbol_style &&
         is_symbol_shape(settings.motion_artwork())));
}

inline bool uses_blink_lifecycle(const ParticleSettings &settings) {
    const bool inherits_blink = uses_firefly_motion(settings.shape) ||
                                (uses_symbol_bounds(settings) && uses_firefly_motion(settings.motion_artwork()));
    const bool blink = settings.blink_override < 0 ? inherits_blink
                                                   : settings.blink_override != 0;
    return blink && settings.blink_rhythm > 0.f;
}

inline bool is_custom_float_lifecycle(const ParticleSettings &settings) {
    return !uses_heat_updraft_motion(settings) && uses_custom_motion_style(settings) &&
           settings.custom_motion_style == int(CustomMotionStyle::FloatSpawn);
}

inline void reset_particle_knock(ParticleState &particle) {
    particle.knock_velocity = {};
    particle.knock_spin = 0.f;
    particle.knock_spin_angle = 0.f;
    particle.knocked = false;
}

inline void reset_particle_contact(ParticleState &particle) {
    particle.bounced = false;
    particle.contact_initialized = false;
    particle.contact_suppressed = false;
    particle.rain_suppressed = 0.f;
    particle.bounce_age = 0.f;
    particle.bounce_spin_speed = 0.f;
    particle.bounce_spin_angle = 0.f;
    particle.bounce_base_opacity = 1.f;
}

inline float hash(float value, unsigned seed) {
    // CPU/GPU rounding can change the random layout even with the same hash formula.
    const float phase = value * 12.9898f + float(seed) * .137f;
    const float scaled = std::sin(phase) * 43758.5453f;
    return scaled - std::floor(scaled);
}

inline float lerp(float a, float b, float amount) {
    return a + (b - a) * amount;
}

inline float smoothstep(float edge0, float edge1, float value) {
    const float t = std::clamp((value - edge0) / std::max(edge1 - edge0, .00001f), 0.f, 1.f);
    return t * t * (3.f - 2.f * t);
}

inline float age_envelope(float age, float strength, float end_age) {
    return std::max(.75f, strength) * (1.f - smoothstep(.05f, end_age, age));
}

inline float glow_pulse(float phase, float amount) {
    const float wave = .5f + .5f * std::sin(phase);
    return lerp(1.f, .25f + .75f * wave * wave, amount);
}

inline uint32_t mix_petal_seed(uint32_t value) {
    value = (value ^ (value >> 16)) * 0x7feb352dU;
    value = (value ^ (value >> 15)) * 0x846ca68bU;
    return value ^ (value >> 16);
}

inline uint32_t petal_seed(const ParticleState &particle) {
    return mix_petal_seed(uint32_t(particle.start.x * 16777216.f) ^
                         (uint32_t(particle.start.y * 16777216.f) << 7) ^
                          uint32_t(particle.grain * 65536.f));
}

inline float petal_random(uint32_t seed) {
    return float(mix_petal_seed(seed) >> 8) / 16777216.f;
}

inline float petal_noise(float phase, uint32_t seed, unsigned period) {
    const float cell = std::floor(phase);
    const auto index = uint32_t(int(cell));
    const float a = petal_random(seed ^ (index & (period - 1)));
    const float b = petal_random(seed ^ ((index + 1) & (period - 1)));
    const float t = phase - cell;
    // Zero velocity and acceleration at each knot keep changes of direction gentle.
    const float blend = t * t * t * (t * (t * 6.f - 15.f) + 10.f);
    return lerp(a, b, blend) * 2.f - 1.f;
}

inline float petal_bank(const ParticleState &particle, uint32_t seed) {
    return petal_noise(particle.spin_angle + particle.start.y * 256.f, seed ^ 0xa3c59ac3U, 256);
}

inline void plane_bounds(const ParticleSettings &settings, float &near_plane, float &far_plane) {
    if (settings.volume) {
        near_plane = std::clamp(.45f + .55f * settings.near_depth, .45f, 1.f);
        far_plane = std::clamp(.45f + .55f * settings.far_depth, .45f, 1.f);
        if (near_plane > far_plane) std::swap(near_plane, far_plane);
        return;
    }

    const float center = .45f + .55f * settings.depth;
    near_plane = std::clamp(center - .03f, .45f, 1.f);
    far_plane = std::clamp(center + .03f, .45f, 1.f);
}

inline float base_particle_plane(const ParticleSettings &settings, float depth_sample) {
    float near_plane = .45f;
    float far_plane = 1.f;
    plane_bounds(settings, near_plane, far_plane);
    const float curve = settings.volume ? std::pow(depth_sample, .55f) : depth_sample;
    return lerp(near_plane, far_plane, curve);
}

inline float near_camera_curve(float plane) {
    const float near_cam = std::clamp((.88f - plane) / .43f, 0.f, 1.f);
    return near_cam * near_cam * near_cam;
}

inline float base_projection_for(const ParticleSettings &settings, float plane) {
    return settings.volume ? .75f / std::max(plane, .45f) : 1.f;
}

inline float projection_for(const ParticleSettings &settings, float plane) {
    const float base = base_projection_for(settings, plane);
    if (settings.depth_scale == 1.f) return base;
    if (settings.depth_scale < 1.f)
        return lerp(1.f, base, std::clamp(settings.depth_scale, 0.f, 1.f));
    return base * (1.f + (settings.depth_scale - 1.f) * .4f * near_camera_curve(plane));
}

inline float size_projection_for(const ParticleSettings &settings, float plane) {
    const float base = base_projection_for(settings, plane);
    if (settings.depth_scale == 1.f) return base;
    if (settings.depth_scale < 1.f)
        return lerp(1.f, base, std::clamp(settings.depth_scale, 0.f, 1.f));
    return base * (1.f + (settings.depth_scale - 1.f) * 3.8f * near_camera_curve(plane));
}

inline bool plane_mapping_changed(const ParticleSettings &previous, const ParticleSettings &current) {
    if (previous.volume != current.volume) return true;
    if (current.volume) {
        return previous.near_depth != current.near_depth ||
               previous.far_depth != current.far_depth;
    }
    return previous.depth != current.depth;
}

inline bool particle_uses_area(const ParticleState &particle, const ParticleSettings &settings) {
    if (settings.area_mode != int(ParticleAreaMode::SpawnArea) || !settings.area.active ||
        settings.area_concentration <= 0.f)
        return false;
    return particle.area_sample < settings.area_concentration;
}

inline vec2 area_point(const ParticleAreaRegion &area, float u, float v) {
    return {
        area.origin.x + u * area.axis_u.x + v * area.axis_v.x,
        area.origin.y + u * area.axis_u.y + v * area.axis_v.y,
    };
}

inline void area_corners(const ParticleAreaRegion &area, vec2 out[4]) {
    out[0] = area.origin;
    out[1] = {area.origin.x + area.axis_u.x, area.origin.y + area.axis_u.y};
    out[2] = {area.origin.x + area.axis_u.x + area.axis_v.x, area.origin.y + area.axis_u.y + area.axis_v.y};
    out[3] = {area.origin.x + area.axis_v.x, area.origin.y + area.axis_v.y};
}

inline vec2 area_spawn_coordinates(unsigned id, uint64_t cycle, unsigned seed) {
    return {hash(float(id + 13) + float(cycle) * 19.31f, seed),
            hash(float(id + 547) + float(cycle) * 37.17f, seed)};
}

inline vec2 area_spawn_point(unsigned id, uint64_t cycle, const ParticleSettings &settings) {
    const auto uv = area_spawn_coordinates(id, cycle, settings.seed);
    return area_point(settings.area, uv.x, uv.y);
}

inline float area_fade_range(const ParticleSettings &settings) {
    return lerp(90.f, 760.f, settings.area_feather);
}

inline bool is_directional_mode(const ParticleSettings &settings) {
    if (!uses_heat_updraft_motion(settings) && uses_custom_motion_style(settings))
        return settings.custom_motion_style != int(CustomMotionStyle::FloatSpawn);
    return uses_heat_updraft_motion(settings) || uses_petal_motion(settings) ||
           uses_weather_motion(settings, ParticleShape::Rain) || uses_weather_motion(settings, ParticleShape::Snow);
}

inline bool uses_updraft_origin(const ParticleSettings &settings) {
    // Legacy rain and snow flecks keep the weather motion saved with their material.
    return uses_heat_updraft_motion(settings) && !uses_weather_motion(settings, ParticleShape::Rain) &&
           !uses_weather_motion(settings, ParticleShape::Snow);
}

inline bool point_in_subject_boxes(vec2 p, const SubjectAvoidBoxes &boxes) {
    const unsigned count = std::min(boxes.count, max_subject_boxes);
    for (unsigned i = 0; i < count; ++i) {
        const auto &b = boxes.boxes[i];
        if (p.x >= b.x && p.x <= b.z && p.y >= b.y && p.y <= b.w) return true;
    }
    return false;
}

inline float point_subject_clearance(vec2 p, const SubjectAvoidBoxes &boxes) {
    const unsigned count = std::min(boxes.count, max_subject_boxes);
    float best = 1e9f;
    for (unsigned i = 0; i < count; ++i) {
        const auto &b = boxes.boxes[i];
        const float dx_out = p.x < b.x ? b.x - p.x : (p.x > b.z ? p.x - b.z : 0.f);
        const float dy_out = p.y < b.y ? b.y - p.y : (p.y > b.w ? p.y - b.w : 0.f);
        float d = 0.f;
        if (dx_out > 0.f || dy_out > 0.f) {
            d = std::hypot(dx_out, dy_out);
        } else {
            d = -std::min({p.x - b.x, b.z - p.x, p.y - b.y, b.w - p.y});
        }
        best = std::min(best, d);
    }
    return best;
}

inline bool should_avoid_subject_spawn(float plane, const ParticleSettings &settings) {
    return settings.avoid_subject > 0.f && !settings.uses_subject_bounce() &&
           settings.subject_boxes.count > 0 && plane < settings.subject_boxes.subject_plane;
}

template <typename SampleFn>
inline vec2 respect_personal_space(unsigned id, uint64_t cycle, float plane,
                                   const ParticleSettings &settings, vec2 first,
                                   SampleFn sample_attempt) {
    if (!should_avoid_subject_spawn(plane, settings))
        return first;
    const float gate = hash(float(id + 1487) + float(cycle) * 31.7f, settings.seed);
    if (gate >= settings.avoid_subject || !point_in_subject_boxes(first, settings.subject_boxes))
        return first;

    vec2 best = first;
    float best_clearance = point_subject_clearance(first, settings.subject_boxes);
    for (unsigned attempt = 1; attempt <= 8; ++attempt) {
        const vec2 candidate = sample_attempt(attempt);
        if (!point_in_subject_boxes(candidate, settings.subject_boxes)) return candidate;
        const float clearance = point_subject_clearance(candidate, settings.subject_boxes);
        if (clearance > best_clearance) {
            best_clearance = clearance;
            best = candidate;
        }
    }
    return best;
}

vec2 directional_flow(const ParticleSettings &settings);
vec2 particle_entry_flow(const ParticleSettings &settings);
float area_outside_distance(vec2 position, const ParticleSettings &settings);
void include_area_bounds(const ParticleAreaRegion &area, float &min_x, float &min_y, float &max_x, float &max_y);
void area_bounds_enclosing_canvas(const ParticleAreaRegion &area, float margin,
                                  float &min_x, float &min_y, float &max_x, float &max_y);
vec2 bias_ambient_spawn(unsigned id, uint64_t cycle, float plane, const ParticleSettings &settings,
                          bool use_area, bool initial_start);
void place_directional_birth(unsigned id, ParticleState &particle, const ParticleSettings &settings,
                             vec2 flow, float required_margin, float fade_seconds);
vec2 directional_initial_area_spawn(unsigned id, float plane, const ParticleSettings &settings);
float safe_margin(const ParticleSettings &settings, const ParticleState &particle,
                  float motion_speed, float pixel_radius);
FrameMotionContext make_motion_context(const ParticleSettings &settings, double elapsed_time,
                                       double gust_phase, double flutter_phase,
                                       float near_plane, float far_plane);
void compute_target_velocity(const ParticleSettings &settings, const ParticleState &particle,
                             const FrameMotionContext &ctx, vec2 &target_xy, float &relax_rate);
void apply_subject_motion_knock(ParticleState &particle, const ParticleSettings &settings,
                                const SubjectMotionField *subject_motion, float dt);
float rain_contact_depth(float plane, float subject_plane);
float sample_subject_alpha(const SubjectContactSpace &space, vec2 local_pos);
vec2 sample_subject_normal(const SubjectContactSpace &space, vec2 local_pos);

} // namespace motion_detail
} // namespace glowbox
