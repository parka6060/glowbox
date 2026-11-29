#include "move_animation.hpp"
#include "effects/leaf_canopy.hpp"
#include <map>
#include <sstream>
#include <iomanip>

namespace glowbox::move {
namespace {
// Move 2.12's public matched-item easing settings. These standard curves follow Auerhaus easing.c (2011 Auerhaus Development, WTFPL v2), also used by Move. https://github.com/exeldro/obs-move-transition/blob/2.12.0/easing.c
float bounce_out(float t) {
    if (t < 4.f / 11)
        return 121 * t * t / 16;
    if (t < 8.f / 11)
        return 363.f / 40 * t * t - 99.f / 10 * t + 17.f / 5;
    if (t < 9.f / 10)
        return 4356.f / 361 * t * t - 35442.f / 1805 * t + 16061.f / 1805;
    return 54.f / 5 * t * t - 513.f / 25 * t + 268.f / 25;
}
float ease_in(float t, int curve) {
    constexpr float pi = 3.14159265358979323846f;
    switch (curve) {
    case 1:
        return t * t;
    case 2:
        return t * t * t;
    case 3:
        return t * t * t * t;
    case 4:
        return t * t * t * t * t;
    case 5:
        return std::sin((t - 1) * pi * .5f) + 1;
    case 6:
        return 1 - std::sqrt(std::max(0.f, 1 - t * t));
    case 7:
        return t == 0 ? 0 : std::exp2(10 * (t - 1));
    case 8:
        return std::sin(13 * pi * .5f * t) * std::exp2(10 * (t - 1));
    case 9:
        return 1 - bounce_out(1 - t);
    case 10:
        return t * t * t - t * std::sin(t * pi);
    default:
        return t;
    }
}
} // namespace

float move_eased(float t, int easing, int curve) {
    if (t <= 0 || t >= 1 || easing == 0 || curve < 1 || curve > 10)
        return t;
    if (easing == 1)
        return ease_in(t, curve);
    if (easing == 2)
        return 1 - ease_in(1 - t, curve);
    if (easing == 3)
        return t < .5f ? .5f * ease_in(2 * t, curve) : 1 - .5f * ease_in(2 - 2 * t, curve);
    return t;
}
// Controls outside this table blend between separate renders instead of interpolating values.
namespace {
enum class ControlGroup { Scene, Light, Rim, Shadow, Reactive, Screen };
struct AnimatedControl {
    const char *key;
    float Compositor::*field = nullptr;
    float LightingValues::*light_field = nullptr;
    float SceneView::*view_field = nullptr;
    float angle_wrap_period = 0;
    bool interpolate_in_stops = false;
    ControlGroup group = ControlGroup::Scene;

    constexpr AnimatedControl(const char *key, float Compositor::*field, float wrap = 0, bool stops = false,
                              ControlGroup group = ControlGroup::Scene)
        : key(key), field(field), angle_wrap_period(wrap), interpolate_in_stops(stops), group(group) {}
    constexpr AnimatedControl(const char *key, float LightingValues::*field, float wrap = 0,
                              bool stops = false, ControlGroup group = ControlGroup::Light)
        : key(key), light_field(field), angle_wrap_period(wrap), interpolate_in_stops(stops), group(group) {}
    constexpr AnimatedControl(const char *key, float SceneView::*field) : key(key), view_field(field) {}

