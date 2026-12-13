#include "effects/atmosphere_settings.hpp"
#include "effects/atmosphere_settings_internal.hpp"
#include "effects/perceptual_color.hpp"
#include "bounded_setting.hpp"

#include <graphics/vec3.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <mutex>
#include <string>

namespace glowbox {
namespace atmosphere_detail {

void effective_depth_bounds(obs_data_t *s, float &near_d, float &far_d) {
    const float depth = bounded_setting(s, "depth", 0, 1);
    near_d = obs_data_has_user_value(s, "near_depth")
        ? bounded_setting(s, "near_depth", 0, 1)
        : std::max(0.f, depth - .03f / .55f);
    far_d = obs_data_has_user_value(s, "far_depth")
        ? bounded_setting(s, "far_depth", 0, 1)
        : std::min(1.f, depth + .03f / .55f);
    if (near_d > far_d) std::swap(near_d, far_d);
}

int infer_depth_placement(float near_d, float far_d) {
    const float lo = std::min(near_d, far_d);
    const float hi = std::max(near_d, far_d);
    for (int i = 0; i < 4; ++i) {
        if (std::abs(lo - depth_placement_presets[i][0]) <= .005f &&
            std::abs(hi - depth_placement_presets[i][1]) <= .005f)
            return i;
    }
    return 4;
}

bool apply_depth_placement(obs_data_t *s, int choice) {
    if (choice < 0 || choice > 3) return false;
    obs_data_set_double(s, "near_depth", depth_placement_presets[choice][0]);
    obs_data_set_double(s, "far_depth", depth_placement_presets[choice][1]);
    obs_data_set_int(s, "depth_placement", choice);
    return true;
}

bool sync_depth_placement_control(obs_data_t *s) {
    if (follows_subject(int(obs_data_get_int(s, "depth_placement"))))
        return false;
    float near_d = 0, far_d = 0;
    effective_depth_bounds(s, near_d, far_d);
    const int inferred = infer_depth_placement(near_d, far_d);
    if (obs_data_get_int(s, "depth_placement") != inferred) {
        obs_data_set_int(s, "depth_placement", inferred);
        return true;
    }
    return false;
}

void set_fade_and_lift_defaults(obs_data_t *settings) {
    const float heat = bounded_setting(settings, "heat", 0, 1);
    obs_data_set_default_double(settings, "fade_timing", double(particle_cooling_end_age(heat)) * 100.0);
    obs_data_set_default_double(settings, "lift_strength", double(heat) * 100.0);
}

int preset_motion_shape(int mode, int shape) {
    switch (ParticleMode(mode)) {
    case ParticleMode::Dust: return shape == int(ParticleShape::SoftRound) ? shape : int(ParticleShape::Grain);
    case ParticleMode::Fireflies: return int(ParticleShape::Firefly);
    case ParticleMode::Rain: return int(ParticleShape::Rain);
    case ParticleMode::Snow: return int(ParticleShape::Snow);
    case ParticleMode::Ember: return int(ParticleShape::Grain);
    case ParticleMode::Hearts: return int(ParticleShape::Heart);
    case ParticleMode::Stars: return int(ParticleShape::Star);
    case ParticleMode::CustomImage: return int(ParticleShape::CustomImage);
    default: return shape;
    }
}

} // namespace atmosphere_detail

namespace {
using namespace atmosphere_detail;
std::mutex settings_sync_mutex;

constexpr const char *mode_metadata_keys[] = {
    "mode", "active_mode", "particle_mode_looks",
    "move_morph_mode", "move_link_name",
    "depth_placement", "show_depth_guide", "custom_image_status", "trigger_burst",
    "setup_hint", "particle_setup_scene", "particle_setup_subject"
};

constexpr float lerp_f(float a, float b, float t) {
    return a + (b - a) * t;
}

#define GLOWBOX_PARTICLE_SIMPLE_FLOATS(X) \
    X(speed, "speed", .35, 0.f, 2.f, .65) \
    X(response, "light_response", .6, 0.f, 2.f, 1.6) \
    X(shadow_darkening, "shadow_darkening", 0, 0.f, 1.f, 0.0) \
    X(depth_scale, "depth_scale", 1.0, 0.f, 3.f, 1.0) \
    X(avoid_subject, "avoid_subject", 0, 0.f, 1.f, 0.0) \
    X(size_variation, "size_variation", 1, 0.f, 1.f, .85) \
    X(turbulence, "turbulence", 1, 0.f, 3.f, 1.2) \
    X(swirl_size, "swirl_size", 1, .25f, 4.f, 1.0) \
    X(opacity, "opacity", 1, 0.f, 1.f, 1.0) \
    X(softness, "softness", 1, 0.f, 4.f, 1.0) \
    X(emission, "emission", 0, 0.f, 4.f, 0.0) \
    X(body, "body", 0, 0.f, 1.f, .28) \
    X(pulse, "pulse", 0, 0.f, 1.f, 0.0) \
    X(cast_light, "cast_light", 0, 0.f, 4.f, 0.0) \
    X(light_range, "light_range", 160, 20.f, 400.f, 160.0) \
    X(rain_splashes, "rain_splashes", 0, 0.f, 1.f, 0.0) \
    X(splash_size, "splash_size", 3.5, .5f, 12.f, 3.5) \
    X(impact_width, "impact_width", 4.0, 0.f, 32.f, 4.0) \
    X(splash_variation, "splash_variation", .35, 0.f, 1.f, .35) \
    X(rain_speed, "rain_speed", 600, 0.f, 1600.f, 600.0) \
    X(rain_length, "rain_length", 24, 0.f, 100.f, 24.0) \
    X(rain_sheen, "rain_sheen", .6, 0.f, 1.f, .6) \
    X(rain_shape_variation, "rain_shape_variation", .7, 0.f, 1.f, .7) \
    X(rain_shimmer, "rain_shimmer", 1.0, 0.f, 2.f, 1.0) \
    X(snow_speed, "snow_speed", 120, 0.f, 500.f, 120.0) \
    X(heat, "heat", .75, 0.f, 1.f, .75) \
    X(updraft_speed, "updraft_speed", 110, 0.f, 400.f, 110.0) \
    X(blink_rhythm, "blink_rhythm", 1.0, 0.f, 3.f, 1.0) \
    X(wander, "wander", .6, 0.f, 2.f, .65) \
    X(subject_bounce, "subject_bounce", 0.0, 0.f, 1.f, 0.0) \
    X(subject_knock, "subject_knock", 0.0, 0.f, 2.f, 0.0) \
    X(burst_duration, "burst_duration", 2.5, .5f, 10.f, 2.5)

#define GLOWBOX_PARTICLE_SIMPLE_BOOLS(X) \
    X(heat_updraft, "heat_updraft") \
    X(cool_glow, "cool_glow") \
    X(cool_to_ash, "cool_to_ash")

#define GLOWBOX_PARTICLE_SIMPLE_INTS(X) \
    X(cast_light_depth, "cast_light_depth", int(CastLightDepth::Soft3D), 1LL) \
    X(custom_image_source, "custom_image_source", int(CustomImageSource::SingleImage), 1LL) \
    X(custom_motion_style, "custom_motion_style", int(CustomMotionStyle::RainDown), 3LL) \
    X(bounce_end, "bounce_end", int(BounceEnd::FadeOut), 1LL) \
    X(playback_mode, "playback_mode", int(PlaybackMode::Continuous), 1LL)

struct ModeRecipe {
    int shape = int(ParticleShape::Grain);
    int density = 185;
    double size = 4.6;
    double direction = 90.0;
    double drift = 6.0;
    double near_depth = .15;
    double far_depth = .85;
    int material_blend = int(ParticleBlend::Normal);
    uint32_t color = 0xffffffffU;
    const char *custom_image_path = "";
    const char *custom_image_folder = "";
    int motion_choice = -1;
    int symbol_style = 0;
    uint32_t end_color = 0xff0a0a0bU;
#define GLOWBOX_RECIPE_FLOAT(member, key, def_v, lo, hi, dust_v) double member = dust_v;
    GLOWBOX_PARTICLE_SIMPLE_FLOATS(GLOWBOX_RECIPE_FLOAT)
#undef GLOWBOX_RECIPE_FLOAT
#define GLOWBOX_RECIPE_BOOL(member, key) bool member = false;
    GLOWBOX_PARTICLE_SIMPLE_BOOLS(GLOWBOX_RECIPE_BOOL)
#undef GLOWBOX_RECIPE_BOOL
#define GLOWBOX_RECIPE_INT(member, key, def_v, max_v) int member = def_v;
    GLOWBOX_PARTICLE_SIMPLE_INTS(GLOWBOX_RECIPE_INT)
#undef GLOWBOX_RECIPE_INT
};

ModeRecipe mode_recipe_for(int mode) {
    ModeRecipe r;
    r.symbol_style = is_symbol_shape(mode) ? 1 : 0;

    switch (mode) {
    case 0: // Dust
        break;
    case 1: // Fireflies
    case 6: // Hearts
    case 7: // Stars
        r.shape = int(ParticleShape::Firefly);
        r.density = 140;
        r.size = 2.6;
        r.size_variation = .85;
        r.near_depth = .08;
        r.far_depth = .92;
        r.turbulence = 1.1;
        r.drift = 4.0;
        r.softness = 1.2;
        r.response = .3;
        r.body = 0.0;
        r.emission = 1.6;
        r.pulse = .85;
        r.cast_light = .9;
        r.light_range = 170.0;
        r.color = 0xff66f0c0U;
        if (mode == 6 || mode == 7) {
            r.shape = mode;
            r.density = 95;
            r.size = 12.0;
            r.size_variation = .95;
            r.near_depth = .02;
            r.speed = .7;
            r.turbulence = .8;
            r.swirl_size = 1.6;
            r.direction = -90.0;
            r.drift = 9.0;
            r.softness = 1.25;
            r.response = .25;
            r.body = .9;
            r.emission = 1.8;
            r.pulse = .6;
            r.cast_light = .16;
            r.light_range = 85.0;
            r.blink_rhythm = .38;
            r.material_blend = int(ParticleBlend::Overlay);
            r.color = mode == 6 ? 0xff9147ffU : 0xff9cd6ffU;
        }
        break;
    case 2: // Rain
        r.shape = int(ParticleShape::Rain);
        r.density = 700;
        r.size = 1.2;
        r.size_variation = .65;
        r.near_depth = .08;
        r.far_depth = .92;
        r.speed = 1.0;
        r.turbulence = .2;
        r.direction = 0.0;
        r.drift = 30.0;
        r.softness = .3;
        r.response = .65;
        r.body = .25;
        r.rain_speed = 1200.0;
        r.rain_sheen = .85;
        r.rain_splashes = .6;
        r.opacity = .85;
        break;
    case 3: // Snow
        r.shape = int(ParticleShape::Snow);
        r.density = 1000;
        r.size = 3.8;
        r.size_variation = .9;
        r.speed = 1.0;
        r.turbulence = 1.1;
        r.swirl_size = 1.2;
        r.direction = 0.0;
        r.drift = 28.0;
        r.softness = .52;
        r.body = .85;
        r.response = .55;
        break;
    case 4: // Ember
        r.shape = int(ParticleShape::Fleck);
        r.heat_updraft = true;
        r.cool_glow = true;
        r.cool_to_ash = true;
        r.density = 320;
        r.size = 2.4;
        r.size_variation = .65;
        r.near_depth = .08;
        r.far_depth = .92;
        r.speed = .85;
        r.turbulence = 1.4;
        r.swirl_size = .9;
        r.direction = 0.0;
        r.drift = 14.0;
        r.opacity = .9;
        r.softness = .9;
        r.response = .45;
        r.body = .65;
        r.emission = 1.35;
        r.pulse = .3;
        r.cast_light = .7;
        r.light_range = 150.0;
        r.heat = .82;
        r.updraft_speed = 130.0;
        r.color = 0xff3878ffU;
        break;
    case 8: // Custom Images
        r.shape = int(ParticleShape::CustomImage);
        r.density = 45;
        r.size = 24.0;
        r.size_variation = .45;
        r.near_depth = .08;
        r.far_depth = .92;
        r.speed = 1.0;
        r.turbulence = .65;
        r.swirl_size = 1.1;
        r.direction = 0.0;
        r.drift = 22.0;
        r.snow_speed = 220.0;
        r.updraft_speed = 150.0;
        r.softness = .5;
        r.response = .5;
        r.body = 1.0;
        r.light_range = 140.0;
        r.subject_bounce = .65;
        break;
    default:
        break;
    }
    return r;
}

void write_mode_recipe(obs_data_t *s, const ModeRecipe &r) {
    obs_data_set_int(s, "shape", r.shape);
    obs_data_set_int(s, "density", r.density);
    obs_data_set_double(s, "size", r.size);
    obs_data_set_double(s, "direction", r.direction);
    obs_data_set_double(s, "drift", r.drift);
    obs_data_set_double(s, "near_depth", r.near_depth);
    obs_data_set_double(s, "far_depth", r.far_depth);
    obs_data_set_int(s, "material_blend", r.material_blend);
    obs_data_set_int(s, "color", r.color);
    obs_data_set_string(s, "custom_image_path", r.custom_image_path);
    obs_data_set_string(s, "custom_image_folder", r.custom_image_folder);
    obs_data_set_int(s, "motion_choice", r.motion_choice);
    obs_data_set_int(s, "symbol_style", r.symbol_style);
    obs_data_set_int(s, "end_color", r.end_color);
#define GLOWBOX_WRITE_RECIPE_FLOAT(member, key, def_v, lo, hi, dust_v) obs_data_set_double(s, key, r.member);
    GLOWBOX_PARTICLE_SIMPLE_FLOATS(GLOWBOX_WRITE_RECIPE_FLOAT)
#undef GLOWBOX_WRITE_RECIPE_FLOAT
#define GLOWBOX_WRITE_RECIPE_BOOL(member, key) obs_data_set_bool(s, key, r.member);
    GLOWBOX_PARTICLE_SIMPLE_BOOLS(GLOWBOX_WRITE_RECIPE_BOOL)
#undef GLOWBOX_WRITE_RECIPE_BOOL
#define GLOWBOX_WRITE_RECIPE_INT(member, key, def_v, max_v) obs_data_set_int(s, key, r.member);
    GLOWBOX_PARTICLE_SIMPLE_INTS(GLOWBOX_WRITE_RECIPE_INT)
#undef GLOWBOX_WRITE_RECIPE_INT
    obs_data_unset_user_value(s, "fade_timing");
    obs_data_unset_user_value(s, "lift_strength");
    obs_data_unset_user_value(s, "blink_enabled");
}

void apply_mode_defaults(obs_data_t *s, int mode) {
    write_mode_recipe(s, mode_recipe_for(mode));
}

bool is_mode_metadata_key(const char *name) {
    if (!name) return false;
    for (const char *key : mode_metadata_keys)
        if (std::strcmp(name, key) == 0) return true;
    return false;
}

void erase_mode_metadata(obs_data_t *settings) {
    for (const char *key : mode_metadata_keys)
        obs_data_erase(settings, key);
}

bool has_look_user_values(obs_data_t *settings) {
    for (auto *item = obs_data_first(settings); item; obs_data_item_next(&item)) {
        if (obs_data_item_has_user_value(item) && !is_mode_metadata_key(obs_data_item_get_name(item))) {
            obs_data_item_release(&item);
            return true;
        }
    }
    return false;
}

obs_data_t *create_look_defaults_data() {
    auto *holder = obs_data_create();
    particle_defaults(holder);
    auto *defaults = obs_data_get_defaults(holder);
    obs_data_release(holder);
    erase_mode_metadata(defaults);
    return defaults;
}

obs_data_t *snapshot_particle_look(obs_data_t *settings) {
    const int placement = int(obs_data_get_int(settings, "depth_placement"));
    float near_d, far_d;
    effective_depth_bounds(settings, near_d, far_d);
    // Custom needs a saved marker only when its bounds could also mean a named preset.
    const bool keep_placement = obs_data_has_user_value(settings, "depth_placement") &&
        (follows_subject(placement) ||
         (placement == int(DepthPlacement::CustomRange) && infer_depth_placement(near_d, far_d) != placement));
    auto *look = create_look_defaults_data();
    obs_data_apply(look, settings);
    erase_mode_metadata(look);
    if (keep_placement) obs_data_set_int(look, "depth_placement", placement);
    return look;
}

void restore_particle_look(obs_data_t *settings, obs_data_t *look, int target) {
    auto *defaults = create_look_defaults_data();
    obs_data_apply(settings, defaults);
    obs_data_release(defaults);
    apply_mode_defaults(settings, target);
    obs_data_apply(settings, look);
    const int placement = int(obs_data_get_int(look, "depth_placement"));
    if (obs_data_has_user_value(look, "depth_placement") &&
        (follows_subject(placement) || placement == int(DepthPlacement::CustomRange))) {
        obs_data_set_int(settings, "depth_placement", placement);
    } else {
        obs_data_set_int(settings, "depth_placement", int(DepthPlacement::CustomRange));
        sync_depth_placement_control(settings);
    }
}

bool sync_particle_mode_bank_unlocked(obs_data_t *s) {
    int active = int(obs_data_get_int(s, "active_mode"));
    if (active < 0 || active > 8) {
        const int initial_mode = infer_particle_mode(s);
        bool changed = false;
        if (!obs_data_has_user_value(s, "mode"))
            obs_data_set_int(s, "mode", initial_mode);
        if (!has_look_user_values(s)) {
            apply_mode_defaults(s, initial_mode == 5 ? 0 : initial_mode);
            changed = true;
        } else if (initial_mode != 0 && initial_mode != 5 && !obs_data_has_user_value(s, "shape")) {
            // Fill the new mode without replacing explicit values in a saved or partially specified look.
            auto *look = obs_data_create();
            obs_data_apply(look, s);
            erase_mode_metadata(look);
            apply_mode_defaults(s, initial_mode);
            obs_data_apply(s, look);
            obs_data_release(look);
            changed = true;
        }
        obs_data_set_int(s, "active_mode", initial_mode);
        return changed;
    }

    const int target = int(std::clamp(obs_data_get_int(s, "mode"), 0LL, 8LL));
    if (target == active) return false;

    obs_data_t *looks = obs_data_get_obj(s, "particle_mode_looks");
    if (!looks) looks = obs_data_create();

    auto *outgoing = snapshot_particle_look(s);
    obs_data_set_obj(looks, std::to_string(active).c_str(), outgoing);
    obs_data_release(outgoing);

    if (auto *saved = obs_data_get_obj(looks, std::to_string(target).c_str())) {
        restore_particle_look(s, saved, target);
        obs_data_release(saved);
    } else if (target != int(ParticleMode::Custom)) {
        auto *defaults = create_look_defaults_data();
        obs_data_apply(s, defaults);
        obs_data_release(defaults);
        apply_mode_defaults(s, target);
        obs_data_set_int(s, "depth_placement", int(DepthPlacement::CustomRange));
        sync_depth_placement_control(s);
    } else {
        // Materialize every look key onto Custom so Properties and external updates stay aligned.
        auto *current = snapshot_particle_look(s);
        obs_data_apply(s, current);
        obs_data_release(current);
    }

    obs_data_set_obj(s, "particle_mode_looks", looks);
    obs_data_release(looks);
    obs_data_set_int(s, "active_mode", target);
    return true;
}
} // namespace

bool equal_area_region(const ParticleAreaRegion &a, const ParticleAreaRegion &b) {
    if (a.active != b.active) return false;
    if (!a.active) return true;
    const auto near_vec = [](vec2 p, vec2 q) {
        return std::abs(p.x - q.x) <= .05f && std::abs(p.y - q.y) <= .05f;
    };
    return near_vec(a.origin, b.origin) && near_vec(a.axis_u, b.axis_u) && near_vec(a.axis_v, b.axis_v);
}

bool particle_area_covers_canvas(const ParticleAreaRegion &region) {
    const float det = region.axis_u.x * region.axis_v.y - region.axis_u.y * region.axis_v.x;
    if (std::abs(det) < 1e-3f) return false;
    const float lu = std::hypot(region.axis_u.x, region.axis_u.y);
    const float lv = std::hypot(region.axis_v.x, region.axis_v.y);
    const float tol_u = 1.5f / std::max(1.f, lu);
    const float tol_v = 1.5f / std::max(1.f, lv);
    const vec2 corners[4] = {{0.f, 0.f}, {1920.f, 0.f}, {1920.f, 1080.f}, {0.f, 1080.f}};
    for (const vec2 q : corners) {
        const float dx = q.x - region.origin.x;
        const float dy = q.y - region.origin.y;
        const float u = (dx * region.axis_v.y - dy * region.axis_v.x) / det;
        const float v = (region.axis_u.x * dy - region.axis_u.y * dx) / det;
        if (u < -tol_u || u > 1.f + tol_u || v < -tol_v || v > 1.f + tol_v)
            return false;
    }
    return true;
}

ParticleAreaRegion compute_particle_area_region(const matrix4 &transform, const obs_sceneitem_crop &crop,
                                                uint32_t scene_width, uint32_t scene_height) {
    if (!scene_width || !scene_height) return {};
    const float left = float(crop.left);
    const float top = float(crop.top);
    const float right = 1920.f - float(crop.right);
    const float bottom = 1080.f - float(crop.bottom);
    if (right <= left || bottom <= top)
        return {true, {0.f, 0.f}, {0.f, 0.f}, {0.f, 0.f}};
    const float sx = 1920.f / float(scene_width);
    const float sy = 1080.f / float(scene_height);
    const auto to_sim = [&](float lx, float ly) {
        vec3 pt;
        vec3_set(&pt, lx, ly, 0.f);
        vec3_transform(&pt, &pt, &transform);
        return vec2{pt.x * sx, pt.y * sy};
    };
    const vec2 tl = to_sim(left, top);
    const vec2 tr = to_sim(right, top);
    const vec2 bl = to_sim(left, bottom);
    ParticleAreaRegion region;
    region.origin = tl;
    region.axis_u = {tr.x - tl.x, tr.y - tl.y};
    region.axis_v = {bl.x - tl.x, bl.y - tl.y};
    region.active = !particle_area_covers_canvas(region);
    return region;
}

ParticleAreaRegion lerp_area_region(const ParticleAreaRegion &a, const ParticleAreaRegion &b, float t) {
    const float u = std::clamp(t, 0.f, 1.f);
    const vec2 ca = {a.origin.x + .5f * (a.axis_u.x + a.axis_v.x),
                     a.origin.y + .5f * (a.axis_u.y + a.axis_v.y)};
    const vec2 cb = {b.origin.x + .5f * (b.axis_u.x + b.axis_v.x),
                     b.origin.y + .5f * (b.axis_u.y + b.axis_v.y)};
    const vec2 c = {lerp_f(ca.x, cb.x, u), lerp_f(ca.y, cb.y, u)};

    const float lua = std::hypot(a.axis_u.x, a.axis_u.y);
    const float lva = std::hypot(a.axis_v.x, a.axis_v.y);
    const float lub = std::hypot(b.axis_u.x, b.axis_u.y);
    const float lvb = std::hypot(b.axis_v.x, b.axis_v.y);
    const float deta = a.axis_u.x * a.axis_v.y - a.axis_u.y * a.axis_v.x;
    const float detb = b.axis_u.x * b.axis_v.y - b.axis_u.y * b.axis_v.x;
    const float dota = a.axis_u.x * a.axis_v.x + a.axis_u.y * a.axis_v.y;
    const float dotb = b.axis_u.x * b.axis_v.x + b.axis_u.y * b.axis_v.y;
    const bool ortho_a = lua > 1e-3f && lva > 1e-3f && std::abs(dota) <= .01f * lua * lva;
    const bool ortho_b = lub > 1e-3f && lvb > 1e-3f && std::abs(dotb) <= .01f * lub * lvb;

    ParticleAreaRegion out;
    out.active = true;
    if (ortho_a && ortho_b && deta * detb > 0.f) {
        constexpr double tau = 6.2831853071795864769;
        const float ang_a = std::atan2(a.axis_u.y, a.axis_u.x);
        const float ang_b = std::atan2(b.axis_u.y, b.axis_u.x);
        const float delta = float(std::remainder(double(ang_b) - double(ang_a), tau));
        const float ang = ang_a + delta * u;
        const float lu = lerp_f(lua, lub, u);
        const float lv = lerp_f(lva, lvb, u);
        const float cs = std::cos(ang);
        const float sn = std::sin(ang);
        const float sign = deta >= 0.f ? 1.f : -1.f;
        out.axis_u = {cs * lu, sn * lu};
        out.axis_v = {-sign * sn * lv, sign * cs * lv};
        out.origin = {c.x - .5f * (out.axis_u.x + out.axis_v.x),
                      c.y - .5f * (out.axis_u.y + out.axis_v.y)};
        return out;
    }

    out.origin = {lerp_f(a.origin.x, b.origin.x, u), lerp_f(a.origin.y, b.origin.y, u)};
    out.axis_u = {lerp_f(a.axis_u.x, b.axis_u.x, u), lerp_f(a.axis_u.y, b.axis_u.y, u)};
    out.axis_v = {lerp_f(a.axis_v.x, b.axis_v.x, u), lerp_f(a.axis_v.y, b.axis_v.y, u)};
    return out;
}

int infer_particle_mode(obs_data_t *s) {
    if (obs_data_has_user_value(s, "mode"))
        return int(std::clamp(obs_data_get_int(s, "mode"), 0LL, 8LL));
    if (!obs_data_has_user_value(s, "shape"))
        return 0;
    const int shape = int(std::clamp(obs_data_get_int(s, "shape"), 0LL, static_cast<long long>(ParticleShape::Fleck)));
    if (shape == int(ParticleShape::Fleck)) return int(ParticleMode::Ember);
    if (is_symbol_shape(shape) || is_custom_image_shape(shape)) return shape;
    if (shape == 3) return 1;
    if (shape == 4) return 2;
    if (shape == 5) return 3;
    const double body_value = obs_data_has_user_value(s, "body") ? obs_data_get_double(s, "body") : 0.0;
    const double emission_value = obs_data_has_user_value(s, "emission") ? obs_data_get_double(s, "emission") : 0.0;
    if ((shape == 0 || shape == 1) && emission_value <= 0.0 && body_value <= 0.0)
        return 0;
    return 5;
}

bool sync_particle_mode_bank(obs_data_t *s) {
    std::lock_guard<std::mutex> lock(settings_sync_mutex);
    const bool switched = sync_particle_mode_bank_unlocked(s);
    set_fade_and_lift_defaults(s);
    return switched;
}

ParticleSettings read_particle_settings(obs_data_t *s) {
    std::lock_guard<std::mutex> lock(settings_sync_mutex);
    ParticleSettings p;
    p.mode = infer_particle_mode(s);
    p.count = unsigned(std::clamp(obs_data_get_int(s, "density"), 0LL, (long long)max_particles));
    p.seed = unsigned(std::clamp(obs_data_get_int(s, "seed"), 0LL, 1000000LL));
    p.fleck = obs_data_get_int(s, "shape") == int(ParticleShape::Fleck);
    p.shape = p.fleck ? int(ParticleShape::Grain) : int(std::clamp(obs_data_get_int(s, "shape"), 0LL, 8LL));
    p.size = bounded_setting(s, "size", is_custom_image_shape(p.shape) ? 4.f : .5f,
                             is_custom_image_shape(p.shape) ? 72.f : 12.f);
    p.direction = bounded_setting(s, "direction", -180, 180);
    const bool rain_drift = p.shape == 4 || (p.fleck && p.mode == int(ParticleMode::Rain));
    p.drift = bounded_setting(s, "drift", 0, rain_drift ? 1600.f : 100.f);
    p.legacy_drift = !obs_data_has_user_value(s, "drift");
    p.show_depth_guide = obs_data_get_bool(s, "show_depth_guide");
    p.depth = bounded_setting(s, "depth", 0, 1);
    const int placement = int(obs_data_get_int(s, "depth_placement"));
    p.volume = follows_subject(placement) || obs_data_has_user_value(s, "near_depth") || obs_data_has_user_value(s, "far_depth");
    effective_depth_bounds(s, p.near_depth, p.far_depth);
    if (follows_subject(placement)) {
        p.depth_placement = placement;
        place_particle_depth(p, subject_plane_distance(.25f));
    } else {
        const bool explicit_range = obs_data_has_user_value(s, "depth_placement") &&
            obs_data_get_int(s, "depth_placement") == int(DepthPlacement::CustomRange);
        p.depth_placement = explicit_range ? int(DepthPlacement::CustomRange) : infer_depth_placement(p.near_depth, p.far_depth);
    }
    p.behind_subject_weight = p.depth_placement == int(DepthPlacement::FollowBehind) ? 0.f : 1.f;
    const auto blend = obs_data_get_int(s, "material_blend");
    p.material_blend = blend >= 0 && blend <= 2 ? ParticleBlend(blend) : ParticleBlend::Normal;
    if (obs_data_has_user_value(s, "fade_timing"))
        p.fade_end_age = bounded_setting(s, "fade_timing", 32, 92) / 100.f;
    if (obs_data_has_user_value(s, "lift_strength"))
        p.lift_strength = bounded_setting(s, "lift_strength", 0, 100) / 100.f;
    const auto area_mode = obs_data_get_int(s, "area_mode");
    p.area_mode = area_mode == int(ParticleAreaMode::ClipToBox)
        ? int(ParticleAreaMode::ClipToBox) : int(ParticleAreaMode::SpawnArea);
    p.area_concentration = bounded_setting(s, "area_concentration", 0, 1);
    p.area_feather = bounded_setting(s, "area_feather", 0, 1);
    const char *image_path = obs_data_get_string(s, "custom_image_path");
    p.custom_image_path = image_path ? image_path : "";
    const char *image_folder = obs_data_get_string(s, "custom_image_folder");
    p.custom_image_folder = image_folder ? image_folder : "";
#define GLOWBOX_READ_FLOAT(member, key, def_v, lo, hi, dust_v) p.member = bounded_setting(s, key, lo, hi);
    GLOWBOX_PARTICLE_SIMPLE_FLOATS(GLOWBOX_READ_FLOAT)
#undef GLOWBOX_READ_FLOAT
#define GLOWBOX_READ_BOOL(member, key) p.member = obs_data_get_bool(s, key);
    GLOWBOX_PARTICLE_SIMPLE_BOOLS(GLOWBOX_READ_BOOL)
#undef GLOWBOX_READ_BOOL
#define GLOWBOX_READ_INT(member, key, def_v, max_v) p.member = int(std::clamp(obs_data_get_int(s, key), 0LL, max_v));
    GLOWBOX_PARTICLE_SIMPLE_INTS(GLOWBOX_READ_INT)
#undef GLOWBOX_READ_INT

    const int authored_shape = p.shape;
    const int preset_shape = p.fleck ? authored_shape : preset_motion_shape(p.mode, authored_shape);
    const int motion = int(obs_data_get_int(s, "motion_choice"));
    if (motion != -1) p.heat_updraft = motion == 5;
    if (motion == -1 && preset_shape != authored_shape) p.motion_shape = preset_shape;
    if (motion >= 0 && motion <= 3) {
        p.motion_shape = int(ParticleShape::CustomImage);
        p.motion_style_override = true;
        p.custom_motion_style = motion;
    } else if (motion == 4) {
        p.motion_shape = int(ParticleShape::Firefly);
    }
    p.blink_override = obs_data_has_user_value(s, "blink_enabled")
        ? int(obs_data_get_bool(s, "blink_enabled")) : int(uses_firefly_motion(preset_shape));
    const bool has_image = !(p.custom_image_source == 0 ? p.custom_image_path : p.custom_image_folder).empty();
    p.symbol_style = has_image && is_symbol_shape(authored_shape) && authored_shape == p.mode;
    if (is_custom_image_shape(authored_shape) && obs_data_get_int(s, "symbol_style")) {
        p.symbol_style = true;
        if (p.motion_shape < 0) p.motion_shape = authored_shape;
        p.shape = is_symbol_shape(preset_shape) ? preset_shape : int(ParticleShape::Heart);
        p.size = bounded_setting(s, "size", .5f, 12.f);
    }
    p.end_color = uint32_t(obs_data_get_int(s, "end_color"));
    p.move_morph_mode = int(std::clamp(obs_data_get_int(s, "move_morph_mode"), 0LL, 2LL));
    const char *link = obs_data_get_string(s, "move_link_name");
    p.move_link_name = link ? link : "";
    vec4_from_rgba(&p.color, uint32_t(obs_data_get_int(s, "color")));
    return p;
}

ParticleSettings lerp_particle_settings(const ParticleSettings &a, const ParticleSettings &b, float t) {
    const float u = std::clamp(t, 0.f, 1.f);
    ParticleSettings out = u < .5f ? a : b;
    // Retain start seed so ParticleMotion stays continuous across the full Move transition.
    out.seed = a.seed;
    out.count = unsigned(std::clamp(
        std::lround(double(a.count) + double(int(b.count) - int(a.count)) * double(u)),
        0L, long(max_particles)));
    out.size = lerp_f(a.size, b.size, u);
    out.direction = std::remainder(a.direction + std::remainder(b.direction - a.direction, 360.f) * u, 360.f);
    out.drift = lerp_f(a.drift, b.drift, u);
    out.show_depth_guide = false;
#define GLOWBOX_LERP_FLOAT(member, key, def_v, lo, hi, dust_v) out.member = lerp_f(a.member, b.member, u);
    GLOWBOX_PARTICLE_SIMPLE_FLOATS(GLOWBOX_LERP_FLOAT)
#undef GLOWBOX_LERP_FLOAT
    out.near_depth = lerp_f(a.near_depth, b.near_depth, u);
    out.far_depth = lerp_f(a.far_depth, b.far_depth, u);
    if (out.near_depth > out.far_depth) std::swap(out.near_depth, out.far_depth);
    if (a.fade_end_age >= 0.f || b.fade_end_age >= 0.f)
        out.fade_end_age = lerp_f(a.fade_age(), b.fade_age(), u);
    if (a.lift_strength >= 0.f || b.lift_strength >= 0.f)
        out.lift_strength = lerp_f(a.rise_lift(), b.rise_lift(), u);
    out.depth = lerp_f(a.depth, b.depth, u);
    out.volume = a.volume || b.volume;
    if (a.volume != b.volume) {
        // Legacy depth is a thin slab. Start from that slab when blending into a volume.
        const float half_slab = .03f / .55f;
        const float a_near = a.volume ? a.near_depth : std::clamp(a.depth - half_slab, 0.f, 1.f);
        const float a_far = a.volume ? a.far_depth : std::clamp(a.depth + half_slab, 0.f, 1.f);
        const float b_near = b.volume ? b.near_depth : std::clamp(b.depth - half_slab, 0.f, 1.f);
        const float b_far = b.volume ? b.far_depth : std::clamp(b.depth + half_slab, 0.f, 1.f);
        out.near_depth = lerp_f(a_near, b_near, u);
        out.far_depth = lerp_f(a_far, b_far, u);
    }
    out.depth_placement = (follows_subject(a.depth_placement) && a.depth_placement == b.depth_placement)
        ? a.depth_placement
        : infer_depth_placement(out.near_depth, out.far_depth);
    out.behind_subject_weight = lerp_f(a.behind_subject_weight, b.behind_subject_weight, u);
    out.legacy_drift = a.legacy_drift && b.legacy_drift;
    const bool a_area = a.area_mode == int(ParticleAreaMode::SpawnArea) && a.area.active;
    const bool b_area = b.area_mode == int(ParticleAreaMode::SpawnArea) && b.area.active;
    if (a_area && b_area) {
        out.area = lerp_area_region(a.area, b.area, u);
    } else if (a_area) {
        out.area = a.area;
    } else if (b_area) {
        out.area = b.area;
    } else {
        out.area = {};
    }
    out.area_concentration = lerp_f(a_area ? a.area_concentration : 0.f,
                                    b_area ? b.area_concentration : 0.f, u);
    out.area_feather = lerp_f(a.area_feather, b.area_feather, u);
    color::Transition tint;
    tint.set(a.color, b.color);
    out.color = tint.at(u);
    return out;
}

void build_morph_appearances(const ParticleSettings &start, const ParticleSettings &end, float progress,
                             ParticleSettings out[2]) {
    const ParticleSettings morphed = lerp_particle_settings(start, end, progress);
    out[0] = morphed;
    out[1] = morphed;
    const bool cross_custom =
        (!start.fleck && is_custom_image_shape(start.shape)) != (!end.fleck && is_custom_image_shape(end.shape));
    for (int n = 0; n < 2; ++n) {
        const auto &endpoint = n ? end : start;
        out[n].mode = endpoint.mode;
        out[n].shape = endpoint.shape;
        out[n].fleck = endpoint.fleck;
        out[n].heat_updraft = endpoint.heat_updraft;
        out[n].cool_glow = endpoint.cool_glow;
        out[n].cool_to_ash = endpoint.cool_to_ash;
        out[n].custom_image_source = endpoint.custom_image_source;
        out[n].custom_image_path = endpoint.custom_image_path;
        out[n].custom_image_folder = endpoint.custom_image_folder;
        out[n].custom_motion_style = endpoint.custom_motion_style;
        out[n].motion_shape = endpoint.motion_shape;
        out[n].motion_style_override = endpoint.motion_style_override;
        out[n].symbol_style = endpoint.symbol_style;
        out[n].blink_override = endpoint.blink_override;
        out[n].end_color = endpoint.end_color;
        out[n].playback_mode = int(PlaybackMode::Continuous);
        // Blend is a material identity: fade endpoint renders instead of switching it at halfway.
        out[n].material_blend = endpoint.material_blend;
        out[n].cast_light_depth = endpoint.cast_light_depth;
        out[n].show_depth_guide = false;
        out[n].count = endpoint.count;
        // Membership changes fade between endpoints instead of moving a visible particle into Area.
        out[n].area_mode = endpoint.area_mode;
        out[n].area.active =
            endpoint.area_mode == int(ParticleAreaMode::SpawnArea) && endpoint.area.active;
        out[n].area_concentration = endpoint.area_concentration;
        if (cross_custom) {
            // Isolate native endpoint visuals when morphing between Custom Images and procedural glows.
            out[n].size = endpoint.size;
            out[n].size_variation = endpoint.size_variation;
            out[n].body = endpoint.body;
            out[n].emission = endpoint.emission;
            out[n].pulse = endpoint.pulse;
            out[n].color = endpoint.color;
            out[n].softness = endpoint.softness;
            out[n].response = endpoint.response;
            out[n].shadow_darkening = endpoint.shadow_darkening;
            out[n].cast_light = endpoint.cast_light;
            out[n].light_range = endpoint.light_range;
            out[n].subject_bounce = endpoint.subject_bounce;
            out[n].bounce_end = endpoint.bounce_end;
        }
    }
}

bool equal_particle_settings(const ParticleSettings &a, const ParticleSettings &b) {
    return a.mode == b.mode && a.count == b.count && a.seed == b.seed && a.shape == b.shape &&
           a.fleck == b.fleck && a.size == b.size && a.direction == b.direction && a.drift == b.drift &&
           a.show_depth_guide == b.show_depth_guide &&
           a.near_depth == b.near_depth && a.far_depth == b.far_depth &&
           a.depth_placement == b.depth_placement &&
           a.depth == b.depth && a.volume == b.volume && a.legacy_drift == b.legacy_drift &&
           a.material_blend == b.material_blend &&
           a.fade_age() == b.fade_age() && a.rise_lift() == b.rise_lift() &&
           a.area_mode == b.area_mode && equal_area_region(a.area, b.area) &&
           a.area_concentration == b.area_concentration && a.area_feather == b.area_feather &&
           a.custom_image_path == b.custom_image_path && a.custom_image_folder == b.custom_image_folder &&
           a.motion_shape == b.motion_shape && a.symbol_style == b.symbol_style &&
           a.blink_override == b.blink_override && a.motion_style_override == b.motion_style_override &&
           a.end_color == b.end_color &&
#define GLOWBOX_EQ_FLOAT(member, key, def_v, lo, hi, dust_v) a.member == b.member &&
           GLOWBOX_PARTICLE_SIMPLE_FLOATS(GLOWBOX_EQ_FLOAT)
#undef GLOWBOX_EQ_FLOAT
#define GLOWBOX_EQ_BOOL(member, key) a.member == b.member &&
           GLOWBOX_PARTICLE_SIMPLE_BOOLS(GLOWBOX_EQ_BOOL)
#undef GLOWBOX_EQ_BOOL
#define GLOWBOX_EQ_INT(member, key, def_v, max_v) a.member == b.member &&
           GLOWBOX_PARTICLE_SIMPLE_INTS(GLOWBOX_EQ_INT)
#undef GLOWBOX_EQ_INT
           a.color.x == b.color.x && a.color.y == b.color.y && a.color.z == b.color.z &&
           a.color.w == b.color.w;
}

void particle_defaults(obs_data_t *s) {
    obs_data_set_default_int(s, "mode", 0);
    obs_data_set_default_int(s, "active_mode", -1);
    obs_data_set_default_int(s, "shape", 0);
    obs_data_set_default_int(s, "material_blend", int(ParticleBlend::Normal));
    obs_data_set_default_int(s, "move_morph_mode", 0);
    obs_data_set_default_string(s, "move_link_name", "");
    obs_data_set_default_int(s, "density", 160);
    obs_data_set_default_int(s, "seed", 17);
    obs_data_set_default_double(s, "size", 1.4);
    obs_data_set_default_double(s, "depth", .8);
    obs_data_set_default_double(s, "direction", 90);
    obs_data_set_default_double(s, "drift", 0);
    obs_data_set_default_double(s, "near_depth", .74545455);
    obs_data_set_default_double(s, "far_depth", .85454545);
    obs_data_set_default_int(s, "depth_placement", 4);
    obs_data_set_default_bool(s, "show_depth_guide", false);
    obs_data_set_default_int(s, "color", 0xffffffff);
    obs_data_set_default_int(s, "area_mode", int(ParticleAreaMode::SpawnArea));
    obs_data_set_default_double(s, "area_concentration", 1.0);
    obs_data_set_default_double(s, "area_feather", .35);
    obs_data_set_default_string(s, "custom_image_path", "");
    obs_data_set_default_string(s, "custom_image_folder", "");
    obs_data_set_default_int(s, "motion_choice", -1);
    obs_data_set_default_int(s, "symbol_style", 0);
    obs_data_set_default_int(s, "end_color", 0xff0a0a0b);
#define GLOWBOX_DEFAULT_FLOAT(member, key, def_v, lo, hi, dust_v) obs_data_set_default_double(s, key, def_v);
    GLOWBOX_PARTICLE_SIMPLE_FLOATS(GLOWBOX_DEFAULT_FLOAT)
#undef GLOWBOX_DEFAULT_FLOAT
#define GLOWBOX_DEFAULT_BOOL(member, key) obs_data_set_default_bool(s, key, false);
    GLOWBOX_PARTICLE_SIMPLE_BOOLS(GLOWBOX_DEFAULT_BOOL)
#undef GLOWBOX_DEFAULT_BOOL
#define GLOWBOX_DEFAULT_INT(member, key, def_v, max_v) obs_data_set_default_int(s, key, def_v);
    GLOWBOX_PARTICLE_SIMPLE_INTS(GLOWBOX_DEFAULT_INT)
#undef GLOWBOX_DEFAULT_INT
}
} // namespace glowbox
