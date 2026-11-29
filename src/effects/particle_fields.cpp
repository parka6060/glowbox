#include "effects/particle_motion_internal.hpp"

namespace glowbox {
namespace motion_detail {
namespace {

vec2 canvas_waypoint(unsigned id, uint64_t cycle, const ParticleSettings &settings) {
    const float rx = hash(float(id + 29) + float(cycle) * 23.41f, settings.seed);
    const float ry = hash(float(id + 719) + float(cycle) * 41.73f, settings.seed);
    return {rx * canvas_width, ry * canvas_height};
}

float point_segment_distance_sq(vec2 p, vec2 a, vec2 b) {
    const float abx = b.x - a.x;
    const float aby = b.y - a.y;
    const float len_sq = abx * abx + aby * aby;
    if (len_sq <= 1e-6f) {
        const float dx = p.x - a.x;
        const float dy = p.y - a.y;
        return dx * dx + dy * dy;
    }
    const float proj = std::clamp(((p.x - a.x) * abx + (p.y - a.y) * aby) / len_sq, 0.f, 1.f);
    const float cx = a.x + abx * proj - p.x;
    const float cy = a.y + aby * proj - p.y;
    return cx * cx + cy * cy;
}

float entry_padding(const ParticleSettings &settings, float pad) {
    // A short-lived cinder must reach the picture while it still glows.
    if (uses_updraft_origin(settings))
        return std::min(pad, settings.updraft_speed * .10f - .5f);
    return pad;
}

vec2 offscreen_canvas_entry(unsigned id, uint64_t cycle, const ParticleSettings &settings, vec2 flow,
                            float required_margin, float &out_margin) {
    const float wx = std::abs(flow.x) * canvas_height;
    const float wy = std::abs(flow.y) * canvas_width;
    const float total = wx + wy;
    const float r_side = hash(float(id + 1319) + float(cycle) * 17.7f, settings.seed);
    const float r_span = hash(float(id + 1601) + float(cycle) * 29.3f, settings.seed);
    const float r_pad = hash(float(id + 1847) + float(cycle) * 43.1f, settings.seed);
    const float max_pad = std::clamp(required_margin * .55f, 16.f, 44.f);
    const float pad = entry_padding(settings, lerp(12.f, max_pad, r_pad));
    out_margin = std::max(required_margin, pad + 20.f);
    if (total <= 1e-3f) return canvas_waypoint(id, cycle, settings);
    if (r_side < wy / total)
        return {r_span * canvas_width, flow.y < 0.f ? canvas_height + pad : -pad};
    return {flow.x > 0.f ? -pad : canvas_width + pad, r_span * canvas_height};
}

vec2 directional_area_spawn(unsigned id, uint64_t cycle, float plane, const ParticleSettings &settings, vec2 flow,
                            float required_margin, bool &out_offscreen, float &out_margin) {
    out_offscreen = false;
    out_margin = required_margin;
    const auto &area = settings.area;
    const float det = area.axis_u.x * area.axis_v.y - area.axis_u.y * area.axis_v.x;
    const float flow_len = std::hypot(flow.x, flow.y);
    if (std::abs(det) <= 1e-3f || flow_len <= 1e-3f) {
        return respect_personal_space(id, cycle, plane, settings, area_spawn_point(id, cycle, settings),
            [&](unsigned attempt) {
                const float rx = hash(float(id + 1400 + attempt * 71) + float(cycle) * 29.1f, settings.seed);
                const float ry = hash(float(id + 2900 + attempt * 97) + float(cycle) * 53.3f, settings.seed);
                return area_point(area, rx, ry);
            });
    }

    const float winding = det >= 0.f ? 1.f : -1.f;
    vec2 corners[4];
    area_corners(area, corners);
    float flux[4] = {};
    vec2 outward[4] = {};
    float total_flux = 0.f;
    for (int i = 0; i < 4; ++i) {
        const vec2 a = corners[i];
        const vec2 b = corners[(i + 1) % 4];
        const float ex = b.x - a.x;
        const float ey = b.y - a.y;
        const float len = std::hypot(ex, ey);
        if (len <= 1e-3f) continue;
        const vec2 n = {winding * ey / len, -winding * ex / len};
        outward[i] = n;
        const float inflow = std::max(0.f, -(flow.x * n.x + flow.y * n.y)) * len;
        flux[i] = inflow;
        total_flux += inflow;
    }
    if (total_flux <= 1e-3f) return area_spawn_point(id, cycle, settings);

    const float r_edge = hash(float(id + 1117) + float(cycle) * 21.13f, settings.seed) * total_flux;
    const float r_span = hash(float(id + 1277) + float(cycle) * 33.47f, settings.seed);
    const float r_pad = hash(float(id + 1429) + float(cycle) * 47.89f, settings.seed);
    int edge = 0;
    int last_active = -1;
    float accum = 0.f;
    for (int i = 0; i < 4; ++i) {
        if (flux[i] <= 0.f) continue;
        last_active = i;
        accum += flux[i];
        if (r_edge < accum) {
            edge = i;
            last_active = -1;
            break;
        }
    }
    if (last_active >= 0) edge = last_active;
    const vec2 a = corners[edge];
    const vec2 b = corners[(edge + 1) % 4];
    vec2 p = {lerp(a.x, b.x, r_span), lerp(a.y, b.y, r_span)};
    const vec2 n = outward[edge];
    constexpr float border_tol = .01f;
    const float fade_range = area_fade_range(settings);
    const auto compute_pad = [&](float inside_offset) {
        const float cap = std::max(12.f, std::min(68.f, fade_range * .75f - std::max(0.f, inside_offset)));
        const float target = std::clamp(required_margin * .55f, 12.f, cap);
        return entry_padding(settings, lerp(12.f, target, r_pad));
    };

    if (p.y <= border_tol && flow.y > 0.f && -n.y > .25f) {
        const float pad = compute_pad(p.y);
        p.y = std::min(p.y, -pad);
        out_offscreen = true;
        out_margin = std::max(required_margin, pad + 20.f);
    } else if (p.y >= canvas_height - border_tol && flow.y < 0.f && n.y > .25f) {
        const float pad = compute_pad(canvas_height - p.y);
        if (std::abs(p.y - canvas_height) <= border_tol)
            p.y = canvas_height + pad;
        else
            p.y = std::max(p.y, canvas_height + pad);
        out_offscreen = true;
        out_margin = std::max(required_margin, pad + 20.f);
    } else if (p.x <= border_tol && flow.x > 0.f && -n.x > .25f) {
        const float pad = compute_pad(p.x);
        p.x = std::min(p.x, -pad);
        out_offscreen = true;
        out_margin = std::max(required_margin, pad + 20.f);
    } else if (p.x >= canvas_width - border_tol && flow.x < 0.f && n.x > .25f) {
        const float pad = compute_pad(canvas_width - p.x);
        p.x = std::max(p.x, canvas_width + pad);
        out_offscreen = true;
        out_margin = std::max(required_margin, pad + 20.f);
    }
    if (!out_offscreen) {
        p = respect_personal_space(id, cycle, plane, settings, p, [&](unsigned attempt) {
            const float alt_span = hash(float(id + 1650 + attempt * 71) + float(cycle) * 29.1f, settings.seed);
            return vec2{lerp(a.x, b.x, alt_span), lerp(a.y, b.y, alt_span)};
        });
    }
    return p;
}

float rain_exposure(const ParticleSettings &settings, const ParticleState &particle) {
    const float variation = lerp(1.f, .4f + 1.2f * particle.start.y,
                                 settings.rain_shape_variation);
    return settings.rain_length * variation / 1200.f;
}

float max_motion_speed(const ParticleSettings &settings, const ParticleState &particle) {
    const float projection = projection_for(settings, particle.plane);
    if (uses_weather_motion(settings, ParticleShape::Rain)) {
        const float wind = settings.drift;
        const float fall = settings.rain_speed;
        const float turbulence = settings.turbulence;
        const float base_wind = wind * (1.1f - .35f * particle.grain);
        const float gust_wind = base_wind * .16f * turbulence;
        const float flutter = 12.f * turbulence * (.5f + .5f * particle.grain) * .8f;
        const float fall_speed = fall * lerp(1.f, .65f + .7f * std::sqrt(particle.grain),
                                             settings.size_variation);
        return (std::abs(base_wind) + std::abs(gust_wind) + flutter + fall_speed) * projection;
    }

    if (uses_petal_motion(settings)) {
        return (std::abs(settings.drift) * 1.55f + settings.snow_speed * 1.6f +
                settings.turbulence * 72.f) * projection;
    }

    if (!uses_heat_updraft_motion(settings) && uses_custom_motion_style(settings)) {
        const float style_speed = settings.custom_motion_style == int(CustomMotionStyle::Rise)
            ? settings.updraft_speed * 1.4f
            : (settings.custom_motion_style == int(CustomMotionStyle::FloatSpawn)
                ? 0.f
                : settings.snow_speed * 1.4f);
        return (std::abs(settings.drift) * 1.4f + style_speed +
                48.f * settings.turbulence) * projection;
    }

    const float vertical = uses_weather_motion(settings, ParticleShape::Snow)
        ? settings.snow_speed * 1.4f
        : (uses_heat_updraft_motion(settings) ? settings.updraft_speed * 1.4f : 0.f);
    const float wind = settings.drift * 1.5f;
    const float swirl_speed = 60.f * settings.turbulence *
                              (uses_wander_motion(settings) ? std::max(.3f, settings.wander) : 1.f);
    return (wind + vertical + swirl_speed) * projection;
}

struct KnockProfile {
    float impulse_gain = 1.45f;
    float scatter_mix = .05f;
    float spin_gain = .006f;
    float drag_rate = .75f;
};

KnockProfile knock_profile_for(const ParticleSettings &settings) {
    if (uses_custom_motion_style(settings) && !settings.fleck)
        return {1.35f, .04f, .012f, .80f};
    if (uses_heat_updraft_motion(settings))
        return {1.50f, .06f, .011f, .85f};
    if (uses_weather_motion(settings, ParticleShape::Rain))
        return {.45f, .02f, 0.f, 1.35f};
    if (uses_weather_motion(settings, ParticleShape::Snow))
        return {1.40f, .05f, .008f, .75f};
    if (uses_petal_motion(settings))
        return {1.35f, .06f, .009f, .80f};
    if (uses_blink_lifecycle(settings))
        return {1.25f, .04f, uses_symbol_bounds(settings) ? .010f : 0.f, .90f};
    return {};
}
} // namespace

vec2 directional_flow(const ParticleSettings &settings) {
    const float radians = settings.direction * .01745329252f;
    const float vx = std::cos(radians) * settings.drift;
    float vy = std::sin(radians) * settings.drift;
    if (uses_weather_motion(settings, ParticleShape::Rain)) vy += settings.rain_speed;
    else if (uses_weather_motion(settings, ParticleShape::Snow) || uses_petal_motion(settings)) vy += settings.snow_speed;
    else if (uses_heat_updraft_motion(settings)) vy -= settings.updraft_speed;
    else if (uses_custom_motion_style(settings)) {
        if (settings.custom_motion_style == int(CustomMotionStyle::RainDown) ||
            settings.custom_motion_style == int(CustomMotionStyle::FallDrift))
            vy += settings.snow_speed;
        else if (settings.custom_motion_style == int(CustomMotionStyle::Rise))
            vy -= settings.updraft_speed;
    }
    return {vx, vy};
}

vec2 particle_entry_flow(const ParticleSettings &settings) {
    // Heat rises from the emitter's lower edge. Wind steers the flight after birth.
    return uses_updraft_origin(settings) ? vec2{0.f, -1.f} : directional_flow(settings);
}

float area_outside_distance(vec2 position, const ParticleSettings &settings) {
    const auto &area = settings.area;
    const float dx = position.x - area.origin.x;
    const float dy = position.y - area.origin.y;
    const float det = area.axis_u.x * area.axis_v.y - area.axis_u.y * area.axis_v.x;
    if (std::abs(det) > 1e-3f) {
        const float u = (dx * area.axis_v.y - dy * area.axis_v.x) / det;
        const float v = (area.axis_u.x * dy - area.axis_u.y * dx) / det;
        if (u >= 0.f && u <= 1.f && v >= 0.f && v <= 1.f) return 0.f;
    }
    vec2 corners[4];
    area_corners(area, corners);
    float best = point_segment_distance_sq(position, corners[0], corners[1]);
    best = std::min(best, point_segment_distance_sq(position, corners[1], corners[2]));
    best = std::min(best, point_segment_distance_sq(position, corners[2], corners[3]));
    best = std::min(best, point_segment_distance_sq(position, corners[3], corners[0]));
    return std::sqrt(best);
}

void include_area_bounds(const ParticleAreaRegion &area, float &min_x, float &min_y, float &max_x, float &max_y) {
    if (!area.active) return;
    vec2 corners[4];
    area_corners(area, corners);
    for (const vec2 c : corners) {
        min_x = std::min(min_x, c.x);
        min_y = std::min(min_y, c.y);
        max_x = std::max(max_x, c.x);
        max_y = std::max(max_y, c.y);
    }
}

void area_bounds_enclosing_canvas(const ParticleAreaRegion &area, float margin,
                                  float &min_x, float &min_y, float &max_x, float &max_y) {
    min_x = 0.f;
    min_y = 0.f;
    max_x = canvas_width;
    max_y = canvas_height;
    include_area_bounds(area, min_x, min_y, max_x, max_y);
    min_x -= margin;
    min_y -= margin;
    max_x += margin;
    max_y += margin;
}

vec2 bias_ambient_spawn(unsigned id, uint64_t cycle, float plane, const ParticleSettings &settings,
                          bool use_area, bool initial_start) {
    const auto sample_point = [&](unsigned attempt) -> vec2 {
        if (attempt == 0) {
            if (use_area) return area_spawn_point(id, cycle, settings);
            if (initial_start)
                return {hash(float(id + 1), settings.seed) * canvas_width,
                        hash(float(id + 832), settings.seed) * canvas_height};
            return canvas_waypoint(id, cycle, settings);
        }
        const float rx = hash(float(id + 1400 + attempt * 71) + float(cycle) * 29.1f, settings.seed);
        const float ry = hash(float(id + 2900 + attempt * 97) + float(cycle) * 53.3f, settings.seed);
        return use_area ? area_point(settings.area, rx, ry) : vec2{rx * canvas_width, ry * canvas_height};
    };

    const vec2 first = sample_point(0);
    if (is_directional_mode(settings)) {
        const vec2 flow = directional_flow(settings);
        if (std::hypot(flow.x, flow.y) > 1e-3f) return first;
    }
    return respect_personal_space(id, cycle, plane, settings, first, sample_point);
}

void place_directional_birth(unsigned id, ParticleState &particle, const ParticleSettings &settings,
                             vec2 flow, float required_margin, float fade_seconds) {
    bool offscreen = true;
    if (particle_uses_area(particle, settings)) {
        particle.position = directional_area_spawn(id, particle.cycle, particle.plane, settings, flow,
                                                   required_margin, offscreen, particle.margin);
    } else {
        particle.position = offscreen_canvas_entry(id, particle.cycle, settings, flow,
                                                  required_margin, particle.margin);
    }
    particle.birth_progress = offscreen ? 1.f : 0.f;
    particle.birth_duration = offscreen ? .15f : fade_seconds;
}

vec2 directional_initial_area_spawn(unsigned id, float plane, const ParticleSettings &settings) {
    const vec2 flow = directional_flow(settings);
    const float flow_len = std::hypot(flow.x, flow.y);
    const auto project_point = [&](vec2 base, float seed_offset) {
        if (!is_directional_mode(settings) || flow_len <= 1e-3f) return base;
        const vec2 dir = {flow.x / flow_len, flow.y / flow_len};
        float travel = area_fade_range(settings) * .7f;
        // Sample the visible downstream distance, so cropped weather doesn't pile up on a border.
        const auto limit_travel = [&](float pos, float direction, float extent) {
            if (pos < 0.f || pos > extent) return;
            if (direction > 0.f) travel = std::min(travel, (extent - pos) / direction);
            if (direction < 0.f) travel = std::min(travel, -pos / direction);
        };
        limit_travel(base.x, dir.x, canvas_width);
        limit_travel(base.y, dir.y, canvas_height);
        const float spread = travel * hash(float(id) + seed_offset, settings.seed);
        return vec2{base.x + dir.x * spread, base.y + dir.y * spread};
    };
    const vec2 first = project_point(area_spawn_point(id, 0, settings), 1237.f);
    return respect_personal_space(id, 0, plane, settings, first, [&](unsigned attempt) {
        const float rx = hash(float(id + 1400 + attempt * 71), settings.seed);
        const float ry = hash(float(id + 2900 + attempt * 97), settings.seed);
        return project_point(area_point(settings.area, rx, ry), float(1237 + attempt * 43));
    });
}

float safe_margin(const ParticleSettings &settings, const ParticleState &particle,
                  float motion_speed, float pixel_radius) {
    const float base_projection = base_projection_for(settings, particle.plane);
    const float size_projection = size_projection_for(settings, particle.plane);
    const float size_variation = settings.size_variation;
    if (uses_symbol_bounds(settings)) {
        // Cover ParticleAt's largest foreground size at any subject depth, including the rotated quad.
        const float grain_scale = lerp(1.f, .24f + 1.65f * std::pow(particle.grain, 2.8f), size_variation);
        const float scale_down = std::clamp(settings.depth_scale, 0.f, 1.f);
        const float symbol_projection = settings.depth_scale < 1.f
            ? lerp(1.f, base_projection, scale_down)
            : base_projection;
        const float base_max = std::max(
            settings.size * grain_scale * symbol_projection * lerp(1.f, 5.5f * 1.65f, scale_down),
            145.f * (settings.size / 12.f) * scale_down);
        float maximum_radius = base_max;
        if (settings.depth_scale > 1.f) {
            maximum_radius = std::min(
                base_max * (1.f + (settings.depth_scale - 1.f) * .45f * near_camera_curve(particle.plane)),
                std::max(base_max, 165.f));
        }
        const float blur = maximum_radius * .85f + pixel_radius;
        return std::sqrt(maximum_radius * maximum_radius + blur * blur + pixel_radius * pixel_radius) * 3.6f;
    }
    if (is_custom_image_active(settings)) {
        const float grain_scale = lerp(1.f, .55f + .90f * particle.grain, size_variation);
        float grain_radius = settings.size * grain_scale * size_projection;
        if (settings.depth_scale > 1.f) {
            const float base_grain = settings.size * grain_scale * base_projection;
            grain_radius = std::min(grain_radius, std::max(base_grain, 180.f));
        }
        const float maximum_depth_difference = 1.f / .45f - 1.f;
        const float defocus_factor = settings.volume ? 12.f : 1.f;
        const float defocus = std::min(settings.softness * 2.5f * maximum_depth_difference * defocus_factor,
                                       grain_radius * 1.4f + pixel_radius);
        const float radius = std::sqrt(grain_radius * grain_radius + defocus * defocus +
                                       pixel_radius * pixel_radius);
        return (radius * 1.15f + pixel_radius) * 1.55f;
    }
    const float g = particle.grain;
    const float grain_scale = settings.shape == 4
        ? lerp(1.f, .45f + 1.35f * g * g, size_variation)
        : lerp(1.f, .16f + 1.3f * g * g * g * std::sqrt(g), size_variation);
    float grain_radius = settings.size * grain_scale * size_projection;
    if (settings.depth_scale > 1.f) {
        const float base_grain = settings.size * grain_scale * base_projection;
        const float cap = settings.shape == 4 ? 18.f : 52.f;
        grain_radius = std::min(grain_radius, std::max(base_grain, cap));
    }

    // spotlight_plane_scale can range from .45 to 1, the full supported scene-depth range.
    const float maximum_depth_difference = 1.f / .45f - 1.f;
    const float defocus_factor = settings.volume ? 12.f : 1.f;
    const float defocus = settings.softness * 2.5f * maximum_depth_difference * defocus_factor;

    const float radius = std::sqrt(grain_radius * grain_radius + defocus * defocus +
                                   pixel_radius * pixel_radius);
    const float speed = max_motion_speed(settings, particle);
    const float exposure = settings.shape == 4 ? rain_exposure(settings, particle) : 0.f;
    const float rate = std::isfinite(motion_speed) ? std::clamp(motion_speed, 0.f, 2.f) : 1.f;
    const float pad_factor = settings.depth_scale > 1.f ? 2.5f : 1.5f;
    return radius * pad_factor + speed * exposure * rate * 1.5f;
}

FrameMotionContext make_motion_context(const ParticleSettings &settings, double elapsed_time,
                                       double gust_phase, double flutter_phase,
                                       float near_plane, float far_plane) {
    FrameMotionContext ctx;
    ctx.near_plane = near_plane;
    ctx.far_plane = far_plane;
    ctx.plane_span = std::max(far_plane - near_plane, 0.f);
    ctx.swirl = std::max(.25f, settings.swirl_size);
    ctx.freq_base = 1.f / ctx.swirl;
    ctx.scale_xy = 240.f * ctx.swirl;
    ctx.radians = settings.direction * .01745329252f;
    ctx.wind_x = std::cos(ctx.radians);
    ctx.wind_y = std::sin(ctx.radians);
    ctx.across_x = -ctx.wind_y;
    ctx.across_y = ctx.wind_x;
    ctx.abs_drift = std::abs(settings.drift);
    ctx.t = float(elapsed_time);
    ctx.gust_phase = gust_phase;
    ctx.flutter_phase = flutter_phase;
    ctx.entry_flow = particle_entry_flow(settings);
    ctx.has_directional_flow = is_directional_mode(settings) &&
        std::hypot(ctx.entry_flow.x, ctx.entry_flow.y) > 1e-3f;
    ctx.zero_dust_drift = settings.legacy_drift && settings.motion_artwork() == int(ParticleShape::SoftRound) &&
                          ctx.abs_drift <= .001f;
    ctx.wander_motion = uses_wander_motion(settings);
    ctx.blink = !settings.has_burn_lifetime() && uses_blink_lifecycle(settings);
    ctx.custom_float = is_custom_float_lifecycle(settings);
    ctx.lift_end_age = particle_cooling_end_age(settings.rise_lift());
    return ctx;
}

void compute_target_velocity(const ParticleSettings &settings, const ParticleState &particle,
                             const FrameMotionContext &ctx, vec2 &target_xy, float &relax_rate) {
    const float projection = projection_for(settings, particle.plane);
    const float swirl = ctx.swirl;
    const float turbulence = settings.turbulence;
    const float wind_x = ctx.wind_x;
    const float wind_y = ctx.wind_y;
    const float across_x = ctx.across_x;
    const float across_y = ctx.across_y;
    const float t = ctx.t;

    const float r1 = particle.grain;
    const float r2 = particle.start.x;
    const float r3 = particle.start.y;
    const float r4_raw = r2 * 13.7f + r3 * 7.1f;
    const float r4 = r4_raw - std::floor(r4_raw);

    const float span = ctx.plane_span;
    if (uses_petal_motion(settings)) {
        const uint32_t seed = petal_seed(particle);
        const float clock = particle.spin_angle;
        const float bank = petal_bank(particle, seed);
        const float drift = petal_noise(clock * .5f + r2 * 128.f, seed ^ 0x9274a38dU, 128);
        const float descent = petal_noise(clock * .5f + r3 * 128.f, seed ^ 0x6b23c1e5U, 128);
        const float wind = settings.drift * (.45f + 1.1f * petal_random(seed ^ 0x281ac463U));
        const float flutter = (bank * (18.f + 36.f * r2) + drift * 18.f) * turbulence;
        const float fall = settings.snow_speed * (.45f + 1.15f * petal_random(seed ^ 0xb1842f39U));
        const float settling = fall * (.85f + .15f * descent) * (.88f + .12f * bank * bank);
        target_xy.x = (wind_x * wind + flutter) * projection;
        target_xy.y = (wind_y * wind + settling) * projection;
        relax_rate = 4.f;
        return;
    }

    const float z_norm = span > .001f ? (particle.plane - ctx.near_plane) / span : .5f;
    const float u = particle.position.x / ctx.scale_xy;
    const float v = particle.position.y / ctx.scale_xy;

    const float freq_base = ctx.freq_base;
    const float phase1 = r2 * 47.f + r3 * 83.f;
    const float phase2 = r3 * 61.f + r4 * 97.f;

    if (uses_weather_motion(settings, ParticleShape::Rain)) {
        const float base_wind = settings.drift * (1.1f - .35f * r1);
        const float shear = (1.f - z_norm) * .18f * ctx.abs_drift;
        const float gust_factor = .16f * turbulence;
        const float phase = r2 * .6f + r3 * .3f;
        const float gust = float(std::sin(ctx.gust_phase + double(phase)));
        const float flutter = 12.f * turbulence * (.5f + .5f * r1) * .8f *
                              float(std::cos(ctx.flutter_phase + double(r1) * 6.28));
        const float fall = settings.rain_speed *
                           lerp(1.f, .68f + .64f * r1, settings.size_variation);
        target_xy.x = ((base_wind * wind_x + shear * wind_x) * (1.f + gust_factor * gust) + flutter) *
                      projection;
        target_xy.y = (base_wind * wind_y * (1.f + gust_factor * gust) + fall) * projection;
        relax_rate = 12.f;
        return;
    }

    if (uses_weather_motion(settings, ParticleShape::Snow)) {
        // Time-derivative of multi-frequency SnowMotion so flakes sway, flutter, and softly buoy.
        const float fall_speed = settings.snow_speed * (.62f + .68f * r1) *
                                 lerp(.55f, 1.28f, particle.plane);
        const float wind = settings.drift * (.65f + r1 * .6f);
        const float drift_freq = (.32f + .48f * r2) * freq_base;
        const float flutter_freq1 = (1.15f + 1.35f * r3) * freq_base;
        const float flutter_freq2 = (2.10f + 1.65f * r4) * freq_base;
        const float drift_wave = std::cos(t * drift_freq + phase1) * (18.f + 22.f * r3) *
                                 turbulence * swirl;
        const float flutter1 = std::sin(t * flutter_freq1 + phase2) * (7.5f + 9.5f * r4) *
                               turbulence;
        const float flutter2 = std::cos(t * flutter_freq2 + phase1 * 1.7f) * (2.5f + 4.5f * r1) *
                               turbulence;
        const float lift = -std::cos(t * (flutter_freq1 * .85f) + phase2) * (4.f + 6.5f * r2) *
                           turbulence;
        target_xy.x = (wind_x * wind + drift_wave + flutter1 + flutter2) * projection;
        target_xy.y = (wind_y * wind + fall_speed + lift) * projection;
        relax_rate = 10.f;
        return;
    }

    if (uses_heat_updraft_motion(settings)) {
        const float lightness = 1.f - r1;
        const float lift = settings.rise_lift();
        const float lift_left = lift <= .001f
            ? 0.f
            : lift * (1.f - smoothstep(.05f, ctx.lift_end_age, particle.life));
        const float updraft = settings.updraft_speed * (.55f + .85f * lightness) *
                              (.35f + .65f * lift_left);
        const float wind = settings.drift * (.6f + .8f * r1);
        const float hot_crackle = lift_left > .3f ? 1.8f : .75f;
        const float f_spiral = (1.45f + 1.35f * r3) * freq_base * hot_crackle;
        const float f_whip = (2.35f + 1.65f * r4) * freq_base * hot_crackle;
        const float cs = std::cos(t * f_spiral + phase1);
        const float sn = std::sin(t * f_spiral + phase1);
        const float crackle_amp = (18.f + 26.f * lightness) * turbulence * (lift_left > .3f ? 1.35f : .65f);
        const float whip_amp = (10.f + 16.f * r2) * turbulence * (lift_left > .3f ? 1.25f : .55f);
        target_xy.x = (wind_x * wind + cs * crackle_amp + std::cos(t * f_whip + phase2) * whip_amp) *
                      projection;
        target_xy.y = (-updraft + wind_y * wind + sn * crackle_amp * .75f +
                       std::sin(t * f_whip + phase1) * whip_amp * .65f) * projection;
        relax_rate = 10.f;
        return;
    }

    if (uses_custom_motion_style(settings)) {
        if (settings.custom_motion_style == int(CustomMotionStyle::RainDown)) {
            const float fall = settings.snow_speed * lerp(1.f, .72f + .56f * r1, settings.size_variation);
            const float wind = settings.drift * (.75f + .5f * r1);
            const float flutter = std::sin(t * (1.4f + 1.2f * r2) * freq_base + phase1) *
                                  (10.f + 14.f * r3) * turbulence;
            target_xy.x = (wind_x * wind + flutter) * projection;
            target_xy.y = (wind_y * wind + fall) * projection;
            relax_rate = 10.f;
            return;
        }
        if (settings.custom_motion_style == int(CustomMotionStyle::FallDrift)) {
            const float fall = settings.snow_speed * (.55f + .85f * r1) * lerp(.6f, 1.22f, particle.plane);
            const float wind = settings.drift * (.65f + .6f * r1);
            const float drift_freq = (.40f + .50f * r2) * freq_base;
            const float flutter_freq = (1.20f + 1.30f * r3) * freq_base;
            const float sway = std::cos(t * drift_freq + phase1) * (20.f + 24.f * r3) * turbulence * swirl +
                               std::sin(t * flutter_freq + phase2) * (9.f + 10.f * r4) * turbulence;
            const float lift = -std::cos(t * flutter_freq * .8f + phase2) * (4.f + 6.f * r2) * turbulence;
            target_xy.x = (wind_x * wind + sway) * projection;
            target_xy.y = (wind_y * wind + fall + lift) * projection;
            relax_rate = 6.f;
            return;
        }
    }

    // Dual-frequency rotating 2D curl for organic swirling trajectories across Dust, Fireflies, and custom float.
    const float curl_f1 = (.45f + .55f * r2) * freq_base;
    const float curl_f2 = (.75f + .45f * r4) * freq_base;
    const float cs1 = std::cos(t * curl_f1 + phase1);
    const float sn1 = std::sin(t * curl_f1 + phase1);
    const float cs2 = std::cos(t * curl_f2 + phase2);
    const float sn2 = std::sin(t * curl_f2 + phase2);
    const float turn_mag = 28.f * (0.65f + 0.7f * r3);
    const float wander_mag = 16.f * (0.6f + 0.8f * r1);
    const float curl_x = cs1 * turn_mag - sn2 * wander_mag;
    const float curl_y = sn1 * turn_mag + cs2 * wander_mag;

    if (uses_custom_motion_style(settings)) {
        if (settings.custom_motion_style == int(CustomMotionStyle::Rise)) {
            const float updraft = settings.updraft_speed * (.62f + .76f * (1.f - r1));
            const float wind = settings.drift * (.6f + .7f * r1);
            const float float_scale = lerp(1.1f, .65f, r1);
            target_xy.x = (wind_x * wind + curl_x * turbulence * float_scale) * projection;
            target_xy.y = (-updraft + wind_y * wind + curl_y * turbulence * float_scale * .7f) * projection;
            relax_rate = 8.f;
            return;
        }
        const float wind = settings.drift * (.55f + .7f * r1);
        const float float_scale = lerp(1.1f, .65f, r1);
        target_xy.x = (wind_x * wind + curl_x * turbulence * float_scale) * projection;
        target_xy.y = (wind_y * wind + curl_y * turbulence * float_scale) * projection;
        relax_rate = 6.f;
        return;
    }

    if (ctx.wander_motion) {
        const float hover = ctx.blink ? smoothstep(.10f, .18f, particle.phase) *
                                       (1.f - smoothstep(.42f, .52f, particle.phase)) : 0.f;
        const float hover_damp = lerp(1.f, .20f, hover);
        const float dart_wave = .5f + .5f * std::sin(t * (1.1f + .9f * r1) + r3 * float(tau));
        const float dart = .2f + 1.4f * dart_wave * dart_wave;
        const float wander_scale = settings.wander;
        const float wind = settings.drift * (.55f + .9f * r1);
        target_xy.x = (wind_x * wind + curl_x * turbulence * wander_scale * dart) *
                      projection * hover_damp;
        target_xy.y = (wind_y * wind + curl_y * turbulence * wander_scale * dart) *
                      projection * hover_damp;
        relax_rate = 10.f;
        return;
    }

    if (ctx.zero_dust_drift) {
        const float settle = .15f + 1.8f * r1 * r1;
        target_xy.x = turbulence * curl_x * projection;
        target_xy.y = (settle + turbulence * curl_y) * projection;
    } else {
        const float response = lerp(1.25f, .55f, r1);
        const float wind = settings.drift * .72f * (.65f + .7f * r1);
        const float gust = (24.f * .31f * std::cos(t * .31f + v) + 10.f * .73f * std::cos(t * .73f + u * .7f)) *
                           turbulence * response;
        const float across_wave = (28.f * .23f * std::cos(t * .23f + u) + 14.f * .51f * std::cos(t * .51f - v)) *
                                  turbulence * response;
        target_xy.x = (wind_x * (wind + gust) + across_x * across_wave + curl_x * turbulence * response) *
                      projection;
        target_xy.y = (-8.f + wind_y * (wind + gust) + across_y * across_wave + curl_y * turbulence * response) *
                      projection;
    }

    relax_rate = 10.f;
}

void apply_subject_motion_knock(ParticleState &particle, const ParticleSettings &settings,
                                const SubjectMotionField *subject_motion, float dt) {
    if (settings.subject_knock <= 0.f) {
        reset_particle_knock(particle);
        return;
    }
    if (dt <= 0.f) return;

    const bool active_field = subject_motion && subject_motion->valid &&
        particle.opacity > .05f && particle.birth_progress >= .15f && !particle.relocated;
    if (!active_field && particle.knock_velocity.x == 0.f && particle.knock_velocity.y == 0.f &&
        particle.knock_spin == 0.f && particle.knock_spin_angle == 0.f) {
        return;
    }

    const KnockProfile profile = knock_profile_for(settings);

    if (active_field) {
        const float back_w = 1.f - smoothstep(subject_motion->subject_plane + .02f,
                                              subject_motion->subject_plane + .10f,
                                              particle.plane);
        const float front_w = lerp(.20f, 1.f,
                                   smoothstep(subject_motion->subject_plane - .28f,
                                              subject_motion->subject_plane - .06f,
                                              particle.plane));
        const float depth_w = back_w * front_w;
        if (depth_w > 0.f) {
            const vec2 field_v = sample_subject_motion(*subject_motion, particle.position);
            const float speed_sq = field_v.x * field_v.x + field_v.y * field_v.y;
            if (speed_sq > 1.f) {
                const float speed = std::sqrt(speed_sq);
                const float scatter_signed =
                    (particle.start.x - .5f) * 2.f * profile.scatter_mix * (.5f + .5f * particle.grain);
                const vec2 perp = {-field_v.y, field_v.x};
                const float proj = projection_for(settings, particle.plane);
                const float scale = settings.subject_knock * depth_w * profile.impulse_gain * proj;
                const vec2 drive = {
                    (field_v.x + perp.x * scatter_signed) * scale,
                    (field_v.y + perp.y * scatter_signed) * scale,
                };
                const float inject = 1.f - std::exp(-45.f * dt * depth_w);
                const float drive_speed = std::sqrt(drive.x * drive.x + drive.y * drive.y);
                if (drive_speed > 1e-4f) {
                    const vec2 dir = {drive.x / drive_speed, drive.y / drive_speed};
                    const float along = particle.knock_velocity.x * dir.x + particle.knock_velocity.y * dir.y;
                    const vec2 perp_v = {
                        particle.knock_velocity.x - dir.x * along,
                        particle.knock_velocity.y - dir.y * along,
                    };
                    const float target_along = std::max(along, drive_speed);
                    const float next_along = lerp(along, target_along, inject);
                    const float perp_damp = 1.f - inject * .35f;
                    particle.knock_velocity.x = dir.x * next_along + perp_v.x * perp_damp;
                    particle.knock_velocity.y = dir.y * next_along + perp_v.y * perp_damp;
                    const float ksq = particle.knock_velocity.x * particle.knock_velocity.x +
                                      particle.knock_velocity.y * particle.knock_velocity.y;
                    if (drive_speed > 60.f || ksq > 3600.f)
                        particle.knocked = true;
                }
                const float max_v = 1400.f * settings.subject_knock;
                const float ksq = particle.knock_velocity.x * particle.knock_velocity.x +
                                  particle.knock_velocity.y * particle.knock_velocity.y;
                if (ksq > max_v * max_v && ksq > 1e-8f) {
                    const float clamp_s = max_v / std::sqrt(ksq);
                    particle.knock_velocity.x *= clamp_s;
                    particle.knock_velocity.y *= clamp_s;
                }
                if (profile.spin_gain > 0.f) {
                    const float dir_sign = std::abs(field_v.x) >= 1.f
                        ? (field_v.x >= 0.f ? 1.f : -1.f)
                        : (field_v.y >= 0.f ? 1.f : -1.f);
                    const float target_spin = std::clamp(
                        dir_sign * speed * profile.spin_gain * settings.subject_knock * depth_w *
                            (.65f + .70f * particle.start.y),
                        -16.f, 16.f);
                    if (particle.knock_spin * target_spin <= 0.f ||
                        std::abs(target_spin) > std::abs(particle.knock_spin)) {
                        particle.knock_spin = lerp(particle.knock_spin, target_spin, inject);
                    }
                }
            }
        }
    }

    if (particle.knock_velocity.x != 0.f || particle.knock_velocity.y != 0.f) {
        const float v_decay = std::exp(-profile.drag_rate * dt);
        particle.knock_velocity.x *= v_decay;
        particle.knock_velocity.y *= v_decay;
        if (particle.knock_velocity.x * particle.knock_velocity.x +
            particle.knock_velocity.y * particle.knock_velocity.y < .01f) {
            particle.knock_velocity = {};
        } else {
            particle.position.x += particle.knock_velocity.x * dt;
            particle.position.y += particle.knock_velocity.y * dt;
        }
    }

    if (particle.knock_spin != 0.f) {
        particle.knock_spin *= std::exp(-profile.drag_rate * .85f * dt);
        if (std::abs(particle.knock_spin) < .002f)
            particle.knock_spin = 0.f;
    }

    if (is_custom_image_active(settings) || uses_symbol_bounds(settings)) {
        if (particle.knock_spin != 0.f) {
            particle.knock_spin_angle = float(std::remainder(
                double(particle.knock_spin_angle) + double(particle.knock_spin) * double(dt), tau));
        }
        if (std::abs(particle.knock_spin) < .05f && particle.knock_spin_angle != 0.f) {
            particle.knock_spin_angle *= std::exp(-1.8f * dt);
            if (std::abs(particle.knock_spin_angle) < .001f)
                particle.knock_spin_angle = 0.f;
        }
    } else if (particle.knock_spin != 0.f) {
        const bool is_petal = uses_petal_motion(settings);
        const double period = is_petal ? petal_clock_period : material_spin_period;
        const float scale = is_petal ? .35f : 1.f;
        particle.spin_angle = float(std::remainder(
            double(particle.spin_angle) + double(particle.knock_spin * scale) * double(dt), period));
    }
}
float rain_contact_depth(float plane, float subject_plane) {
    return 1.f - smoothstep(.015f, .06f, std::abs(plane - subject_plane));
}

namespace {
struct BilinearGridTap {
    size_t i00, i10, i01, i11;
    float w00, w10, w01, w11;
};

BilinearGridTap make_bilinear_tap(uint32_t width, uint32_t height, float u, float v) {
    const float gx = std::clamp(u * float(width) - .5f, 0.f, float(width - 1));
    const float gy = std::clamp(v * float(height) - .5f, 0.f, float(height - 1));
    const uint32_t x0 = uint32_t(gx);
    const uint32_t y0 = uint32_t(gy);
    const uint32_t x1 = std::min(x0 + 1, width - 1);
    const uint32_t y1 = std::min(y0 + 1, height - 1);
    const float fx = gx - float(x0);
    const float fy = gy - float(y0);
    const size_t row0 = size_t(y0) * width;
    const size_t row1 = size_t(y1) * width;
    return {row0 + x0, row0 + x1, row1 + x0, row1 + x1,
            (1.f - fx) * (1.f - fy), fx * (1.f - fy), (1.f - fx) * fy, fx * fy};
}

vec2 sample_vec2_grid(const vec2 *grid, uint32_t width, uint32_t height, float u, float v) {
    const BilinearGridTap t = make_bilinear_tap(width, height, u, v);
    return {
        grid[t.i00].x * t.w00 + grid[t.i10].x * t.w10 + grid[t.i01].x * t.w01 + grid[t.i11].x * t.w11,
        grid[t.i00].y * t.w00 + grid[t.i10].y * t.w10 + grid[t.i01].y * t.w01 + grid[t.i11].y * t.w11,
    };
}
} // namespace

float sample_subject_alpha(const SubjectContactSpace &space, vec2 local_pos) {
    if (!space.field || !space.field->valid || !space.valid) return 0.f;
    if (local_pos.x < space.crop.x || local_pos.y < space.crop.y ||
        local_pos.x > space.crop.z || local_pos.y > space.crop.w)
        return 0.f;
    vec2 scene_pos = local_pos;
    if (space.transformed) {
        vec3 pt;
        vec3_set(&pt, local_pos.x, local_pos.y, 0.f);
        vec3_transform(&pt, &pt, &space.local_to_scene);
        scene_pos = {pt.x, pt.y};
    }
    const float u = scene_pos.x / canvas_width;
    const float v = scene_pos.y / canvas_height;
    const auto *field = space.field;
    if (!field->has_opaque || u < field->min_u || u > field->max_u ||
        v < field->min_v || v > field->max_v)
        return 0.f;
    const BilinearGridTap t = make_bilinear_tap(subject_field_width, subject_field_height, u, v);
    const auto &a = field->alpha;
    const float alpha = float(a[t.i00]) * t.w00 + float(a[t.i10]) * t.w10 +
                        float(a[t.i01]) * t.w01 + float(a[t.i11]) * t.w11;
    return alpha / 255.f;
}

vec2 sample_subject_normal(const SubjectContactSpace &space, vec2 local_pos) {
    float step = 8.f;
    if (space.transformed) {
        const float sx = std::sqrt(space.local_to_scene.x.x * space.local_to_scene.x.x +
                                   space.local_to_scene.x.y * space.local_to_scene.x.y);
        const float sy = std::sqrt(space.local_to_scene.y.x * space.local_to_scene.y.x +
                                   space.local_to_scene.y.y * space.local_to_scene.y.y);
        const float scale = std::min(sx, sy);
        step = std::clamp(8.f / std::max(scale, .1f), 2.f, 32.f);
    }
    const float gx = sample_subject_alpha(space, {local_pos.x + step, local_pos.y}) -
                     sample_subject_alpha(space, {local_pos.x - step, local_pos.y});
    const float gy = sample_subject_alpha(space, {local_pos.x, local_pos.y + step}) -
                     sample_subject_alpha(space, {local_pos.x, local_pos.y - step});
    const float len_sq = gx * gx + gy * gy;
    if (len_sq <= 1e-8f) return {0.f, -1.f};
    const float inv = 1.f / std::sqrt(len_sq);
    return {-gx * inv, -gy * inv};
}
} // namespace motion_detail

void compute_subject_motion_field(
    const std::array<uint8_t, subject_field_width * subject_field_height> &prev_luma,
    const std::array<uint8_t, subject_field_width * subject_field_height> &prev_alpha,
    const std::array<uint8_t, subject_field_width * subject_field_height> &curr_luma,
    const std::array<uint8_t, subject_field_width * subject_field_height> &curr_alpha,
    float dt, float subject_plane, SubjectMotionField &out) {
    out.subject_plane = std::clamp(subject_plane, .45f, 1.f);
    out.velocity.fill({});
    out.valid = false;
    if (!std::isfinite(dt) || dt <= .0001f || dt > .25f) return;

    constexpr int flow_w = int(subject_field_width / 2);  // 80
    constexpr int flow_h = int(subject_field_height / 2); // 45
    // Pad by max search radius (3) + patch half-width (1) = 4 so inner loops never clamp.
    constexpr int pad = 4;
    constexpr int pad_w = flow_w + pad * 2;
    constexpr int pad_h = flow_h + pad * 2;
    struct Cell {
        float luma;
        float cov;
    };
    std::array<Cell, size_t(pad_w * pad_h)> prev_pad{};
    std::array<Cell, size_t(pad_w * pad_h)> curr_pad{};

    constexpr float inv_1020 = 1.f / (4.f * 255.f);
    int roi_min_x = flow_w, roi_max_x = -1;
    int roi_min_y = flow_h, roi_max_y = -1;
    for (int y = 0; y < flow_h; ++y) {
        const size_t r0 = size_t(y * 2) * subject_field_width;
        const size_t r1 = r0 + subject_field_width;
        const size_t dst_row = size_t(y + pad) * pad_w + pad;
        for (int x = 0; x < flow_w; ++x) {
            const size_t c0 = size_t(x * 2);
            const size_t c1 = c0 + 1;
            const Cell pc = {
                float(int(prev_luma[r0 + c0]) + int(prev_luma[r0 + c1]) +
                      int(prev_luma[r1 + c0]) + int(prev_luma[r1 + c1])) * inv_1020,
                float(int(prev_alpha[r0 + c0]) + int(prev_alpha[r0 + c1]) +
                      int(prev_alpha[r1 + c0]) + int(prev_alpha[r1 + c1])) * inv_1020,
            };
            const Cell cc = {
                float(int(curr_luma[r0 + c0]) + int(curr_luma[r0 + c1]) +
                      int(curr_luma[r1 + c0]) + int(curr_luma[r1 + c1])) * inv_1020,
                float(int(curr_alpha[r0 + c0]) + int(curr_alpha[r0 + c1]) +
                      int(curr_alpha[r1 + c0]) + int(curr_alpha[r1 + c1])) * inv_1020,
            };
            prev_pad[dst_row + x] = pc;
            curr_pad[dst_row + x] = cc;
            if (cc.cov > .05f) {
                roi_min_x = std::min(roi_min_x, x);
                roi_max_x = std::max(roi_max_x, x);
                roi_min_y = std::min(roi_min_y, y);
                roi_max_y = std::max(roi_max_y, y);
            }
        }
    }
    if (roi_max_x < roi_min_x || roi_max_y < roi_min_y) {
        out.valid = true;
        return;
    }

    auto fill_border = [&](std::array<Cell, size_t(pad_w * pad_h)> &grid) {
        for (int y = 0; y < flow_h; ++y) {
            const size_t row = size_t(y + pad) * pad_w;
            const Cell left = grid[row + pad];
            const Cell right = grid[row + pad + flow_w - 1];
            for (int b = 0; b < pad; ++b) {
                grid[row + b] = left;
                grid[row + pad + flow_w + b] = right;
            }
        }
        for (int b = 0; b < pad; ++b) {
            std::copy_n(&grid[size_t(pad) * pad_w], pad_w, &grid[size_t(b) * pad_w]);
            std::copy_n(&grid[size_t(pad + flow_h - 1) * pad_w], pad_w,
                        &grid[size_t(pad + flow_h + b) * pad_w]);
        }
    };
    fill_border(prev_pad);
    fill_border(curr_pad);

    const int eval_min_x = std::max(0, roi_min_x - 1);
    const int eval_max_x = std::min(flow_w - 1, roi_max_x + 1);
    const int eval_min_y = std::max(0, roi_min_y - 1);
    const int eval_max_y = std::min(flow_h - 1, roi_max_y + 1);

    const auto sample_linear = [&](const std::array<Cell, size_t(pad_w * pad_h)> &grid,
                                   float x, float y) -> Cell {
        const float px = x + float(pad);
        const float py = y + float(pad);
        const int x0 = int(px);
        const int y0 = int(py);
        const float fx = px - float(x0);
        const float fy = py - float(y0);
        const size_t r0 = size_t(y0) * pad_w + size_t(x0);
        const size_t r1 = r0 + pad_w;
        const Cell &c00 = grid[r0];
        const Cell &c10 = grid[r0 + 1];
        const Cell &c01 = grid[r1];
        const Cell &c11 = grid[r1 + 1];
        const float w00 = (1.f - fx) * (1.f - fy);
        const float w10 = fx * (1.f - fy);
        const float w01 = (1.f - fx) * fy;
        const float w11 = fx * fy;
        return {
            c00.luma * w00 + c10.luma * w10 + c01.luma * w01 + c11.luma * w11,
            c00.cov * w00 + c10.cov * w10 + c01.cov * w01 + c11.cov * w11,
        };
    };

    std::array<vec2, size_t(flow_w * flow_h)> flow{};
    int active_min_x = flow_w, active_max_x = -1;
    int active_min_y = flow_h, active_max_y = -1;
    for (int y = eval_min_y; y <= eval_max_y; ++y) {
        for (int x = eval_min_x; x <= eval_max_x; ++x) {
            float max_cov = 0.f;
            Cell patch[9]{};
            for (int ky = -1; ky <= 1; ++ky) {
                const size_t row = size_t(y + pad + ky) * pad_w + size_t(x + pad);
                for (int kx = -1; kx <= 1; ++kx) {
                    const Cell c = curr_pad[row + kx];
                    patch[(ky + 1) * 3 + (kx + 1)] = c;
                    max_cov = std::max(max_cov, c.cov);
                }
            }
            if (max_cov <= .05f) continue;

            const auto patch_cost_l1 = [&](int dx, int dy) {
                float err = 0.f;
                const size_t base = size_t(y + pad - dy) * pad_w + size_t(x + pad - dx);
                for (int ky = -1; ky <= 1; ++ky) {
                    const size_t row = base + size_t(ky * pad_w);
                    const int p_off = (ky + 1) * 3 + 1;
                    for (int kx = -1; kx <= 1; ++kx) {
                        const Cell &c = patch[p_off + kx];
                        const Cell &p = prev_pad[row + kx];
                        err += std::abs(c.luma - p.luma) + std::abs(c.cov - p.cov) * 1.6f;
                    }
                }
                return err * (1.f / 9.f);
            };

            const float zero_cost = patch_cost_l1(0, 0);
            // Stationary cells cannot meet the motion margin or enter subpixel refinement.
            if (zero_cost <= .035f) continue;

            const auto patch_cost_linear_sq = [&](float fx, float fy) {
                float err = 0.f;
                for (int ky = -1; ky <= 1; ++ky) {
                    const int p_off = (ky + 1) * 3 + 1;
                    for (int kx = -1; kx <= 1; ++kx) {
                        const Cell &c = patch[p_off + kx];
                        const Cell p = sample_linear(prev_pad, float(x + kx) - fx, float(y + ky) - fy);
                        const float dl = c.luma - p.luma;
                        const float dc = c.cov - p.cov;
                        err += dl * dl + dc * dc * 2.56f;
                    }
                }
                return err * (1.f / 9.f);
            };

            float best_cost = zero_cost;
            float best_score = zero_cost;
            int best_dx = 0;
            int best_dy = 0;
            const auto test_candidate = [&](int dx, int dy) {
                if (dx == 0 && dy == 0) return;
                const float cost = patch_cost_l1(dx, dy);
                const float score = cost + 1e-4f * float(dx * dx + dy * dy);
                if (score < best_score) {
                    best_score = score;
                    best_cost = cost;
                    best_dx = dx;
                    best_dy = dy;
                }
            };

            // Coarse 2-cell stride then 1-cell refinement across [-3..+3] x [-3..+3].
            for (int dy : {-2, 0, 2}) {
                for (int dx : {-2, 0, 2}) test_candidate(dx, dy);
            }
            const int cx = best_dx;
            const int cy = best_dy;
            for (int dy = std::max(-3, cy - 1); dy <= std::min(3, cy + 1); ++dy) {
                for (int dx = std::max(-3, cx - 1); dx <= std::min(3, cx + 1); ++dx) test_candidate(dx, dy);
            }

            float disp_x = float(best_dx);
            float disp_y = float(best_dy);
            bool matched = (best_dx != 0 || best_dy != 0) &&
                           (zero_cost - best_cost > std::max(.035f, zero_cost * .18f));

            if (matched) {
                if (std::abs(best_dx) <= 2 && std::abs(best_dy) <= 2) {
                    const float c_xm = patch_cost_l1(best_dx - 1, best_dy);
                    const float c_xp = patch_cost_l1(best_dx + 1, best_dy);
                    const float denom_x = c_xm - 2.f * best_cost + c_xp;
                    const float fx = denom_x > .0001f
                        ? std::clamp(.5f * (c_xm - c_xp) / denom_x, -.5f, .5f) : 0.f;

                    const float c_ym = patch_cost_l1(best_dx, best_dy - 1);
                    const float c_yp = patch_cost_l1(best_dx, best_dy + 1);
                    const float denom_y = c_ym - 2.f * best_cost + c_yp;
                    const float fy = denom_y > .0001f
                        ? std::clamp(.5f * (c_ym - c_yp) / denom_y, -.5f, .5f) : 0.f;

                    disp_x += fx;
                    disp_y += fy;
                }
            } else if (best_dx == 0 && best_dy == 0 && zero_cost > .04f) {
                const float c0 = patch_cost_linear_sq(0.f, 0.f);
                if (c0 > .002f) {
                    const float cxm = patch_cost_linear_sq(-.5f, 0.f);
                    const float cxp = patch_cost_linear_sq(.5f, 0.f);
                    const float denom_x = cxm - 2.f * c0 + cxp;
                    const float fx = denom_x > .0001f
                        ? std::clamp(.25f * (cxm - cxp) / denom_x, -.5f, .5f) : 0.f;

                    const float cym = patch_cost_linear_sq(0.f, -.5f);
                    const float cyp = patch_cost_linear_sq(0.f, .5f);
                    const float denom_y = cym - 2.f * c0 + cyp;
                    const float fy = denom_y > .0001f
                        ? std::clamp(.25f * (cym - cyp) / denom_y, -.5f, .5f) : 0.f;

                    if (fx * fx + fy * fy > .0064f) {
                        const float sub_cost = patch_cost_linear_sq(fx, fy);
                        if (c0 - sub_cost > std::max(.004f, c0 * .18f)) {
                            disp_x = fx;
                            disp_y = fy;
                            matched = true;
                        }
                    }
                }
            }

            if (!matched) continue;
            vec2 vel = {(disp_x * 24.f) / dt, (disp_y * 24.f) / dt};
            const float speed_sq = vel.x * vel.x + vel.y * vel.y;
            if (speed_sq < 140.f * 140.f) continue;
            float speed = std::sqrt(speed_sq);
            const float gain = motion_detail::smoothstep(140.f, 320.f, speed);
            vel.x *= gain;
            vel.y *= gain;
            speed *= gain;
            if (speed > subject_motion_max_velocity && speed > 1e-4f) {
                const float clamp_s = subject_motion_max_velocity / speed;
                vel.x *= clamp_s;
                vel.y *= clamp_s;
            }
            flow[size_t(y * flow_w + x)] = vel;
            active_min_x = std::min(active_min_x, x);
            active_max_x = std::max(active_max_x, x);
            active_min_y = std::min(active_min_y, y);
            active_max_y = std::max(active_max_y, y);
        }
    }

    if (active_max_x < active_min_x || active_max_y < active_min_y) {
        out.valid = true;
        return;
    }

    const auto sample_flow_linear = [&](float fx_coord, float fy_coord) -> vec2 {
        return motion_detail::sample_vec2_grid(flow.data(), uint32_t(flow_w), uint32_t(flow_h), fx_coord, fy_coord);
    };

    constexpr float off_x = .75f / float(flow_w);
    constexpr float off_y = .75f / float(flow_h);
    const uint32_t out_min_x = uint32_t(std::max(0, (active_min_x - 2) / 2));
    const uint32_t out_max_x = uint32_t(std::min(int(subject_motion_grid_width) - 1, (active_max_x + 2) / 2));
    const uint32_t out_min_y = uint32_t(std::max(0, (active_min_y - 2) / 2));
    const uint32_t out_max_y = uint32_t(std::min(int(subject_motion_grid_height) - 1, (active_max_y + 2) / 2));
    for (uint32_t y = out_min_y; y <= out_max_y; ++y) {
        const float v = (float(y) + .5f) / float(subject_motion_grid_height);
        for (uint32_t x = out_min_x; x <= out_max_x; ++x) {
            const float u = (float(x) + .5f) / float(subject_motion_grid_width);
            vec2 sum_v{};
            float peak_speed = 0.f;
            float w_sum = 0.f;
            for (int i = 0; i < 4; ++i) {
                const float sx = (i == 1 || i == 3) ? off_x : -off_x;
                const float sy = i >= 2 ? off_y : -off_y;
                const vec2 f = sample_flow_linear(u + sx, v + sy);
                const float s = std::sqrt(f.x * f.x + f.y * f.y);
                const float w = motion_detail::smoothstep(10.f, 120.f, s);
                sum_v.x += f.x * (w + .05f);
                sum_v.y += f.y * (w + .05f);
                w_sum += w + .05f;
                peak_speed = std::max(peak_speed, s);
            }
            const vec2 vel = {sum_v.x / std::max(w_sum, .0001f), sum_v.y / std::max(w_sum, .0001f)};
            if (vel.x * vel.x + vel.y * vel.y >= 6400.f && peak_speed >= 140.f)
                out.velocity[size_t(y) * subject_motion_grid_width + size_t(x)] = vel;
        }
    }
    out.valid = true;
}

vec2 sample_subject_motion(const SubjectMotionField &field, vec2 position) {
    if (!field.valid) return {};
    const float u = position.x / motion_detail::canvas_width;
    const float v = position.y / motion_detail::canvas_height;
    if (u < 0.f || u > 1.f || v < 0.f || v > 1.f) return {};
    return motion_detail::sample_vec2_grid(field.velocity.data(), subject_motion_grid_width,
                                           subject_motion_grid_height, u, v);
}

float particle_heat(const ParticleState &particle, const ParticleSettings &settings) {
    if (settings.has_burn_lifetime()) return 1.f - particle.tint_mix;
    return motion_detail::age_envelope(particle.appearance_age, settings.heat, settings.fade_age());
}

PetalAppearance petal_appearance(const ParticleState &particle, float turbulence) {
    const uint32_t seed = motion_detail::petal_seed(particle);
    const float amount = std::clamp(turbulence, 0.f, 1.f);
    const float bank = motion_detail::petal_bank(particle, seed) * amount;
    const float turn = motion_detail::petal_noise(particle.spin_angle * .25f + particle.start.x * 64.f,
                                                  seed ^ 0xf51e7b29U, 64);
    const int rolls = int(motion_detail::mix_petal_seed(seed ^ 0x4b8732d1U) % 7) - 3;
    // Integer turns over the bounded clock keep both angle and noise seamless at its wrap.
    const float roll = particle.spin_angle * float(motion_detail::tau / 64.0) * float(rolls);
    return {particle.start.x * float(motion_detail::tau) + roll + turn * 1.4f * amount + bank * .35f,
            bank};
}
} // namespace glowbox
