#include "effects/atmosphere_settings.hpp"
#include "effects/atmosphere_settings_internal.hpp"
#include "bounded_setting.hpp"
#include "properties_ui.hpp"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <string>

namespace glowbox {
namespace {
using namespace atmosphere_detail;
std::atomic<AtmosphereBurstTriggerFn> burst_trigger_hook{nullptr};
std::atomic<AtmosphereImageStatusFn> image_status_hook{nullptr};

struct ParticlePropertiesContext {
    obs_source_t *source = nullptr;
    obs_data_t *settings = nullptr;
    int last_mode = -1;
    int last_shape = -1;
};

void release_particle_properties(void *data) {
    auto *context = static_cast<ParticlePropertiesContext *>(data);
    if (context->source) obs_source_release(context->source);
    obs_data_release(context->settings);
    delete context;
}

struct PropertyUpdater {
    obs_properties_t *props = nullptr;
    bool changed = false;

    void set_visible(const char *key, bool visible) {
        auto *prop = obs_properties_get(props, key);
        if (prop && obs_property_visible(prop) != visible) {
            obs_property_set_visible(prop, visible);
            changed = true;
        }
    }

    void set_enabled(const char *key, bool enabled) {
        auto *prop = obs_properties_get(props, key);
        if (prop && obs_property_enabled(prop) != enabled) {
            obs_property_set_enabled(prop, enabled);
            changed = true;
        }
    }

    void set_description(const char *key, const char *description) {
        auto *prop = obs_properties_get(props, key);
        if (!prop) return;
        const char *current = obs_property_description(prop);
        if (!current || std::strcmp(current, description) != 0) {
            obs_property_set_description(prop, description);
            changed = true;
        }
    }