    float read(const Compositor *compositor) const {
        if (view_field)
            return compositor->view.*view_field;
        if (light_field)
            return compositor->lighting.*light_field;
        return compositor->*field;
    }
    void write(Compositor *compositor, float value) const {
        if (view_field)
            compositor->view.*view_field = scene_view_coordinate(value);
        else if (light_field)
            compositor->lighting.*light_field = value;
        else
            compositor->*field = value;
    }
};
constexpr AnimatedControl animated_controls[] = {
    {"camera_x", &SceneView::x},
    {"camera_y", &SceneView::y},
    {"spotlight_enabled", &LightingValues::spotlight_amount, 0, false, ControlGroup::Light},
    {"light_rays", &LightingValues::rays_amount, 0, false, ControlGroup::Light},
    {"light_ray_detail", &LightingValues::rays_detail, 0, false, ControlGroup::Light},
    {"light_ray_width", &LightingValues::ray_width, 0, false, ControlGroup::Light},
    {"leaf_time_offset", &LightingValues::leaf_time_offset, 0, false, ControlGroup::Light},
    {"ray_time_offset", &LightingValues::ray_time_offset, 0, false, ControlGroup::Light},
    {"leaf_shadow_variation", &LightingValues::leaf_shadow_variation, 0, false, ControlGroup::Light},
    {"leaf_bottom_fade", &LightingValues::leaf_bottom_fade, 0, false, ControlGroup::Light},
    {"leaf_softness", &LightingValues::leaf_softness, 0, false, ControlGroup::Light},
    {"leaf_depth", &LightingValues::leaf_depth, 0, false, ControlGroup::Light},
    {"leaf_speed", &LightingValues::leaf_speed, 0, false, ControlGroup::Light},
    {"leaf_sway", &LightingValues::leaf_sway, 0, false, ControlGroup::Light},
    {"leaf_shimmer", &LightingValues::leaf_shimmer, 0, false, ControlGroup::Light},
    {"leaf_variation", &LightingValues::leaf_variation, 0, false, ControlGroup::Light},
    {"leaf_shadow_level", &LightingValues::leaf_shadow_level, 0, false, ControlGroup::Light},
    {"leaf_edge_amount", &LightingValues::leaf_edge_amount, 0, false, ControlGroup::Light},
    {"canopy_scale", &LightingValues::canopy_scale, 0, false, ControlGroup::Light},
    {"canopy_rotation", &LightingValues::canopy_rotation, 360, false, ControlGroup::Light},
    {"pattern_size", &LightingValues::pattern_size, 0, false, ControlGroup::Light},
    {"pattern_amount", &LightingValues::pattern_amount, 0, false, ControlGroup::Light},
    {"motion_drift", &LightingValues::motion_drift, 0, false, ControlGroup::Light},
    {"motion_opposing", &LightingValues::motion_opposing, 0, false, ControlGroup::Light},
    {"motion_fading", &LightingValues::motion_fading, 0, false, ControlGroup::Light},
    {"light_coverage", &LightingValues::light_coverage, 0, false, ControlGroup::Light},
    {"light_opacity", &LightingValues::light_opacity, 0, false, ControlGroup::Light},

    {"light_ray_movement", &LightingValues::ray_movement, 0, false, ControlGroup::Light},
    {"light_surface", &LightingValues::spotlight_surface, 0, false, ControlGroup::Light},
    {"spotlight_x", &LightingValues::spotlight_x, 0, false, ControlGroup::Light},
    {"spotlight_y", &LightingValues::spotlight_y, 0, false, ControlGroup::Light},
    {"spotlight_size", &LightingValues::spotlight_size, 0, false, ControlGroup::Light},
    {"spotlight_tilt", &LightingValues::spotlight_tilt, 0, false, ControlGroup::Light},
    {"spotlight_direction", &LightingValues::spotlight_direction, 360, false, ControlGroup::Light},
    {"spotlight_falloff", &LightingValues::spotlight_falloff, 0, false, ControlGroup::Light},
    {"spotlight_softness", &LightingValues::spotlight_softness, 0, false, ControlGroup::Light},
    {"spotlight_brightness", &LightingValues::spotlight_brightness, 0, false, ControlGroup::Light},
    {"spotlight_darkness", &LightingValues::spotlight_darkness, 0, false, ControlGroup::Light},
    {"subject_depth", &Compositor::subject_depth, 0, false, ControlGroup::Scene},
    {"shadow_opacity", &Compositor::shadow_amount, 0, false, ControlGroup::Shadow},
    {"shadow_source_color", &Compositor::shadow_source_color, 0, false, ControlGroup::Shadow},
    {"shadow_source_saturation", &Compositor::shadow_source_saturation, 0, false, ControlGroup::Shadow},
    {"shadow_size", &Compositor::shadow_size, 0, false, ControlGroup::Shadow},
    {"shadow_softness", &Compositor::shadow_softness, 0, false, ControlGroup::Shadow},
    {"shadow_distance", &Compositor::shadow_distance, 0, false, ControlGroup::Shadow},
    {"shadow_angle", &Compositor::shadow_angle, 360, false, ControlGroup::Shadow},
    {"rim_source_color", &Compositor::rim_source_color, 0, false, ControlGroup::Rim},
    {"rim_source_saturation", &Compositor::rim_source_saturation, 0, false, ControlGroup::Rim},
    {"rim_size", &Compositor::rim_size, 0, false, ControlGroup::Rim},
    {"rim_brightness", &Compositor::rim_brightness, 0, false, ControlGroup::Rim},
    {"rim_contrast", &Compositor::rim_contrast, 0, false, ControlGroup::Rim},
    {"rim_angle", &Compositor::rim_angle, 360, false, ControlGroup::Rim},
    {"rim_opacity", &Compositor::rim_opacity, 0, false, ControlGroup::Rim},
    {"subject_exposure", &Compositor::subject_exposure_gain, 0, true, ControlGroup::Scene},
    {"background_exposure", &Compositor::background_exposure_gain, 0, true, ControlGroup::Scene},
    {"exposure", &Compositor::exposure_gain, 0, true, ControlGroup::Scene},
    {"radius", &Compositor::radius, 0, false, ControlGroup::Screen},
    {"threshold", &Compositor::threshold, 0, false, ControlGroup::Screen},
    {"screen_intensity", &Compositor::screen_intensity, 0, false, ControlGroup::Screen},
    {"screen_opacity", &Compositor::screen_opacity, 0, false, ControlGroup::Screen},
    {"screen_contrast", &Compositor::screen_contrast, 0, false, ControlGroup::Screen},
    {"brightness", &Compositor::brightness, 0, false, ControlGroup::Scene},
    {"contrast", &Compositor::contrast, 0, false, ControlGroup::Scene},
    {"saturation", &Compositor::saturation, 0, false, ControlGroup::Scene},
    {"auto_blend", &Compositor::color_match_strength, 0, false, ControlGroup::Scene},
    {"light_strength", &Compositor::reactive_strength, 0, false, ControlGroup::Reactive},
    {"flare_size", &LightingValues::lightwash_size, 0, false, ControlGroup::Light},
    {"flare_intensity", &LightingValues::lightwash_intensity, 0, false, ControlGroup::Light},
    {"flare_opacity", &LightingValues::lightwash_opacity, 0, false, ControlGroup::Light},
    {"flare_angle", &LightingValues::lightwash_angle, 6.28318530718f, false, ControlGroup::Light},
};
bool animated_setting(const std::string &name) {
    for (const auto &control : animated_controls)
        if (name == control.key)
            return true;
    return name == "leaf_detail" || name == "leaf_density" || name == "leaf_seed" ||
           name == "canopy_scale" || name == "canopy_rotation" || name == "rays" ||
           name == "ray_detail" || name == "ray_width" || name == "ray_movement" ||
           name == "surface_lighting" ||
           name == "contrast_adjust" || name == "saturation_adjust" || name == "rim_color" ||
           name == "color_filter" || name == "flare_color" || name == "spotlight_color" ||
           name == "spotlight_light_color" || name == "rim_enabled" || name == "shadow_enabled" ||
           name == "lightwash_enabled";
}
} // namespace

Animation animation_between(const Compositor *a, const Compositor *b) {
    Animation result;
    result.light = a->lighting.light_type == b->lighting.light_type &&
                   a->lighting.light_pattern == b->lighting.light_pattern &&
                   a->lighting.lightwash_type == b->lighting.lightwash_type &&
                   (a->lighting.light_pattern != 1 || same_canopy(a, b));
    result.interpolate_rim = a->rim_enabled && b->rim_enabled && a->rim_type == b->rim_type &&
                             a->rim_blend == b->rim_blend && a->rim_follow_light == b->rim_follow_light &&
                             a->rim_ignore_borders == b->rim_ignore_borders;
    result.interpolate_rim = result.interpolate_rim && (a->rim_follow_light != 2 || result.light);
    result.interpolate_shadow =
        a->shadow_amount > 0 && b->shadow_amount > 0 && a->shadow_follow == b->shadow_follow;
    const std::string reactive_a = snapshot_reactive_source_id(a);
    const std::string reactive_b = snapshot_reactive_source_id(b);
    result.interpolate_reactive =
        reactive_a == reactive_b && a->reactive_background == b->reactive_background &&
        a->exposure_background == b->exposure_background && a->bounded_reactive == b->bounded_reactive;
    const bool same_color_source = reactive_a == reactive_b;
    if (!same_color_source) {
        result.interpolate_rim &= a->rim_source_color == 0 && b->rim_source_color == 0;
        result.interpolate_shadow &= a->shadow_source_color == 0 && b->shadow_source_color == 0;
    }
    result.interpolate_screen = a->screen_mode == b->screen_mode && a->screen_mode != 0;
    for (const auto &control : animated_controls) {
        float start = control.read(a);
        float end = control.read(b);
        if (control.field == &Compositor::rim_opacity) {
            if (!a->rim_enabled)
                start = 0;
            if (!b->rim_enabled)
                end = 0;
        }
        result.values.push_back({start, end});
    }
    result.colors[0].set(a->rim_color, b->rim_color);
    result.colors[1].set(a->color_filter, b->color_filter);
    result.colors[2].set(a->lighting.lightwash_color, b->lighting.lightwash_color);
    result.colors[3].set(a->lighting.spotlight_color, b->lighting.spotlight_color);
    result.colors[4].set(a->lighting.spotlight_light_color, b->lighting.spotlight_light_color);
    result.colors[5].set(a->lighting.leaf_shadow_color, b->lighting.leaf_shadow_color);
    result.colors[6].set(a->lighting.leaf_tint, b->lighting.leaf_tint);
    result.rim = a->rim_enabled || b->rim_enabled;
    result.layers = a->wants_layers || b->wants_layers;
    return result;
}
void animate(Compositor *f, const Animation &animation, float t) {
    size_t index = 0;
    for (const auto &control : animated_controls) {
        const auto endpoints = animation.values[index++];
        switch (control.group) {
        case ControlGroup::Light:
            if (!animation.light)
                continue;
            break;
        case ControlGroup::Rim:
            if (!animation.interpolate_rim)
                continue;
            break;
        case ControlGroup::Shadow:
            if (!animation.interpolate_shadow)
                continue;
            break;
        case ControlGroup::Reactive:
            if (!animation.interpolate_reactive)
                continue;
            break;
        case ControlGroup::Screen:
            if (!animation.interpolate_screen)
                continue;
            break;
        case ControlGroup::Scene:
            break;
        }
        float a = endpoints.first, b = endpoints.second;
        if (control.interpolate_in_stops) {
            a = std::log2(a);
            b = std::log2(b);
        }
        const float delta =
            control.angle_wrap_period ? std::remainder(b - a, control.angle_wrap_period) : b - a;
        // Angles can overshoot, other values stay between their endpoints.
        float value = a + delta * (control.angle_wrap_period ? t : std::clamp(t, 0.f, 1.f));
        if (control.angle_wrap_period)
            value = std::remainder(value, control.angle_wrap_period);
        control.write(f, control.interpolate_in_stops ? std::exp2(value) : value);
    }
    vec4 *colors[] = {&f->rim_color,
                      &f->color_filter,
                      &f->lighting.lightwash_color,
                      &f->lighting.spotlight_color,
                      &f->lighting.spotlight_light_color,
                      &f->lighting.leaf_shadow_color,
                      &f->lighting.leaf_tint};
    for (int i = 0; i < 7; ++i)
        if ((i != 0 || animation.interpolate_rim) && (animation.light || i < 2))
            *colors[i] = animation.colors[i].at(std::clamp(t, 0.f, 1.f));
    if (animation.interpolate_rim)
        f->rim_enabled = animation.rim;
    f->wants_layers = animation.layers;
    f->processed = false;
}
bool equal_settings(obs_data_t *a, obs_data_t *b, bool continuous) {
    if (!a || !b)
        return false;
    auto values = [continuous](obs_data_t *settings, bool &simple) {
        std::map<std::string, std::string> result;
        for (auto *item = obs_data_first(settings); item; obs_data_item_next(&item)) {
            const std::string name = obs_data_item_get_name(item);
            // Ignore keys used only for settings migration.
            if (name == "flare_amount" || name == "lightwash_amount_curve" ||
                name == "lightwash_split_controls" || name == "spotlight_shadow_split" ||
                name == "follow_controls_migrated" || name == "follow_brightness_amount" ||
                name == "rim_follow_source")
                continue;
            // Scene-item IDs can differ, the bridge checks subject roles separately.
            if (name.size() > 8 && name.compare(0, 8, "subject_") == 0 &&
                (name.find_first_not_of("0123456789", 8) == std::string::npos ||
                 (name.compare(0, 13, "subject_item_") == 0 &&
                  obs_data_item_gettype(item) == OBS_DATA_BOOLEAN)))
                continue;
            if (continuous && (animated_setting(name) || name == "screen_mode"))
                continue;
            std::ostringstream value;
            value << std::setprecision(17);
            auto type = obs_data_item_gettype(item);
            value << type << ":";
            if (type == OBS_DATA_STRING)
                value << obs_data_item_get_string(item);
            else if (type == OBS_DATA_BOOLEAN)
                value << obs_data_item_get_bool(item);
            else if (type == OBS_DATA_NUMBER)
                value << obs_data_item_get_double(item);
            else
                simple = false;
            result[obs_data_item_get_name(item)] = value.str();
        }
        return result;
    };
    bool simple = true;
    auto x = values(a, simple), y = values(b, simple);
    return simple && x == y;
}
} // namespace glowbox::move
