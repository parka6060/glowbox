#include "bounded_setting.hpp"
#include "plugin_registration.hpp"
#include "sources/source_policy.hpp"
#include <algorithm>
#include <cmath>
#include <cstring>
#include "properties_ui.hpp"
#include <atomic>

namespace glowbox {
static constexpr const char *source_controls_id = "glowbox_source_controls_filter";
static std::atomic<unsigned> source_controls_instance_count{0};
struct SourceControlsFilter {
    obs_source_t *source;
};
static const char *source_controls_name(void *) {
    return "Glowbox Source Controls";
}
static float source_saturation(obs_data_t *settings) {
    if (!obs_data_has_user_value(settings, "source_saturation_adjust") &&
        obs_data_has_user_value(settings, "source_saturation"))
        return bounded_setting(settings, "source_saturation", 0.f, 2.f);
    return 1.f + bounded_setting(settings, "source_saturation_adjust", -1.f, 1.f);
}
static void *source_controls_create(obs_data_t *settings, obs_source_t *source) {
    if (!obs_data_has_user_value(settings, "source_saturation_adjust") &&
        obs_data_has_user_value(settings, "source_saturation"))
        obs_data_set_double(settings, "source_saturation_adjust", source_saturation(settings) - 1.f);
    // Migrate both the original spill toggle and the later amount-only UI.
    if (!obs_data_has_user_value(settings, "receive_light_enabled")) {
        const double amount = obs_data_has_user_value(settings, "receive_light")
                                  ? obs_data_get_double(settings, "receive_light")
                              : obs_data_get_bool(settings, "allow_light_spill") ? 1
                                                                                 : 0;
        obs_data_set_bool(settings, "receive_light_enabled", amount > 0);
        obs_data_set_double(settings, "receive_light", amount > 0 ? amount : 1);
    }
    auto *filter = new SourceControlsFilter{source};
    source_controls_instance_count.fetch_add(1, std::memory_order_relaxed);
    return filter;
}
static void source_controls_destroy(void *data) {
    source_controls_instance_count.fetch_sub(1, std::memory_order_relaxed);
    delete static_cast<SourceControlsFilter *>(data);
}
static void source_controls_render(void *data, gs_effect_t *) {
    obs_source_skip_video_filter(static_cast<SourceControlsFilter *>(data)->source);
}
static void source_controls_defaults(obs_data_t *settings) {
    // Default to protection, disabling this filter follows the scene.
    obs_data_set_default_int(settings, "source_treatment", 0);
    // Saved adjustments apply only when their enable key is set.
    for (auto *key : {"adjust_color", "adjust_match", "adjust_reactive"})
        obs_data_set_default_bool(settings, key, false);
    obs_data_set_default_double(settings, "produce_effects", 1);
    obs_data_set_default_double(settings, "receive_effects", 1);
    obs_data_set_default_double(settings, "receive_spotlight", 1);
    obs_data_set_default_double(settings, "receive_rays", 1);
    obs_data_set_default_double(settings, "source_match", 1);
    obs_data_set_default_bool(settings, "source_correction", false);
    obs_data_set_default_double(settings, "source_exposure", 0);
    obs_data_set_default_double(settings, "source_saturation_adjust", 0);
    obs_data_set_default_int(settings, "source_tint", 0xffffff);
    obs_data_set_default_bool(settings, "source_reactive_enabled", false);
    obs_data_set_default_double(settings, "source_reactive", 1);
    obs_data_set_default_bool(settings, "allow_light_spill", false);
    obs_data_set_default_bool(settings, "receive_light_enabled", false);
    obs_data_set_default_double(settings, "receive_light", 1);
}
static bool treatment_changed(obs_properties_t *properties, obs_property_t *, obs_data_t *settings) {
    const int treatment = int(obs_data_get_int(settings, "source_treatment"));
    const bool selected = treatment == 1;
    const bool follow = treatment == 2;
    const bool excluded = !selected && !follow;
    const auto show = [&](const char *key, bool visible) {
        if (auto *prop = obs_properties_get(properties, key)) {
            obs_property_set_visible(prop, visible);
            obs_property_set_enabled(prop, visible);
        }
    };
    show("screen_effects", follow);
    show("produce_effects", follow);
    show("receive_effects", follow);
    show("color_adjustment", !excluded);
    show("matching", !excluded);
    show("lighting", !excluded);
    show("receive_spotlight", follow);
    show("receive_rays", follow);
    show("adjust_match", follow);
    show("adjust_color", follow);
    show("source_correction", selected);
    show("adjust_reactive", follow);
    show("source_reactive_enabled", selected);
    show("source_match", selected || (follow && obs_data_get_bool(settings, "adjust_match")));
    const bool correction = (selected && obs_data_get_bool(settings, "source_correction")) ||
                            (follow && obs_data_get_bool(settings, "adjust_color"));
    for (const char *key : {"source_exposure", "source_saturation_adjust", "source_tint"})
        show(key, correction);
    show("source_reactive", (selected && obs_data_get_bool(settings, "source_reactive_enabled")) ||
                                (follow && obs_data_get_bool(settings, "adjust_reactive")));
    show("receive_light_enabled", excluded);
    show("receive_light", excluded && obs_data_get_bool(settings, "receive_light_enabled"));
    return true;
}
static obs_properties_t *source_controls_properties(void *data) {
    auto *properties = obs_properties_create();
    auto *treatment = obs_properties_add_list(properties, "source_treatment", "Mode",
                                              OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
    obs_property_list_add_int(treatment, "Exclude from Glowbox", 0);
    obs_property_list_add_int(treatment, "Customize Glowbox Effects", 2);
    obs_property_list_add_int(treatment, "Exclude from Glowbox + Color Tweaks", 1);
    obs_property_set_modified_callback(treatment, treatment_changed);
    obs_property_set_long_description(treatment,
        "New filters exclude the source, useful for chat or alerts. Customize keeps normal particle layering. Color Tweaks lets an excluded source use color adjustments, Color Match and optional reactive light.");
    auto *screen = obs_properties_create();
    auto *produce = obs_properties_add_float_slider(
        screen, "produce_effects", "Send to Screen Effects", 0, 1, .01);
    obs_property_set_long_description(produce,
        "Send controls how much this source contributes to the scene effect. Receive controls how much of the result covers this source.");
    obs_properties_add_float_slider(screen, "receive_effects", "Receive Screen Effects", 0, 1, .01);
    obs_properties_add_group(properties, "screen_effects", "Screen Effects", OBS_GROUP_NORMAL, screen);
    auto *color = obs_properties_create();
    obs_properties_add_group(properties, "color_adjustment", "Source Color", OBS_GROUP_NORMAL, color);
    auto *color_override = obs_properties_add_bool(color, "adjust_color", "Adjust Source Color");
    obs_property_set_modified_callback(color_override, treatment_changed);
    auto *correction =
        obs_properties_add_bool(color, "source_correction", "Adjust Source Color");
    obs_property_set_modified_callback(correction, treatment_changed);
    obs_properties_add_float_slider(color, "source_exposure", "Exposure", -3, 3, .01);
    exposure_units(properties, "source_exposure");
    obs_properties_add_float_slider(color, "source_saturation_adjust", "Saturation", -1, 1, .01);
    obs_properties_add_color(color, "source_tint", "Tint");
    auto *matching = obs_properties_create();
    obs_properties_add_group(properties, "matching", "Color Match", OBS_GROUP_NORMAL, matching);
    auto *match_override = obs_properties_add_bool(matching, "adjust_match", "Custom Color Match");
    obs_property_set_modified_callback(match_override, treatment_changed);
    obs_property_set_long_description(match_override,
        "Off follows Compositor's Color Match. On sets a separate amount for this source.");
    auto *match = obs_properties_add_float_slider(matching, "source_match", "Color Match Amount", 0, 1, .01);
    obs_property_set_long_description(match,
        "Choose the reference under Match From in Compositor.");
    auto *lighting = obs_properties_create();
    obs_properties_add_float_slider(lighting, "receive_spotlight", "Glowbox Light", 0, 1, .01);
    auto *rays = obs_properties_add_float_slider(lighting, "receive_rays", "Light Rays", 0, 1, .01);
    obs_property_set_long_description(rays,
        "A selected Subject always stays in front of rays, even at full strength.");
    obs_properties_add_group(properties, "lighting", "Lighting", OBS_GROUP_NORMAL, lighting);
    auto *reactive_override =
        obs_properties_add_bool(lighting, "adjust_reactive", "Custom Reactive Light");
    obs_property_set_modified_callback(reactive_override, treatment_changed);
    obs_property_set_long_description(reactive_override,
        "Off follows Compositor's Reactive Lighting. On sets a separate amount for this source.");
    auto *reactive = obs_properties_add_bool(lighting, "source_reactive_enabled", "Add Reactive Light");
    obs_property_set_modified_callback(reactive, treatment_changed);
    obs_property_set_long_description(reactive,
        "Adds colored light from the source chosen under React To in Compositor.");
    obs_properties_add_float_slider(lighting, "source_reactive", "Reactive Light Amount", 0, 1, .01);
    // OBS groups span the form, so a child label cannot shift the toggle or slider.
    auto *controls = obs_properties_create();
    auto *toggle = obs_properties_add_group(properties, "receive_light_enabled", "Allow Glow Spill",
                                            OBS_GROUP_CHECKABLE, controls);
    obs_property_set_modified_callback(toggle, treatment_changed);
    obs_property_set_long_description(toggle,
        "Allows nearby highlights to spill over the edges of this excluded source.");
    obs_properties_add_float_slider(controls, "receive_light", "Glow Spill Amount", 0, 1, .01);
    auto *settings = data ? obs_source_get_settings(static_cast<SourceControlsFilter *>(data)->source)
                          : obs_data_create();
    if (!data)
        source_controls_defaults(settings);
    treatment_changed(properties, nullptr, settings);
    obs_data_release(settings);
    add_glowbox_footer(properties);
    return properties;
}
void register_source_controls_filter() {
    obs_source_info info = {};
    info.id = source_controls_id;
    info.type = OBS_SOURCE_TYPE_FILTER;
    info.output_flags = OBS_SOURCE_VIDEO;
    info.get_name = source_controls_name;
    info.create = source_controls_create;
    info.destroy = source_controls_destroy;
    info.get_defaults = source_controls_defaults;
    info.get_properties = source_controls_properties;
    info.video_render = source_controls_render;
    obs_register_source(&info);
}
struct MarkerPolicy {
    bool found = false, plain_protection = false;
    float receive = 1, color_match = 1;
    SourcePolicy custom;
    bool custom_found = false;
    bool follow_found = false;
    float produce_effects = 1, receive_effects = 1, receive_spotlight = 1, receive_rays = 1;
    SourcePolicy adjusted;
};
static void read_color_adjustment(obs_data_t *settings, SourcePolicy &policy) {
    policy.exposure = std::exp2(bounded_setting(settings, "source_exposure", -3.f, 3.f));
    policy.saturation = source_saturation(settings);
    const auto tint = (uint32_t)obs_data_get_int(settings, "source_tint");
    policy.tint = vec4{(tint & 255) / 255.f, ((tint >> 8) & 255) / 255.f, ((tint >> 16) & 255) / 255.f, 1};
}
static void read_marker(obs_source_t *, obs_source_t *filter, void *data) {
    if (!obs_source_enabled(filter) || strcmp(obs_source_get_unversioned_id(filter), source_controls_id) != 0)
        return;
    auto &policy = *static_cast<MarkerPolicy *>(data);
    auto *settings = obs_source_get_settings(filter);
    if (obs_data_get_int(settings, "source_treatment") == 2) {
        if (!policy.follow_found) {
            if (obs_data_get_bool(settings, "adjust_color")) {
                read_color_adjustment(settings, policy.adjusted);
            }
            if (obs_data_get_bool(settings, "adjust_match"))
                policy.adjusted.match_override = bounded_setting(settings, "source_match", 0.f, 1.f);
            if (obs_data_get_bool(settings, "adjust_reactive"))
                policy.adjusted.reactive_override = bounded_setting(settings, "source_reactive", 0.f, 1.f);
        }
        policy.follow_found = true;
        policy.produce_effects =
            std::min(policy.produce_effects, bounded_setting(settings, "produce_effects", 0.f, 1.f));
        policy.receive_effects =
            std::min(policy.receive_effects, bounded_setting(settings, "receive_effects", 0.f, 1.f));
        policy.receive_spotlight =
            std::min(policy.receive_spotlight, bounded_setting(settings, "receive_spotlight", 0.f, 1.f));
        policy.receive_rays =
            std::min(policy.receive_rays, bounded_setting(settings, "receive_rays", 0.f, 1.f));
        obs_data_release(settings);
        return;
    }
    const bool selected_effects = obs_data_get_int(settings, "source_treatment") == 1;
    if (selected_effects && !policy.custom_found) {
        policy.custom_found = true;
        if (obs_data_get_bool(settings, "source_correction")) {
            read_color_adjustment(settings, policy.custom);
        }
        if (obs_data_get_bool(settings, "source_reactive_enabled"))
            policy.custom.reactive = bounded_setting(settings, "source_reactive", 0.f, 1.f);
    }
    if (selected_effects)
        policy.color_match =
            std::min(policy.color_match, bounded_setting(settings, "source_match", 0.f, 1.f));
    else
        policy.plain_protection = true;
    float receive = obs_data_has_user_value(settings, "receive_light")
                        ? (float)obs_data_get_double(settings, "receive_light")
                    : obs_data_get_bool(settings, "allow_light_spill") ? 1.f
                                                                       : 0.f;
    if (obs_data_has_user_value(settings, "receive_light_enabled") &&
        !obs_data_get_bool(settings, "receive_light_enabled"))
        receive = 0;
    if (selected_effects)
        receive = 0; // selected effects don't receive screen spill
    obs_data_release(settings);
    policy.found = true;
    policy.receive = std::min(policy.receive, std::clamp(receive, 0.f, 1.f));
}
SourcePolicy source_policy(obs_source_t *source) {
    MarkerPolicy policy;
    if (source && source_controls_instance_count.load(std::memory_order_relaxed) != 0)
        obs_source_enum_filters(source, read_marker, &policy);
    // exclusion overrides selected effects, repeated filters use the lowest
    // spill and match amounts.
    SourcePolicy result = policy.plain_protection ? SourcePolicy{} : policy.custom;
    result.receive = policy.found ? policy.receive : -1.f;
    result.color_match = policy.found && !policy.plain_protection ? policy.color_match : 0.f;
    if (policy.follow_found && !policy.found) {
        result = policy.adjusted;
        result.produce_effects = policy.produce_effects;
        result.receive_effects = policy.receive_effects;
        result.receive_spotlight = policy.receive_spotlight;
        result.receive_rays = policy.receive_rays;
    }
    return result;
}
bool source_has_controls(obs_source_t *source) {
    if (!source || source_controls_instance_count.load(std::memory_order_relaxed) == 0)
        return false;
    bool found = false;
    obs_source_enum_filters(source, [](obs_source_t *, obs_source_t *filter, void *data) {
        if (obs_source_enabled(filter) &&
            strcmp(obs_source_get_unversioned_id(filter), source_controls_id) == 0)
            *static_cast<bool *>(data) = true;
    }, &found);
    return found;
}
static bool is_atmosphere_source(obs_source_t *source) {
    return source && strcmp(obs_source_get_unversioned_id(source), "glowbox_atmosphere") == 0;
}
static bool group_has_atmosphere(obs_source_t *source) {
    if (is_atmosphere_source(source))
        return true;
    auto *group = obs_group_from_source(source);
    if (!group)
        return false;
    bool found = false;
    obs_scene_enum_items(group, [](obs_scene_t *, obs_sceneitem_t *child, void *data) {
        if (sceneitem_visible_or_hiding(child) && group_has_atmosphere(obs_sceneitem_get_source(child)))
            *static_cast<bool *>(data) = true;
        return !*static_cast<bool *>(data);
    }, &found);
    return found;
}
static void apply_policy_features(SceneFeatures &f, const SourcePolicy &p, bool allow_exclusions) {
    if (allow_exclusions)
        f.exclusions |= p.receive >= 0;
    f.screen |= p.produce_effects != 1 || p.receive_effects != 1;
    f.reactive |= p.reactive > 0 || p.reactive_override > 0;
    f.reactive_overrides |= p.reactive_override >= 0;
    f.light |= p.receive_spotlight != 1;
    f.rays |= p.receive_rays != 1;
    f.treatment |= has_source_treatment(p);
}
struct GroupFeatureContext {
    SceneFeatures *features;
    std::string group_name;
    SourcePolicy parent_policy;
    const PolicyOverrides *overrides = nullptr;
};
static SourcePolicy effective_policy(obs_source_t *source, const PolicyOverrides *overrides) {
    if (overrides) {
        auto it = overrides->find(source);
        if (it != overrides->end())
            return it->second;
    }
    return source_policy(source);
}
static bool collect_group_features(obs_scene_t *, obs_sceneitem_t *item, void *opaque) {
    if (!sceneitem_visible_or_hiding(item))
        return true;
    auto &ctx = *static_cast<GroupFeatureContext *>(opaque);
    obs_source_t *source = obs_sceneitem_get_source(item);
    if (is_atmosphere_source(source)) {
        const auto p = compose_atmosphere_policy(effective_policy(source, ctx.overrides), ctx.parent_policy);
        apply_policy_features(*ctx.features, p, false);
        return true;
    }
    if (source_has_controls(source)) {
        const char *child_name = obs_source_get_name(source);
        ctx.features->group_child_controls.emplace_back(
            ctx.group_name, child_name && *child_name ? child_name : "unknown");
    }
    if (obs_sceneitem_is_group(item)) {
        const char *nested_name = obs_source_get_name(source);
        GroupFeatureContext nested{
            ctx.features,
            nested_name && *nested_name ? nested_name : ctx.group_name,
            compose_atmosphere_policy(effective_policy(source, ctx.overrides), ctx.parent_policy),
            ctx.overrides,
        };
        obs_scene_enum_items(obs_sceneitem_group_get_scene(item), collect_group_features, &nested);
    }
    return true;
}
struct SceneFeatureContext {
    SceneFeatures *features;
    const PolicyOverrides *overrides = nullptr;
};
static bool collect_scene_features(obs_scene_t *, obs_sceneitem_t *item, void *opaque) {
    if (!sceneitem_visible_or_hiding(item))
        return true;
    auto &ctx = *static_cast<SceneFeatureContext *>(opaque);
    obs_source_t *source = obs_sceneitem_get_source(item);
    const auto p = effective_policy(source, ctx.overrides);
    apply_policy_features(*ctx.features, p, !is_atmosphere_source(source));
    if (obs_sceneitem_is_group(item)) {
        const char *group_name = obs_source_get_name(source);
        GroupFeatureContext nested{ctx.features, group_name && *group_name ? group_name : "Group", p, ctx.overrides};
        obs_scene_enum_items(obs_sceneitem_group_get_scene(item), collect_group_features, &nested);
    }
    return true;
}
// One traversal per composition. Keep this snapshot local to a render so
// property edits and shared-source changes never wait for a cache invalidation.
SceneFeatures scene_features(obs_scene_t *scene, const PolicyOverrides *overrides) {
    SceneFeatures result;
    if (scene && (source_controls_instance_count.load(std::memory_order_relaxed) || (overrides && !overrides->empty()))) {
        SceneFeatureContext ctx{&result, overrides};
        obs_scene_enum_items(scene, collect_scene_features, &ctx);
    }
    return result;
}
struct GroupQueryContext {
    bool found = false;
    SourcePolicy parent_policy;
    bool reactive_only = false;
};
static bool find_grouped_atmosphere_query(obs_scene_t *, obs_sceneitem_t *item, void *data) {
    if (!sceneitem_visible_or_hiding(item))
        return true;
    auto &ctx = *static_cast<GroupQueryContext *>(data);
    obs_source_t *source = obs_sceneitem_get_source(item);
    if (is_atmosphere_source(source)) {
        const auto p = compose_atmosphere_policy(source_policy(source), ctx.parent_policy);
        if (ctx.reactive_only ? (p.reactive > 0 || p.reactive_override > 0) : has_source_treatment(p))
            ctx.found = true;
    } else if (!ctx.found && obs_sceneitem_is_group(item) && group_has_atmosphere(source)) {
        GroupQueryContext nested{false, compose_atmosphere_policy(source_policy(source), ctx.parent_policy),
                                 ctx.reactive_only};
        obs_scene_enum_items(obs_sceneitem_group_get_scene(item), find_grouped_atmosphere_query, &nested);
        ctx.found |= nested.found;
    }
    return !ctx.found;
}
static bool find_source_treatment(obs_scene_t *, obs_sceneitem_t *item, void *data) {
    if (!sceneitem_visible_or_hiding(item))
        return true;
    obs_source_t *source = obs_sceneitem_get_source(item);
    const auto p = source_policy(source);
    if (has_source_treatment(p))
        *static_cast<bool *>(data) = true;
    if (!*static_cast<bool *>(data) && obs_sceneitem_is_group(item) && group_has_atmosphere(source)) {
        GroupQueryContext nested{false, p, false};
        obs_scene_enum_items(obs_sceneitem_group_get_scene(item), find_grouped_atmosphere_query, &nested);
        *static_cast<bool *>(data) = nested.found;
    }
    return true;
}
bool scene_has_source_treatment(obs_scene_t *scene) {
    bool found = false;
    if (scene && source_controls_instance_count.load(std::memory_order_relaxed))
        obs_scene_enum_items(scene, find_source_treatment, &found);
    return found;
}
static bool find_source_reactive(obs_scene_t *, obs_sceneitem_t *item, void *data) {
    if (!sceneitem_visible_or_hiding(item))
        return true;
    obs_source_t *source = obs_sceneitem_get_source(item);
    const auto policy = source_policy(source);
    if (policy.reactive > 0 || policy.reactive_override > 0)
        *static_cast<bool *>(data) = true;
    if (!*static_cast<bool *>(data) && obs_sceneitem_is_group(item) && group_has_atmosphere(source)) {
        GroupQueryContext nested{false, policy, true};
        obs_scene_enum_items(obs_sceneitem_group_get_scene(item), find_grouped_atmosphere_query, &nested);
        *static_cast<bool *>(data) = nested.found;
    }
    return true;
}
bool scene_has_source_reactive(obs_scene_t *scene) {
    bool found = false;
    if (scene && source_controls_instance_count.load(std::memory_order_relaxed))
        obs_scene_enum_items(scene, find_source_reactive, &found);
    return found;
}
static bool is_metadata_light_impl(obs_source_t *source, unsigned depth) {
    if (!source || obs_source_removed(source) || depth >= 16)
        return false;
    const char *id = obs_source_get_unversioned_id(source);
    if (id && !strcmp(id, "glowbox_light_source"))
        return true;
    auto *group = obs_group_from_source(source);
    if (!group)
        return false;
    struct GroupLightSearch {
        unsigned depth;
        bool has_light = false;
        bool has_non_light_video = false;
    } search{depth + 1};
    obs_scene_enum_items(
        group,
        [](obs_scene_t *, obs_sceneitem_t *item, void *data) {
            if (!sceneitem_visible_or_hiding(item))
                return true;
            auto &s = *static_cast<GroupLightSearch *>(data);
            auto *child = obs_sceneitem_get_source(item);
            if (!child || !(obs_source_get_output_flags(child) & OBS_SOURCE_VIDEO))
                return true;
            if (is_metadata_light_impl(child, s.depth))
                s.has_light = true;
            else
                s.has_non_light_video = true;
            return !s.has_non_light_video;
        },
        &search);
    return search.has_light && !search.has_non_light_video;
}
bool source_is_metadata_light(obs_source_t *source) {
    return is_metadata_light_impl(source, 0);
}
SourceProtection source_protection(obs_source_t *source) {
    return source_protection(source_policy(source));
}
} // namespace glowbox