    void set_float_limits(const char *key, double min_val, double max_val, double step_val) {
        auto *prop = obs_properties_get(props, key);
        if (!prop) return;
        if (obs_property_float_min(prop) != min_val ||
            obs_property_float_max(prop) != max_val ||
            obs_property_float_step(prop) != step_val) {
            obs_property_float_set_limits(prop, min_val, max_val, step_val);
            changed = true;
        }
    }
};

struct ControlState {
    int mode = 0;
    int shape = 0;
    int path_shape = 0;
    int motion = -1;
    int path_motion = -1;
    int image_source = 0;
    int depth_place = 4;
    bool dust = false;
    bool custom = false;
    bool image = false;
    bool artwork = false;
    bool custom_image = false;
    bool rain = false;
    bool snow = false;
    bool rain_path = false;
    bool snow_path = false;
    bool fleck = false;
    bool updraft = false;
    bool tumble_path = false;
    bool ash = false;
    bool cooling = false;
    bool original_motion = true;
    bool flake = false;
    bool firefly_motion = false;
    bool can_blink = false;
    bool blink = false;
    bool blinks = false;
    bool custom_fall = false;
    bool custom_rise = false;
    bool custom_directional = false;
    bool has_emission = false;
    bool has_cast_light = false;
    bool has_splashes = false;
    bool has_bounce = false;
    bool has_turbulence = false;
    bool spawn_area = true;
    bool has_area_spawns = false;
    bool one_shot = false;
    bool at_subject_plane = false;
};

ControlState read_control_state(obs_data_t *settings) {
    ControlState st;
    st.mode = infer_particle_mode(settings);
    st.shape = int(std::clamp(obs_data_get_int(settings, "shape"), 0LL, static_cast<long long>(ParticleShape::Fleck)));
    st.fleck = st.shape == int(ParticleShape::Fleck);
    st.path_shape = st.fleck ? int(ParticleShape::Grain) : preset_motion_shape(st.mode, st.shape);
    st.dust = st.mode == 0;
    st.custom = st.mode == int(ParticleMode::CustomImage) || st.mode == int(ParticleMode::Custom);
    st.image = is_custom_image_shape(st.shape);
    st.artwork = st.custom && st.image;
    st.custom_image = st.image && !obs_data_get_int(settings, "symbol_style");
    st.rain = st.shape == int(ParticleShape::Rain);
    st.snow = st.shape == int(ParticleShape::Snow);
    st.rain_path = st.path_shape == int(ParticleShape::Rain);
    st.snow_path = st.path_shape == int(ParticleShape::Snow);
    st.motion = int(obs_data_get_int(settings, "motion_choice"));
    st.original_motion = st.motion == -1;
    st.updraft = st.original_motion ? obs_data_get_bool(settings, "heat_updraft") : st.motion == 5;
    st.tumble_path = st.updraft && !(st.fleck && (st.rain_path || st.snow_path));
    st.ash = obs_data_get_bool(settings, "cool_to_ash");
    st.cooling = obs_data_get_bool(settings, "cool_glow");
    st.flake = st.path_shape == int(ParticleShape::Flake) && st.original_motion && !st.updraft;
    const bool wandering = st.motion == 4 || (st.original_motion && uses_firefly_motion(st.path_shape));
    st.firefly_motion = wandering && !st.updraft;
    st.blink = obs_data_has_user_value(settings, "blink_enabled")
        ? obs_data_get_bool(settings, "blink_enabled") : uses_firefly_motion(st.path_shape);
    obs_data_set_default_bool(settings, "blink_enabled", uses_firefly_motion(st.path_shape));
    st.can_blink = !st.updraft && !st.fleck;
    st.blinks = st.can_blink && st.blink && bounded_setting(settings, "blink_rhythm", 0, 3) > 0.f;
    set_fade_and_lift_defaults(settings);

    st.image_source = int(obs_data_get_int(settings, "custom_image_source"));
    st.path_motion = st.original_motion && is_custom_image_shape(st.path_shape)
        ? int(obs_data_get_int(settings, "custom_motion_style")) : st.motion;
    st.custom_fall = !st.updraft && (st.path_motion == 0 || st.path_motion == 1);
    st.custom_rise = !st.updraft && st.path_motion == 3;
    st.custom_directional = st.custom_fall || st.custom_rise;

    st.has_emission = bounded_setting(settings, "emission", 0, 4) > 0.f;
    st.has_cast_light = st.has_emission && bounded_setting(settings, "cast_light", 0, 4) > 0.f;
    st.has_splashes = bounded_setting(settings, "rain_splashes", 0, 1) > 0.f;
    st.has_bounce = !st.rain && bounded_setting(settings, "subject_bounce", 0, 1) > 0.f;
    st.has_turbulence = bounded_setting(settings, "turbulence", 0, 3) > 0.f;
    st.spawn_area = obs_data_get_int(settings, "area_mode") != int(ParticleAreaMode::ClipToBox);
    st.has_area_spawns = st.spawn_area && bounded_setting(settings, "area_concentration", 0, 1) > 0.f;
    st.one_shot = int(std::clamp(obs_data_get_int(settings, "playback_mode"), 0LL, 1LL)) == int(PlaybackMode::OneShotBurst);
    st.depth_place = int(std::clamp(obs_data_get_int(settings, "depth_placement"), 0LL, 8LL));
    st.at_subject_plane = st.depth_place == int(DepthPlacement::AtSubjectPlane);
    return st;
}

void update_shape_and_image_controls(PropertyUpdater &ui, ParticlePropertiesContext *context,
                                     obs_data_t *settings, const ControlState &st) {
    auto *shapes = obs_properties_get(ui.props, "shape");
    const int image_id = int(ParticleShape::CustomImage);
    const bool lists_image = obs_property_list_item_int(shapes, 0) == image_id;
    // Older named presets may already use Image. Keep that selection across a reopen.
    if (lists_image != (st.custom || st.image)) {
        if (lists_image)
            obs_property_list_item_remove(shapes, 0);
        else
            obs_property_list_insert_int(shapes, 0, "Image", image_id);
        ui.changed = true;
    }
    ui.set_visible("symbol_style", st.artwork);
    ui.set_visible("custom_image_source", st.artwork);
    ui.set_visible("custom_image_path", st.artwork && st.image_source == 0);
    ui.set_visible("custom_image_folder", st.artwork && st.image_source == 1);

    std::string image_error;
    if (st.artwork && context->source) {
        const auto get_error = image_status_hook.load(std::memory_order_acquire);
        const char *path = obs_data_get_string(settings, st.image_source == 0 ? "custom_image_path" : "custom_image_folder");
        if (get_error && *path)
            image_error = get_error(context->source);
    }
    ui.set_visible("custom_image_status", !image_error.empty());
    if (!image_error.empty())
        ui.set_description("custom_image_status", image_error.c_str());
}

void update_placement_and_motion_controls(PropertyUpdater &ui, obs_data_t *settings, const ControlState &st) {
    ui.set_visible("area_concentration", st.spawn_area);
    ui.set_visible("area_feather", st.spawn_area);
    ui.set_enabled("area_concentration", st.spawn_area);
    ui.set_enabled("area_feather", st.has_area_spawns);

    const bool show_depth_bounds = !follows_subject(st.depth_place);
    ui.set_visible("near_depth", show_depth_bounds);
    ui.set_visible("far_depth", show_depth_bounds);
    ui.set_enabled("near_depth", !st.at_subject_plane);
    ui.set_enabled("far_depth", !st.at_subject_plane);

    ui.set_visible("burst_duration", st.one_shot);
    ui.set_visible("trigger_burst", st.one_shot);
    ui.set_enabled("burst_duration", st.one_shot);
    ui.set_enabled("trigger_burst", st.one_shot);
    ui.set_visible("move_link_name", obs_data_get_int(settings, "move_morph_mode") == 2);

    ui.set_visible("snow_speed", (st.snow_path && st.original_motion && !st.updraft) || st.flake || st.custom_fall);
    ui.set_visible("rain_speed", st.rain_path && st.original_motion && !st.updraft);
    ui.set_visible("updraft_speed", st.updraft || st.custom_rise);
    ui.set_visible("lift_strength", st.tumble_path);
    ui.set_visible("wander", st.firefly_motion);
    ui.set_enabled("swirl_size", st.has_turbulence);
    ui.set_enabled("wander", st.has_turbulence);

    if (auto *picker = obs_properties_get(ui.props, "motion_choice")) {
        const char *path = "Drift";
        if (obs_data_get_bool(settings, "heat_updraft")) path = "Rise and Tumble";
        else if (uses_firefly_motion(st.path_shape)) path = "Wander";
        else if (is_custom_image_shape(st.path_shape)) {
            const char *paths[] = {"Fall", "Flutter Down", "Float", "Rise"};
            path = paths[std::clamp(obs_data_get_int(settings, "custom_motion_style"), 0LL, 3LL)];
        } else if (st.rain_path || st.snow_path) path = "Fall";
        else if (st.path_shape == int(ParticleShape::Flake)) path = "Flutter Down";
        const auto label = std::string("Preset (") + path + ")";
        if (label != obs_property_list_item_name(picker, 0)) {
            obs_property_list_item_remove(picker, 0);
            obs_property_list_insert_int(picker, 0, label.c_str(), -1);
            ui.changed = true;
        }
    }
}

void update_subject_and_lighting_controls(PropertyUpdater &ui, obs_data_t *settings, const ControlState &st) {
    ui.set_visible("subject_bounce", !st.rain);
    ui.set_visible("bounce_end", !st.rain);
    ui.set_enabled("bounce_end", !st.rain);
    ui.set_enabled("avoid_subject", true);

    ui.set_visible("rain_splashes", st.rain);
    ui.set_visible("splash_size", st.rain && st.has_splashes);
    ui.set_visible("impact_width", st.rain && st.has_splashes);
    ui.set_visible("splash_variation", st.rain && st.has_splashes);
    ui.set_enabled("splash_size", st.has_splashes);
    ui.set_enabled("impact_width", st.has_splashes);
    ui.set_enabled("splash_variation", st.has_splashes);
    ui.set_visible("rain", st.rain);

    ui.set_visible("pulse", !st.updraft && !st.blinks);
    ui.set_enabled("pulse", st.has_emission);
    ui.set_enabled("cast_light", st.has_emission);
    ui.set_visible("light_range", st.has_cast_light);
    ui.set_visible("cast_light_depth", st.has_cast_light);
    ui.set_enabled("light_range", st.has_cast_light);
    ui.set_enabled("cast_light_depth", st.has_cast_light);

    ui.set_visible("cool_glow", st.has_emission || st.cooling);
    ui.set_visible("end_color", st.ash);
    ui.set_visible("fade_timing", ((st.cooling || st.fleck) && st.has_emission) || st.ash);
    ui.set_enabled("blink_enabled", st.can_blink);
    ui.set_visible("blink_rhythm", st.blink && st.can_blink);
    // Older scenes use zero for steady particles. Keep it selectable until the rate changes.
    const bool zero_rate = obs_data_get_double(settings, "blink_rhythm") == 0.;
    ui.set_float_limits("blink_rhythm", zero_rate ? 0. : min_blink_rate, 3., zero_rate ? min_blink_rate : .05);

    ui.set_enabled("cool_glow", st.has_emission);
}

void update_dynamic_labels_and_limits(PropertyUpdater &ui, const ControlState &st) {
    ui.set_float_limits("size", st.custom_image ? 4.0 : .5, st.custom_image ? 72.0 : 12.0, st.custom_image ? .5 : .1);
    ui.set_description("size", st.custom_image ? "Image Size" : (st.rain ? "Drop Size" : (st.snow ? "Flake Size" : "Particle Size")));
    const bool directional = st.rain_path || st.snow_path || st.updraft || st.flake || st.custom_directional;
    ui.set_description("drift", st.dust ? "Air Drift" : (directional ? "Wind" : "Drift"));
    const bool rain_artwork = st.rain || (st.fleck && st.rain_path);
    ui.set_float_limits("drift", 0, rain_artwork ? 1600 : 100, 1);
    ui.set_description("direction", directional ? "Wind Direction" : "Direction");
}

bool update_mode_controls(obs_properties_t *properties, obs_property_t *, obs_data_t *settings) {
    auto *context = static_cast<ParticlePropertiesContext *>(obs_properties_get_param(properties));
    if (context->settings != settings) {
        obs_data_addref(settings);
        obs_data_release(context->settings);
        context->settings = settings;
    }
    const ControlState st = read_control_state(settings);
    PropertyUpdater ui{properties, false};
    update_shape_and_image_controls(ui, context, settings, st);
    update_placement_and_motion_controls(ui, settings, st);
    update_subject_and_lighting_controls(ui, settings, st);
    update_dynamic_labels_and_limits(ui, st);
    return ui.changed;
}

bool mode_changed(obs_properties_t *properties, obs_property_t *property, obs_data_t *settings) {
    const bool switched = sync_particle_mode_bank(settings);
    auto *context = static_cast<ParticlePropertiesContext *>(obs_properties_get_param(properties));
    const int target = infer_particle_mode(settings);
    const bool ui_mode_changed = context && context->last_mode != target;
    if (context) {
        context->last_mode = target;
        context->last_shape = int(obs_data_get_int(settings, "shape"));
    }
    auto *picker = obs_properties_get(properties, "mode");
    if (picker && obs_property_list_item_int(picker, obs_property_list_item_count(picker) - 1) != int(ParticleMode::Custom)) {
        auto *looks = obs_data_get_obj(settings, "particle_mode_looks");
        auto *custom = looks ? obs_data_get_obj(looks, "5") : nullptr;
        if (target == int(ParticleMode::Custom) || custom)
            obs_property_list_add_int(picker, "Custom (Saved)", int(ParticleMode::Custom));
        obs_data_release(custom);
        obs_data_release(looks);
    }
    if (switched && context && context->source)
        obs_source_update(context->source, settings);
    const bool ui_changed = update_mode_controls(properties, property, settings);
    return switched || ui_mode_changed || ui_changed;
}

bool depth_placement_changed(obs_properties_t *properties, obs_property_t *property, obs_data_t *settings) {
    if (!property || std::strcmp(obs_property_name(property), "depth_placement") != 0)
        return false;
    const int choice = int(std::clamp(obs_data_get_int(settings, "depth_placement"), 0LL, 8LL));
    auto *context = static_cast<ParticlePropertiesContext *>(obs_properties_get_param(properties));
    // Old projects can contain a fixed band whose previous label mentioned the subject.
    // Keep that band and identify it only when the current look actually uses it.
    if (choice >= 1 && choice <= 3) {
        const auto count = obs_property_list_item_count(property);
        bool listed = false;
        for (size_t i = 0; i < count; ++i) listed |= obs_property_list_item_int(property, i) == choice;
        if (!listed) obs_property_list_add_int(property, "Saved Scene Range", choice);
    } else {
        for (size_t i = obs_property_list_item_count(property); i > 0; --i) {
            const auto value = obs_property_list_item_int(property, i - 1);
            if (value >= 1 && value <= 3) obs_property_list_item_remove(property, i - 1);
        }
    }
    bool changed = false;
    if (choice <= 3) {
        float near_d = 0, far_d = 0;
        effective_depth_bounds(settings, near_d, far_d);
        if (choice != infer_depth_placement(near_d, far_d) ||
            obs_data_get_int(settings, "depth_placement") != choice) {
            apply_depth_placement(settings, choice);
            changed = true;
        }
    }
    changed |= update_mode_controls(properties, property, settings);
    if (changed && context && context->source)
        obs_source_update(context->source, settings);
    return changed;
}

bool depth_bounds_changed(obs_properties_t *properties, obs_property_t *property, obs_data_t *settings) {
    const int placement = int(obs_data_get_int(settings, "depth_placement"));
    if (follows_subject(placement) || placement == int(DepthPlacement::CustomRange))
        return false;
    const bool changed = sync_depth_placement_control(settings);
    return update_mode_controls(properties, property, settings) || changed;
}

bool custom_image_changed(obs_properties_t *properties, obs_property_t *property, obs_data_t *settings) {
    auto *context = static_cast<ParticlePropertiesContext *>(obs_properties_get_param(properties));
    if (context && context->source) obs_source_update(context->source, settings);
    return update_mode_controls(properties, property, settings);
}

bool shape_changed(obs_properties_t *properties, obs_property_t *property, obs_data_t *settings) {
    auto *context = static_cast<ParticlePropertiesContext *>(obs_properties_get_param(properties));
    if (context) context->last_shape = int(obs_data_get_int(settings, "shape"));
    return update_mode_controls(properties, property, settings);
}

bool trigger_burst_clicked(obs_properties_t *properties, obs_property_t *, void *) {
    auto *context = static_cast<ParticlePropertiesContext *>(obs_properties_get_param(properties));
    const auto hook = burst_trigger_hook.load(std::memory_order_acquire);
    if (context && context->source && hook)
        hook(context->source);
    return false;
}

struct ListChoice {
    const char *label;
    int value;
};

obs_property_t *add_int_list(obs_properties_t *group, const char *key, const char *label,
                             const ListChoice *items, size_t count, obs_property_modified_t cb = nullptr) {
    auto *list = obs_properties_add_list(group, key, label, OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
    for (size_t i = 0; i < count; ++i)
        obs_property_list_add_int(list, items[i].label, items[i].value);
    if (cb)
        obs_property_set_modified_callback(list, cb);
    return list;
}

template <size_t N>
obs_property_t *add_int_list(obs_properties_t *group, const char *key, const char *label,
                             const ListChoice (&items)[N], obs_property_modified_t cb = nullptr) {
    return add_int_list(group, key, label, items, N, cb);
}

obs_property_t *add_slider(obs_properties_t *group, const char *key, const char *label,
                           double lo, double hi, double step, const char *suffix = nullptr,
                           obs_property_modified_t cb = nullptr) {
    auto *prop = obs_properties_add_float_slider(group, key, label, lo, hi, step);
    if (suffix) obs_property_float_set_suffix(prop, suffix);
    if (cb) obs_property_set_modified_callback(prop, cb);
    return prop;
}

obs_property_t *add_check(obs_properties_t *group, const char *key, const char *label,
                          obs_property_modified_t cb = nullptr) {
    auto *prop = obs_properties_add_bool(group, key, label);
    if (cb) obs_property_set_modified_callback(prop, cb);
    return prop;
}

obs_properties_t *build_appearance_group() {
    auto *group = obs_properties_create();
    static constexpr ListChoice modes[] = {
        {"Dust", 0}, {"Rain", 2}, {"Snow", 3}, {"Fireflies", 1},
        {"Embers", 4}, {"Hearts", 6}, {"Stars", 7}, {"Custom", int(ParticleMode::CustomImage)},
    };
    add_int_list(group, "mode", "Preset", modes, mode_changed);

    static constexpr ListChoice shapes[] = {
        {"Image", 8}, {"Heart", 6}, {"Star", 7}, {"Soft Dot", 0}, {"Glow Dot", 3},
        {"Dust Grain", 1}, {"Petal", 2}, {"Cinder", int(ParticleShape::Fleck)},
        {"Rain Streak", 4}, {"Snow Clump", 5},
    };
    add_int_list(group, "shape", "Shape", shapes, shape_changed);

    static constexpr ListChoice image_sources[] = {
        {"Image File", int(CustomImageSource::SingleImage)},
        {"Image Folder", int(CustomImageSource::EmoteFolder)},
    };
    add_int_list(group, "custom_image_source", "Image Source", image_sources, custom_image_changed);

    auto *img_path = obs_properties_add_path(group, "custom_image_path", "Image File", OBS_PATH_FILE,
                                             "Images (*.png *.webp *.jpg *.jpeg *.bmp *.tga);;All Files (*.*)",
                                             nullptr);
    obs_property_set_modified_callback(img_path, custom_image_changed);

    auto *img_folder = obs_properties_add_path(group, "custom_image_folder", "Image Folder",
                                               OBS_PATH_DIRECTORY, nullptr, nullptr);
    obs_property_set_modified_callback(img_folder, custom_image_changed);

    obs_properties_add_text(group, "custom_image_status", "", OBS_TEXT_INFO);
    static constexpr ListChoice symbol_styles[] = {
        {"Original Colors", 0}, {"Tinted Glow (Hearts and Stars)", 1},
    };
    add_int_list(group, "symbol_style", "Image Finish", symbol_styles, update_mode_controls);

    obs_properties_add_int_slider(group, "density", "Particle Count", 0, max_particles, 1);
    add_slider(group, "size", "Particle Size", .5, 12, .1, " px");
    add_slider(group, "opacity", "Overall Opacity", 0, 1, .01);
    obs_properties_add_color(group, "color", "Tint");
    add_slider(group, "size_variation", "Size Variation", 0, 1, .01);
    // Do not attach a rebuild callback here, OBS flashes the whole panel mid-drag.
    add_slider(group, "body", "Fill Opacity", 0, 1, .01);
    static constexpr ListChoice blends[] = {
        {"Normal", int(ParticleBlend::Normal)},
        {"Screen", int(ParticleBlend::Screen)},
        {"Overlay", int(ParticleBlend::Overlay)},
    };
    add_int_list(group, "material_blend", "Blend", blends);
    add_slider(group, "emission", "Glow Strength", 0, 4, .01, nullptr, update_mode_controls);
    return group;
}

obs_properties_t *build_lifecycle_group() {
    auto *group = obs_properties_create();
    add_check(group, "blink_enabled", "Blink", update_mode_controls);
    add_slider(group, "blink_rhythm", "Blink Rate", min_blink_rate, 3, .05, "x", update_mode_controls);
    add_slider(group, "pulse", "Glow Pulse", 0, 1, .01);
    add_check(group, "cool_to_ash", "Fade Fill to Color", update_mode_controls);
    obs_properties_add_color(group, "end_color", "End Color");
    add_check(group, "cool_glow", "Fade Glow", update_mode_controls);
    add_slider(group, "fade_timing", "Fade Timing", 32, 92, 1, "% of life");
    return group;
}

obs_properties_t *build_placement_group() {
    auto *group = obs_properties_create();
    static constexpr ListChoice area_modes[] = {
        {"Start in Source Box", int(ParticleAreaMode::SpawnArea)},
        {"Clip to Source Box", int(ParticleAreaMode::ClipToBox)},
    };
    add_int_list(group, "area_mode", "Area Behavior", area_modes, update_mode_controls);
    add_slider(group, "area_concentration", "Spawn Amount", 0, 1, .01, nullptr, update_mode_controls);
    add_slider(group, "area_feather", "Fade Distance", 0, 1, .01);

    static constexpr ListChoice depth_modes[] = {
        {"Full Scene", 0},
        {"Behind Subject", int(DepthPlacement::FollowBehind)},
        {"Around Subject", int(DepthPlacement::FollowAround)},
        {"At Subject Plane", int(DepthPlacement::AtSubjectPlane)},
        {"In Front of Subject", int(DepthPlacement::FollowInFront)},
        {"Custom Range", 4},
    };
    add_int_list(group, "depth_placement", "Depth Placement", depth_modes, depth_placement_changed);
    add_slider(group, "near_depth", "Depth From", 0, 1, .01, nullptr, depth_bounds_changed);
    add_slider(group, "far_depth", "Depth To", 0, 1, .01, nullptr, depth_bounds_changed);
    add_slider(group, "depth_scale", "Size by Depth", 0, 3, .05, "x");
    add_slider(group, "softness", "Depth Blur", 0, 4, .05);
    add_check(group, "show_depth_guide", "Show Depth Guide");
    return group;
}

obs_properties_t *build_movement_group() {
    auto *group = obs_properties_create();
    static constexpr ListChoice motions[] = {
        {"Preset Motion", -1},
        {"Float", int(CustomMotionStyle::FloatSpawn)},
        {"Fall", int(CustomMotionStyle::RainDown)},
        {"Flutter Down", int(CustomMotionStyle::FallDrift)},
        {"Rise", int(CustomMotionStyle::Rise)},
        {"Wander", 4},
        {"Rise and Tumble", 5},
    };
    add_int_list(group, "motion_choice", "Motion", motions, update_mode_controls);
    add_slider(group, "speed", "Time Scale", 0, 2, .01, "x");
    add_slider(group, "rain_speed", "Fall Speed", 0, 1600, 10, " px/s");
    // Keep the saved key shared by Snow and Custom flakes so mode banks and Move retain it.
    add_slider(group, "snow_speed", "Fall Speed", 0, 500, 1, " px/s");
    add_slider(group, "updraft_speed", "Rise Speed", 0, 400, 1, " px/s");
    add_slider(group, "lift_strength", "Lift Strength", 0, 100, 1, "%");
    add_slider(group, "drift", "Drift", 0, 100, 1, " px/s");
    add_slider(group, "direction", "Direction", -180, 180, 1, " deg");
    add_slider(group, "turbulence", "Turbulence", 0, 3, .01, nullptr, update_mode_controls);
    add_slider(group, "swirl_size", "Swirl Scale", .25, 4, .05);
    add_slider(group, "wander", "Wander Amount", 0, 2, .05);
    return group;
}

obs_properties_t *build_subject_group() {
    auto *group = obs_properties_create();
    add_slider(group, "avoid_subject", "Spawn Away from Subject", 0, 1, .01);
    // Do not attach a rebuild callback here, OBS flashes the whole panel mid-drag.
    add_slider(group, "subject_bounce", "Subject Bounce", 0, 1, .01);
    static constexpr ListChoice bounce_ends[] = {
        {"Fade Out", int(BounceEnd::FadeOut)},
        {"Fall Off Screen", int(BounceEnd::FallOffScreen)},
    };
    add_int_list(group, "bounce_end", "After Bounce", bounce_ends);
    add_slider(group, "subject_knock", "Push with Subject Movement", 0, 2, .05);
    add_slider(group, "rain_splashes", "Subject Splashes", 0, 1, .01, nullptr, update_mode_controls);
    add_slider(group, "splash_size", "Splash Size", .5, 12, .1, " px");
    add_slider(group, "impact_width", "Splash Spread", 0, 32, .5, " px");
    add_slider(group, "splash_variation", "Splash Variation", 0, 1, .01);
    return group;
}

obs_properties_t *build_lighting_group() {
    auto *group = obs_properties_create();
    add_slider(group, "light_response", "Receive Scene Light", 0, 2, .01);
    add_slider(group, "shadow_darkening", "Shadow Darkening", 0, 1, .01);
    add_slider(group, "cast_light", "Cast Light on Scene", 0, 4, .01, nullptr, update_mode_controls);
    add_slider(group, "light_range", "Light Range", 20, 400, 1, " px");
    static constexpr ListChoice cast_depths[] = {
        {"Soft 3D", int(CastLightDepth::Soft3D)},
        {"2D / All Planes", int(CastLightDepth::AllPlanes2D)},
    };
    add_int_list(group, "cast_light_depth", "Cast Light Depth", cast_depths);
    return group;
}

obs_properties_t *build_rain_group() {
    auto *group = obs_properties_create();
    add_slider(group, "rain_length", "Streak Length", 0, 100, 1);
    add_slider(group, "rain_shape_variation", "Streak Variation", 0, 1, .01);
    add_slider(group, "rain_shimmer", "Light Shimmer", 0, 2, .01);
    add_slider(group, "rain_sheen", "Scene Sheen", 0, 1, .01);
    return group;
}

obs_properties_t *build_playback_group() {
    auto *group = obs_properties_create();
    static constexpr ListChoice playback_modes[] = {
        {"Continuous", int(PlaybackMode::Continuous)},
        {"Burst When Shown", int(PlaybackMode::OneShotBurst)},
    };
    add_int_list(group, "playback_mode", "Mode", playback_modes, update_mode_controls);
    add_slider(group, "burst_duration", "Burst Duration", .5, 10, .1, " s");
    obs_properties_add_button2(group, "trigger_burst", "Play Burst", trigger_burst_clicked, nullptr);
    obs_properties_add_int(group, "seed", "Random Seed", 0, 1000000, 1);

    static constexpr ListChoice morph_modes[] = {
        {"Auto Morph", 0}, {"Cross-Fade Only", 1}, {"Custom Link Name", 2},
    };
    add_int_list(group, "move_morph_mode", "Move Transition Pairing", morph_modes, update_mode_controls);
    obs_properties_add_text(group, "move_link_name", "Link Name", OBS_TEXT_DEFAULT);
    return group;
}
} // namespace

void set_atmosphere_ui_hooks(AtmosphereBurstTriggerFn trigger_fn, AtmosphereImageStatusFn status_fn) {
    burst_trigger_hook.store(trigger_fn, std::memory_order_release);
    image_status_hook.store(status_fn, std::memory_order_release);
}

obs_properties_t *particle_properties(obs_source_t *source) {
    auto *context = new ParticlePropertiesContext{};
    auto *settings = source ? obs_source_get_settings(source) : obs_data_create();
    if (source) {
        context->source = obs_source_get_ref(source);
        sync_particle_mode_bank(settings);
        const auto values = read_particle_settings(settings);
        context->last_mode = values.mode;
        context->last_shape = int(obs_data_get_int(settings, "shape"));
        obs_data_set_default_double(settings, "near_depth", values.near_depth);
        obs_data_set_default_double(settings, "far_depth", values.far_depth);
        if (!obs_data_has_user_value(settings, "depth_placement"))
            sync_depth_placement_control(settings);
    } else {
        particle_defaults(settings);
    }

    auto *p = obs_properties_create();
    obs_properties_set_param(p, context, release_particle_properties);
    auto *connection = obs_properties_add_group(p, "scene_connection", "Scene Connection", OBS_GROUP_NORMAL,
                                                obs_properties_create());
    obs_property_set_visible(connection, false);

    obs_properties_add_group(p, "appearance", "Appearance", OBS_GROUP_NORMAL, build_appearance_group());
    obs_properties_add_group(p, "movement", "Movement", OBS_GROUP_NORMAL, build_movement_group());
    obs_properties_add_group(p, "placement", "Placement", OBS_GROUP_NORMAL, build_placement_group());
    obs_properties_add_group(p, "subject_interaction", "Subject Interaction", OBS_GROUP_NORMAL, build_subject_group());
    obs_properties_add_group(p, "lifecycle", "Over Time", OBS_GROUP_NORMAL, build_lifecycle_group());
    obs_properties_add_group(p, "lighting", "Lighting", OBS_GROUP_NORMAL, build_lighting_group());
    obs_properties_add_group(p, "rain", "Rain Finish", OBS_GROUP_NORMAL, build_rain_group());
    obs_properties_add_group(p, "playback", "Playback", OBS_GROUP_NORMAL, build_playback_group());

    static constexpr struct { const char *key, *help; } help[] = {
        {"mode", "Each preset remembers your edits when you switch away."},
        {"custom_image_folder", "Glowbox loads up to 13 readable images from the folder, in filename order."},
        {"symbol_style", "Tinted Glow uses the outline of your image to give it the soft edges and halo of Hearts and Stars. Original Colors keeps the artwork's colors."},
        {"density", "For better performance, try fewer particles or a smaller Particle Size."},
        {"emission", "Lights up the particle itself and feeds Compositor glow. Use Fill Opacity for the solid shape and Cast Light on Scene to light nearby surfaces."},
        {"fade_timing", "The point in a particle's life when its fill reaches End Color or its glow finishes fading."},
        {"rain_sheen", "Colors drops with the scene around them. Requires Fill Opacity above 0."},
        {"cast_light", "Needs Glow Strength above 0. Lights the background and any selected Subject. Adds a lighting pass while active."},
        {"cast_light_depth", "Soft 3D weakens light with distance in depth. All Planes lights the Subject and background equally at any depth."},
        {"motion_choice", "Wander gives any shape the drift of Hearts and Stars. Rise and Tumble starts at the lower edge of the source box."},
        {"direction", "0 points right, 90 points down, and -90 points up."},
        {"near_depth", "For both ends of the range, 0 is at the camera and 1 is at the background. Either end can come first."},
        {"show_depth_guide", "Orange is in front of the Subject, green is at its depth, and violet is behind. The guide clears on load and hides during a Move morph."},
        {"area_concentration", "At 0, particles can start anywhere in the scene. At 1, every particle starts inside the source box."},
        {"area_feather", "How far particles born inside the box can travel past its edge before fading."},
        {"subject_bounce", "Only particles at the selected Subject's depth can bounce. Choose At Subject Plane to let all particles bounce."},
        {"impact_width", "Spreads splashes inward from the Subject's outline. At 0, splashes stay on the edge."},
        {"burst_duration", "How long new particles spawn. Time Scale changes how fast this timer runs. After spawning stops, existing particles finish their lives."},
        {"trigger_burst", "For a hotkey, bind Trigger Glowbox Atmosphere Burst in OBS Settings."},
        {"move_morph_mode", "Auto Morph pairs the top eligible Atmosphere source in each scene. Only one pair morphs. Matching Link Names take priority. Cross-Fade Only skips morphing for this source."},
    };
    for (const auto &entry : help)
        obs_property_set_long_description(obs_properties_get(p, entry.key), entry.help);

    update_mode_controls(p, nullptr, settings);
    obs_data_release(settings);
    add_glowbox_footer(p);
    return p;
}
} // namespace glowbox
