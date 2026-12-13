#include "bounded_setting.hpp"
#include "compositor/compositor.hpp"
#include "compositor/shader_preparation.hpp"
#include "properties_ui.hpp"

#include <cstring>

namespace glowbox {
struct CompositorProperties {
    Compositor *compositor = nullptr;
    obs_source_t *source = nullptr;
};

static CompositorProperties *properties_state(obs_properties_t *p) {
    return p ? static_cast<CompositorProperties *>(obs_properties_get_param(p)) : nullptr;
}

static Compositor *properties_compositor(obs_properties_t *p) {
    auto *state = properties_state(p);
    return state ? state->compositor : nullptr;
}

static obs_source_t *properties_source(obs_properties_t *p) {
    auto *state = properties_state(p);
    return state ? state->source : nullptr;
}

static std::string escape_ui_text(const std::string &text) {
    std::string out;
    out.reserve(text.size());
    for (char c : text) {
        if (c == '&')
            out += "&amp;";
        else if (c == '<')
            out += "&lt;";
        else if (c == '>')
            out += "&gt;";
        else if (c == '\r' || c == '\n')
            out.push_back(' ');
        else
            out.push_back(c);
    }
    return out;
}

static std::string subject_unavailable(obs_source_t *filter) {
    auto *parent = filter ? obs_filter_get_parent(filter) : nullptr;
    auto *scene = parent ? obs_scene_from_source(parent) : nullptr;
    if (!scene)
        return "Add Glowbox to a scene to choose Subject items.";
    if (effective_filter_target(filter) != parent) {
        std::vector<std::string> blockers = preceding_video_filter_names(parent, filter);
        if (!blockers.empty()) {
            std::string joined;
            for (size_t i = 0; i < blockers.size(); ++i) {
                if (i)
                    joined += ", ";
                joined += blockers[i];
            }
            return "Move Glowbox above active filters (" + escape_ui_text(joined) + ") to use Subject controls.";
        }
        return "Move Glowbox above active filters to use Subject controls.";
    }
    const gs_color_space preferred[] = {GS_CS_SRGB};
    if (obs_source_get_color_space(parent, 1, preferred) != GS_CS_SRGB)
        return "Glowbox currently supports SDR scenes only.";
    obs_video_info video = {};
    if (obs_get_video_info(&video) && (obs_source_get_base_width(parent) != video.base_width ||
                                       obs_source_get_base_height(parent) != video.base_height))
        return "Subject effects need a scene matching the OBS canvas size.";
    return {};
}
static bool scene_light_available(obs_properties_t *p) {

    auto *filter = properties_source(p);
    return filter && scene_light_present(obs_scene_from_source(obs_filter_get_parent(filter)));
}
static bool rim_direction_changed(obs_properties_t *p, obs_property_t *, obs_data_t *s) {
    auto *toggle=obs_properties_get(p,"rim_follow_light");
    auto *angle=obs_properties_get(p,"rim_angle");
    if(!toggle || !angle)return false;
    const bool visible=obs_property_visible(toggle);
    const int style=(int)obs_data_get_int(s,"rim_type");
    const int light=(int)obs_data_get_int(s,"rim_follow_light");
    const bool available=(style==0 || style==2);
    const bool following=available && ((light==1 && property_source_available(s,"light_source")) ||
        (light==2 && scene_light_available(p)));
    auto *status = obs_properties_get(p, "rim_link_status");
    obs_property_set_description(status, following
        ? (light == 2 ? "Linked to Glowbox Light. Spotlight also supplies its transition color." : "Direction follows the reactive source.")
        : "Linked source unavailable. Using the saved manual angle and color.");
    obs_property_set_visible(status, visible && available && light != 0);
    obs_property_set_enabled(toggle,available);
    obs_property_set_visible(angle,visible && !following);
    return true;
}

static bool shadow_direction_changed(obs_properties_t *p, obs_property_t *, obs_data_t *s) {
    auto *shadow_toggle = obs_properties_get(p, "shadow_enabled");
    const bool shadow_visible = shadow_toggle && obs_data_get_bool(s, "shadow_enabled") &&
                                obs_property_enabled(shadow_toggle);
    const bool linked = obs_data_get_int(s, "shadow_follow") != 0;
    const bool manual = !linked || !scene_light_available(p);
    auto *status = obs_properties_get(p, "shadow_link_status");
    obs_property_set_description(status, manual
        ? "Glowbox Light unavailable. Using the saved manual shadow."
        : "Linked to Glowbox Light. Subject Separation controls projection and size.");
    obs_property_set_visible(status, shadow_visible && linked);
    for (const char *key : {"shadow_size", "shadow_distance", "shadow_angle"}) {
        auto *control = obs_properties_get(p, key);
        if (control) {
            obs_property_set_enabled(control, manual);
            obs_property_set_visible(control, shadow_visible && manual);
        }
    }
    return true;
}
static bool update_source_color_controls(obs_properties_t *p, obs_property_t *, obs_data_t *s) {
    const bool has_light = property_source_available(s, "light_source");
    auto *rim_toggle = obs_properties_get(p, "rim_enabled");
    const bool rim_visible = rim_toggle && obs_data_get_bool(s, "rim_enabled") &&
                             obs_property_enabled(rim_toggle);
    const bool has_rim_src_color = bounded_setting(s, "rim_source_color", 0.f, 1.f) > 0.f;
    auto *shadow_toggle = obs_properties_get(p, "shadow_enabled");
    const bool shadow_visible = shadow_toggle && obs_data_get_bool(s, "shadow_enabled") &&
                                obs_property_enabled(shadow_toggle);
    const bool has_shadow_src_color = bounded_setting(s, "shadow_source_color", 0.f, 1.f) > 0.f;
    bool changed = false;
    const auto show = [&](const char *key, bool visible) {
        if (auto *prop = obs_properties_get(p, key)) {
            if (obs_property_visible(prop) != visible) {
                obs_property_set_visible(prop, visible);
                changed = true;
            }
        }
    };
    show("rim_source_color", rim_visible && has_light);
    show("rim_source_saturation", rim_visible && has_light && has_rim_src_color);
    show("shadow_source_color", shadow_visible && has_light);
    show("shadow_source_saturation", shadow_visible && has_light && has_shadow_src_color);
    return changed;
}
static bool effect_enabled_changed(obs_properties_t *p, obs_property_t *toggle, obs_data_t *settings) {
    auto *controls = obs_property_group_content(toggle);
    const bool visible = obs_data_get_bool(settings, obs_property_name(toggle)) &&
                         obs_property_enabled(toggle);
    for (auto *item = obs_properties_first(controls); item; obs_property_next(&item))
        obs_property_set_visible(item, visible);
    if (!strcmp(obs_property_name(toggle), "rim_enabled") ||
        !strcmp(obs_property_name(toggle), "spotlight_enabled"))
        rim_direction_changed(p, nullptr, settings);
    shadow_direction_changed(p, nullptr, settings);
    update_source_color_controls(p, nullptr, settings);
    return true;
}
static bool update_subject_summary(obs_properties_t *p, obs_property_t *, obs_data_t *settings) {
    auto *group = obs_properties_get(p, "subjects");
    auto *items = group ? obs_property_group_content(group) : p;
    int count = 0;
    std::string names;
    for (auto *item = obs_properties_first(items); item; obs_property_next(&item)) {
        const char *key = obs_property_name(item);
        if (obs_property_get_type(item) == OBS_PROPERTY_BOOL && strncmp(key, "subject_", 8) == 0 &&
            obs_data_get_bool(settings, key)) {
            if (count < 2) {
                if (count)
                    names += ", ";
                names += obs_property_description(item);
            }
            ++count;
        }
    }
    std::string label = count ? std::to_string(count) + " selected: " + names +
                                    (count > 2 ? " and " + std::to_string(count - 2) + " more" : "")
                              : "No subject selected. All items are background.";
    obs_property_set_description(obs_properties_get(items, "subject_summary"), label.c_str());
    auto *filter = properties_source(p);
    auto *parent = filter ? obs_filter_get_parent(filter) : nullptr;
    auto *scene = parent ? obs_scene_from_source(parent) : nullptr;
    const std::string structural_reason = subject_unavailable(filter);
    auto *f = properties_compositor(p);
    std::string runtime_status = f ? escape_ui_text(snapshot_runtime_status(f)) : std::string();
    const gs_color_space preferred[] = {GS_CS_SRGB};
    const bool shader_failed = !f || f->support_failed ||
        (!f->effect && !f->support_pending && shader_preparation_state() == ShaderPreparation::Failed) ||
        f->native_init_failure_logged;
    const bool scene_excluded = parent && source_protection(parent) != SourceProtection::None;
    const bool hdr_scene = parent && obs_source_get_color_space(parent, 1, preferred) != GS_CS_SRGB;
    const bool prior_filter = parent && effective_filter_target(filter) != parent;
    std::string status_text;
    if (shader_failed)
        status_text = !runtime_status.empty() ? runtime_status
            : "Glowbox Compositor shader failed to load. Check the OBS log for details.";
    else if (scene_excluded)
        status_text = "This scene is excluded from Glowbox via Source Controls.";
    else if (hdr_scene)
        status_text = "Glowbox currently supports SDR scenes only.";
    else if (prior_filter)
        status_text = (!runtime_status.empty() && runtime_status.find("Move Glowbox above active filters") != std::string::npos)
            ? runtime_status : structural_reason;
    else if (scene && !structural_reason.empty())
        status_text = structural_reason;
    else if (!runtime_status.empty())
        status_text = runtime_status;
    else
        status_text = structural_reason;
    const bool blocked = !structural_reason.empty() || shader_failed || scene_excluded;
    auto *camera = obs_properties_get(p, "camera");
    if (camera) obs_property_set_enabled(camera, !blocked);
    auto *status = obs_properties_get(items, "layer_status");
    obs_property_set_description(status, status_text.empty() ? "" : status_text.c_str());
    obs_property_set_visible(status, !status_text.empty());
    const bool selected = count > 0 && !blocked;
    const bool background_receives = obs_data_get_bool(settings, "light_background") ||
        (obs_data_get_bool(settings, "follow_brightness") && obs_data_get_bool(settings, "exposure_background"));
    const bool background_active = selected || (!blocked && background_receives);
    obs_property_set_enabled(obs_properties_get(p, "subject_exposure"), selected);
    obs_property_set_enabled(obs_properties_get(p, "background_exposure"), background_active);
    obs_property_set_visible(obs_properties_get(p, "subject_exposure"), selected);
    obs_property_set_visible(obs_properties_get(p, "background_exposure"), background_active);
    obs_property_set_visible(obs_properties_get(p, "subject_balance"), selected || background_active);
    const char *light_id = obs_data_get_string(settings, "light_source");
    const bool source_selected = light_id && *light_id != '\0';
    const bool has_light = property_source_available(settings, "light_source");
    obs_source_t *reactive_src = source_selected ? acquire_source_reference(light_id) : nullptr;
    const bool reactive_usable = reactive_src && !obs_source_removed(reactive_src) &&
        source_reference_is_safe(reactive_src, filter) &&
        obs_source_get_color_space(reactive_src, 1, preferred) == GS_CS_SRGB;
    const bool reactive_unsafe_or_hdr = reactive_src && !obs_source_removed(reactive_src) && !reactive_usable;
    obs_source_release(reactive_src);
    obs_property_set_visible(obs_properties_get(p, "reactive_color"), has_light);
    obs_property_set_visible(obs_properties_get(p, "follow_brightness"), has_light);
    obs_property_set_visible(obs_properties_get(p, "reactive_smoothing"), has_light);
    obs_property_set_enabled(obs_properties_get(p, "follow_brightness"), has_light);
    obs_property_set_visible(obs_properties_get(p, "light_background"), has_light);
    auto *light_status = obs_properties_get(p, "light_status");
    obs_property_set_description(light_status, source_selected && !has_light
        ? "Source unavailable. Choose another source under React To."
        : reactive_unsafe_or_hdr
            ? "Selected source is recursive or HDR. Choose an SDR source."
            : "Select subject items or enable a background option to receive light.");
    obs_property_set_visible(light_status, (source_selected && (!has_light || reactive_unsafe_or_hdr)) ||
        (has_light && !blocked && !selected && !background_receives));
    auto *rim_toggle = obs_properties_get(p, "rim_enabled");
    obs_property_set_enabled(rim_toggle, selected);
    effect_enabled_changed(p, rim_toggle, settings);
    auto *shadow_toggle = obs_properties_get(p,"shadow_enabled");
    if (shadow_toggle) {
        obs_property_set_enabled(shadow_toggle, selected);
        effect_enabled_changed(p,shadow_toggle,settings);
    }
    return true;
}
static bool toggle_subject_selection(obs_properties_t *p, obs_property_t *button, void *) {
    auto *group = obs_properties_get(p, "subjects");
    auto *items = group ? obs_property_group_content(group) : p;
    bool show = !obs_property_visible(obs_properties_get(items, "subject_help"));
    if (auto *f = properties_compositor(p))
        f->subject_picker_open.store(show, std::memory_order_relaxed);
    for (auto *item = obs_properties_first(items); item; obs_property_next(&item)) {
        const char *key = obs_property_name(item);
        if ((obs_property_get_type(item) == OBS_PROPERTY_BOOL && strncmp(key, "subject_", 8) == 0) ||
            strcmp(key, "subject_help") == 0 || strcmp(key, "refresh_subjects") == 0)
            obs_property_set_visible(item, show);
    }
    obs_property_set_description(button, show ? "Done" : "Select Subject");
    return true;
}
static bool add_subject_item_property(obs_scene_t *, obs_sceneitem_t *item, void *data) {
    const char *id = obs_source_get_unversioned_id(obs_sceneitem_get_source(item));
    if (!strcmp(id, "glowbox_light_source") || !strcmp(id, "glowbox_atmosphere"))
        return true;
    auto key = subject_setting_key(item);
    std::string label = obs_source_get_name(obs_sceneitem_get_source(item));
    const std::string base = label;
    int occurrence = 1;
    auto *filter_properties = (obs_properties_t *)data;
    bool duplicate;
    do {
        duplicate = false;
        for (auto *existing = obs_properties_first(filter_properties); existing;
             obs_property_next(&existing)) {
            if (obs_property_get_type(existing) == OBS_PROPERTY_BOOL &&
                label == obs_property_description(existing)) {
                duplicate = true;
                label = base + " (" + std::to_string(++occurrence) + ")";
                break;
            }
        }
    } while (duplicate);
    auto *property = obs_properties_add_bool((obs_properties_t *)data, key.c_str(), label.c_str());
    obs_property_set_visible(property, false);
    obs_property_set_modified_callback(property, update_subject_summary);
    return true;
}
static bool refresh_subject_items(obs_properties_t *p, obs_property_t *, void *) {
    // The signal can destroy the active button handler synchronously.
    // Returning false prevents OBS from accessing that handler again.
    if (auto *source = properties_source(p))
        obs_source_update_properties(source);
    return false;
}

static std::string escape_button_label(const char *text) {
    std::string escaped;
    if (!text) return escaped;
    escaped.reserve(std::strlen(text));
    for (const char *p = text; *p; ++p) {
        if (*p == '&') escaped.push_back('&');
        escaped.push_back(*p);
    }
    return escaped;
}
static bool add_scene_light(obs_properties_t *p, obs_property_t *button, void *) {
    auto *filter = properties_source(p);
    auto *owner=filter?obs_filter_get_parent(filter):nullptr;
    auto *scene=obs_scene_from_source(owner);
    if (!scene || scene_light_present(scene)) return false;
    const std::string base=std::string(obs_source_get_name(owner))+" Light";
    std::string name=base;
    for (unsigned i=2;;++i) {
        auto *existing=obs_get_source_by_name(name.c_str());
        if (!existing) break;
        obs_source_release(existing);name=base+" "+std::to_string(i);
    }
    auto *light=obs_source_create("glowbox_light_source",name.c_str(),nullptr,nullptr);
    if (!light) return false;
    auto *item=obs_scene_add(scene,light);
    if (item) {
        obs_transform_info transform{};
        transform.alignment=OBS_ALIGN_CENTER;
        transform.pos.x=obs_source_get_width(owner)*.5f;
        transform.pos.y=obs_source_get_height(owner)*.5f;
        transform.scale.x=transform.scale.y=std::max(1.f,obs_source_get_height(owner)*.75f)/512.f;
        obs_sceneitem_set_info2(item,&transform);
        obs_sceneitem_select(item,true);
        const char *scene_name = obs_source_get_name(owner);
        const std::string added_label = scene_name && *scene_name
            ? "Light Added to '" + escape_button_label(scene_name) + "'. Edit It in Sources."
            : "Light Added. Edit It in Sources.";
        obs_property_set_description(button, added_label.c_str());
        obs_property_set_enabled(button,false);
    }
    obs_source_release(light);
    return item != nullptr;
}
static bool source_option(void *property, obs_source_t *source) {
    if (!source_has_reference_image(source)) return true;
    std::string id = std::string("uuid:") + obs_source_get_uuid(source);
    obs_property_list_add_string((obs_property_t *)property, obs_source_get_name(source), id.c_str());
    return true;
}
static bool reference_changed(obs_properties_t *properties, obs_property_t *, obs_data_t *settings) {
    auto *status = obs_properties_get(properties, "reference_status");
    const char *id = obs_data_get_string(settings, "reference_source");
    auto *source = *id ? acquire_source_reference(id) : nullptr;
    auto *filter = properties_source(properties);
    const gs_color_space preferred[] = {GS_CS_SRGB};
    const bool available = source_reference_is_safe(source, filter) && obs_source_get_width(source) &&
                           obs_source_get_height(source) &&
                           obs_source_get_color_space(source, 1, preferred) == GS_CS_SRGB;
    obs_source_release(source);
    obs_property_set_visible(status, *id && !available);
    return true;
}
static bool follow_brightness_changed(obs_properties_t *p, obs_property_t *, obs_data_t *s) {
    const bool enabled = obs_data_get_bool(s, "follow_brightness");
    for (const char *key : {"follow_darken", "follow_brighten", "exposure_background"})
        obs_property_set_visible(obs_properties_get(p, key), enabled);
    return update_subject_summary(p, nullptr, s);
}
static bool mode_changed(obs_properties_t *p, obs_property_t *, obs_data_t *s) {
    int mode = (int)obs_data_get_int(s, "screen_mode");
    obs_property_set_long_description(obs_properties_get(p, "screen_intensity"), mode == 1 || mode == 3
        ? "At zero intensity, a base look remains. Set Screen Effects Opacity to 0 to remove it." : nullptr);
    obs_property_set_visible(obs_properties_get(p, "screen_intensity"), mode != 0);
    obs_property_set_visible(obs_properties_get(p, "screen_opacity"), mode != 0);
    obs_property_set_visible(obs_properties_get(p, "radius"), mode >= 2);
    obs_property_set_visible(obs_properties_get(p, "threshold"), mode == 3);
    obs_property_set_visible(obs_properties_get(p, "screen_contrast"), mode == 2);
    return true;
}
obs_properties_t *filter_properties(void *data) {
    auto *f = (Compositor *)data;
    const unsigned saved_rim = f ? f->rim_ui_state.load(std::memory_order_relaxed) : 7u;
    const int saved_rim_blend = int(saved_rim & 31u);
    auto *p = obs_properties_create();
    auto *state = new CompositorProperties{
        f, (f && f->source) ? obs_source_get_ref(f->source) : nullptr};
    obs_properties_set_param(p, state, [](void *param) {
        auto *s = static_cast<CompositorProperties *>(param);
        if (s->compositor &&
            s->compositor->property_views.fetch_sub(1, std::memory_order_relaxed) == 1)
            s->compositor->subject_picker_open.store(false, std::memory_order_relaxed);
        obs_source_release(s->source);
        delete s;
    });
    if (f) {
        f->property_views.fetch_add(1, std::memory_order_relaxed);
        acknowledge_runtime_status(f);
    }
    auto *subject_properties = obs_properties_create();
    obs_properties_add_group(p, "subjects", "Scene Setup", OBS_GROUP_NORMAL, subject_properties);
    auto *parent = f ? obs_filter_get_parent(f->source) : nullptr;
    auto *scene = parent ? obs_scene_from_source(parent) : nullptr;
    obs_properties_add_text(subject_properties, "subject_summary",
                            "No subject selected. All items are background.", OBS_TEXT_INFO);
    if (scene)
        obs_properties_add_button2(subject_properties, "edit_subject", "Select Subject",
                                   toggle_subject_selection, nullptr);
    if (scene)
        obs_scene_enum_items(scene, add_subject_item_property, subject_properties);
    obs_properties_add_text(subject_properties, "layer_status", "", OBS_TEXT_INFO);
    obs_properties_add_text(subject_properties, "subject_help",
                            "Select subject items. Everything else is background.", OBS_TEXT_INFO);
    if (f)
        obs_properties_add_button2(subject_properties, "refresh_subjects", "Refresh Scene Items",
                                   refresh_subject_items, nullptr);
    obs_property_set_visible(obs_properties_get(subject_properties, "subject_help"), false);
    if (f)
        obs_property_set_visible(obs_properties_get(subject_properties, "refresh_subjects"), false);
    if (f && f->subject_picker_open.load(std::memory_order_relaxed)) {
        for (auto *item = obs_properties_first(subject_properties); item; obs_property_next(&item)) {
            const char *key = obs_property_name(item);
            if ((obs_property_get_type(item) == OBS_PROPERTY_BOOL && strncmp(key, "subject_", 8) == 0) ||
                strcmp(key, "subject_help") == 0 || strcmp(key, "refresh_subjects") == 0)
                obs_property_set_visible(item, true);
        }
        if (auto *edit = obs_properties_get(subject_properties, "edit_subject"))
            obs_property_set_description(edit, "Done");
    }
    auto *depth = obs_properties_add_float_slider(subject_properties, "subject_depth", "Subject Separation", 0, 1, .01);
    obs_property_set_long_description(depth,
        "0 places the Subject at the background. 1 brings it toward the camera for particles, lighting and shadows. Its framing stays the same.");
    auto *placed = obs_properties_create();
    obs_properties_add_group(subject_properties, "placed_light", "Glowbox Light", OBS_GROUP_NORMAL, placed);
    const char *scene_name = scene && parent ? obs_source_get_name(parent) : nullptr;
    const std::string add_light_label = scene_name && *scene_name
        ? "Add Light to '" + escape_button_label(scene_name) + "'"
        : "Add Light to This Scene";
    auto *add_light =
        obs_properties_add_button2(placed, "add_scene_light", add_light_label.c_str(), add_scene_light, nullptr);
    obs_property_set_enabled(add_light, scene && !scene_light_present(scene));
    auto *screen = obs_properties_create();
    obs_properties_add_group(p, "screen", "Screen Effects", OBS_GROUP_NORMAL, screen);
    auto *mode =
        obs_properties_add_list(screen, "screen_mode", "Effect", OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
    obs_property_list_add_int(mode, "None", 0);
    obs_property_list_add_int(mode, "Soft Light", 1);
    obs_property_list_add_int(mode, "Diffusion", 2);
    obs_property_list_add_int(mode, "Glow", 3);
    obs_property_set_modified_callback(mode, mode_changed);
    obs_properties_add_float_slider(screen, "screen_intensity", "Intensity", 0, 1, .01);
    obs_properties_add_float_slider(screen, "screen_opacity", "Opacity", 0, 1, .01);
    obs_properties_add_float_slider(screen, "radius", "Light Spread", .25, 6, .05);
    obs_properties_add_float_slider(screen, "threshold", "Highlight Threshold", 0, .99, .01);
    obs_properties_add_float_slider(screen, "screen_contrast", "Contrast", 0, 1, .01);
    auto *color = obs_properties_create();
    obs_properties_add_group(p, "color", "Scene Color", OBS_GROUP_NORMAL, color);
    obs_properties_add_float_slider(color, "exposure", "Exposure", -3, 3, .05);
    obs_properties_add_color(color, "color_filter", "Tint");
    obs_properties_add_float_slider(color, "saturation_adjust", "Saturation", -1, 1, .01);
    obs_properties_add_float_slider(color, "brightness", "Brightness", -1, 1, .01);
    obs_properties_add_float_slider(color, "contrast_adjust", "Contrast", -1, 1, .01);
    auto *matching = obs_properties_create();
    obs_properties_add_group(p, "matching", "Color Match", OBS_GROUP_NORMAL, matching);
    auto *reference = obs_properties_add_list(matching, "reference_source", "Match From",
                                              OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_STRING);
    obs_property_list_add_string(reference, "Scene Background", "");
    obs_enum_sources(source_option, reference);
    obs_property_set_modified_callback(reference, reference_changed);
    obs_property_set_long_description(reference,
        "Matches the Subject to the background behind it or to another SDR source. Source Controls can override the amount.");
    auto *reference_status = obs_properties_add_text(matching, "reference_status",
        "Reference unavailable or recursive, using Scene Background.", OBS_TEXT_INFO);
    obs_property_set_visible(reference_status, false);
    obs_properties_add_float_slider(matching, "auto_blend", "Match Amount", 0, 1, .01);
    auto *balance = obs_properties_create();
    auto *balance_group = obs_properties_add_group(p, "subject_balance", "Layer Exposure", OBS_GROUP_NORMAL, balance);
    obs_property_set_visible(balance_group, false);
    obs_properties_add_float_slider(balance, "subject_exposure", "Subject Exposure", -3, 3,
                                    .05);
    obs_properties_add_float_slider(balance, "background_exposure", "Background Exposure", -3,
                                    3, .05);
    auto *camera = obs_properties_create();
    auto *camera_group = obs_properties_add_group(p, "camera", "Camera", OBS_GROUP_NORMAL, camera);
    // Hidden controls still load saved offsets.
    obs_property_set_visible(camera_group, false);
    obs_properties_add_float_slider(camera, "camera_x", "Horizontal", -.5, .5, .005);
    obs_properties_add_float_slider(camera, "camera_y", "Vertical", -.5, .5, .005);
    auto *reactive = obs_properties_create();
    obs_properties_add_group(p, "reactive", "Reactive Lighting", OBS_GROUP_NORMAL, reactive);
    auto *light_source = obs_properties_add_list(reactive, "light_source", "React To",
                                                OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_STRING);
    obs_property_list_add_string(light_source, "Off", "");
    obs_enum_sources(source_option, light_source);
    obs_property_set_long_description(light_source,
        "Supplies color and brightness for reactive lighting. Rim Light and Drop Shadow can use the same color through Source Color Amount.");
    obs_property_set_modified_callback(light_source, update_subject_summary);
    auto *colored = obs_properties_create();
    obs_properties_add_group(reactive, "reactive_color", "Colored Light", OBS_GROUP_NORMAL, colored);
    obs_properties_add_float_slider(colored, "light_strength", "Color Strength", 0, 4, .05);
    auto *light_background = obs_properties_add_bool(colored, "light_background", "Also Color the Background");
    obs_property_set_modified_callback(light_background, update_subject_summary);
    auto *brightness = obs_properties_create();
    auto *follow_brightness = obs_properties_add_group(reactive, "follow_brightness", "Follow Source Brightness", OBS_GROUP_CHECKABLE, brightness);
    obs_property_set_modified_callback(follow_brightness, follow_brightness_changed);
    auto *darken = obs_properties_add_float_slider(brightness, "follow_darken", "Maximum Darkening", 0, 2, .01);
    auto *brighten = obs_properties_add_float_slider(brightness, "follow_brighten", "Maximum Brightening", 0, 1, .01);
    obs_property_float_set_suffix(darken, " stops");
    obs_property_float_set_suffix(brighten, " stops");
    obs_property_set_visible(darken, false);
    obs_property_set_visible(brighten, false);
    auto *exposure_background = obs_properties_add_bool(brightness, "exposure_background", "Also Adjust Background Brightness");
    obs_property_set_modified_callback(exposure_background, update_subject_summary);
    obs_property_set_visible(exposure_background, false);
    auto *light_status = obs_properties_add_text(reactive, "light_status",
        "Select subject items or enable a background option to receive light.", OBS_TEXT_INFO);
    obs_property_set_visible(light_status, false);
    obs_properties_add_int_slider(reactive, "reactive_smoothing", "Response Smoothing", 0, 100, 1);
    auto *rim = obs_properties_create();
    auto *rim_toggle = obs_properties_add_group(p, "rim_enabled", "Rim Light", OBS_GROUP_CHECKABLE, rim);
    obs_property_set_modified_callback(rim_toggle, effect_enabled_changed);
    auto *rim_type =
        obs_properties_add_list(rim, "rim_type", "Style", OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
    const char *rim_types[] = {"One Side, Soft", "Two Sides, Soft", "One Side, Sharp", "Two Sides, Sharp"};
    for (int i = 0; i < 4; ++i)
        obs_property_list_add_int(rim_type, rim_types[i], i);
    auto *follow=obs_properties_add_list(rim,"rim_follow_light","Link To", OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
    obs_property_list_add_int(follow,"Manual",0);
    obs_property_list_add_int(follow,"Reactive Source",1);
    obs_property_list_add_int(follow,"Glowbox Light",2);
    obs_property_set_modified_callback(follow,rim_direction_changed);
    obs_property_set_modified_callback(rim_type,rim_direction_changed);
    obs_property_set_long_description(follow,
        "Aims a one-sided rim toward the chosen light.");
    obs_properties_add_text(rim, "rim_link_status", "", OBS_TEXT_INFO);
    obs_properties_add_float_slider(rim, "rim_angle", "Angle", -180, 180, 1);
    obs_properties_add_float_slider(rim, "rim_opacity", "Opacity", 0, 1, .01);
    obs_properties_add_float_slider(rim, "rim_size", "Rim Width", 0, 1, .01);
    auto *rim_ignore_borders = obs_properties_add_bool(rim, "rim_ignore_borders", "Ignore Source Borders");
    obs_property_set_long_description(rim_ignore_borders,
        "Removes the straight rim along a cropped edge, such as where a webcam cuts off a character at the waist.");
    obs_properties_add_float_slider(rim, "rim_brightness", "Brightness Boost", 0, 10, .05);
    // Keep saved nonzero grading values editable.
    obs_property_t *surface_contrast = nullptr;
    if (saved_rim & 32u)
        surface_contrast = obs_properties_add_float_slider(rim, "rim_contrast", "Surface Contrast (Saved)",
                                                           0, 1, .01);
    obs_properties_add_color(rim, "rim_color", "Color");
    auto *rim_source_color = obs_properties_add_float_slider(rim, "rim_source_color", "Source Color Amount", 0, 1, .01);
    obs_property_set_modified_callback(rim_source_color, update_source_color_controls);
    obs_properties_add_float_slider(rim, "rim_source_saturation", "Source Color Saturation", 0, 2, .01);
    auto *rim_blend =
        obs_properties_add_list(rim, "rim_blend", "Blend Mode", OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
    const char *rim_blends[] = {"Normal",     "Darken",     "Multiply",    "Color Burn",   "Linear Burn",
                                "Add",        "Lighten",    "Screen",      "Color Dodge",  "Overlay",
                                "Soft Light", "Hard Light", "Vivid Light", "Linear Light", "Pin Light",
                                "Hard Mix",   "Difference", "Exclusion",   "Subtract",     "Divide",
                                "Hue",        "Saturation", "Color",       "Luminosity"};
    const int rim_choices[] = {7, 5, 10, 9, 0};
    for (int i : rim_choices)
        obs_property_list_add_int(rim_blend, rim_blends[i], i);
    // Retain a removed blend when opening a scene that already uses it.
    if (std::find(std::begin(rim_choices), std::end(rim_choices), saved_rim_blend) == std::end(rim_choices)) {
        std::string saved_label = std::string(rim_blends[saved_rim_blend]) + " (Saved)";
        obs_property_list_add_int(rim_blend, saved_label.c_str(), saved_rim_blend);
    }
    auto *shadow = obs_properties_create();
    auto *shadow_toggle = obs_properties_add_group(p,"shadow_enabled","Drop Shadow",OBS_GROUP_CHECKABLE,shadow);
    obs_property_set_modified_callback(shadow_toggle,effect_enabled_changed);
    auto *shadow_follow = obs_properties_add_list(shadow,"shadow_follow","Link To",OBS_COMBO_TYPE_LIST,OBS_COMBO_FORMAT_INT);
    obs_property_set_modified_callback(shadow_follow,shadow_direction_changed);
    obs_property_list_add_int(shadow_follow,"Manual",0);
    obs_property_list_add_int(shadow_follow,"Glowbox Light",1);
    obs_properties_add_text(shadow,"shadow_link_status","",OBS_TEXT_INFO);
    obs_properties_add_float_slider(shadow,"shadow_opacity","Opacity",0,1,.01);
    auto *shadow_soft=obs_properties_add_float_slider(shadow,"shadow_softness","Softness",0,1,.01);
    obs_property_set_long_description(shadow_soft,
        "In Manual mode this sets blur directly. When linked to a light, increasing Subject Separation also softens the shadow.");
    obs_properties_add_float_slider(shadow,"shadow_size","Shadow Scale",.5,2,.01);
    obs_properties_add_float_slider(shadow,"shadow_distance","Distance",0,.3,.001);
    obs_properties_add_float_slider(shadow,"shadow_angle","Angle",-180,180,1);
    auto *shadow_source_color = obs_properties_add_float_slider(shadow, "shadow_source_color", "Source Color Amount", 0, 1, .01);
    obs_property_set_modified_callback(shadow_source_color, update_source_color_controls);
    obs_properties_add_float_slider(shadow, "shadow_source_saturation", "Source Color Saturation", 0, 1, .01);
    if (surface_contrast)
        obs_property_set_long_description(surface_contrast,
            "This scene has a saved rim contrast adjustment. Set it to 0 to clear it.");
    obs_property_set_long_description(obs_properties_get(subject_properties, "edit_subject"),
        "Groups and nested scenes select as whole items. OBS source order still controls what sits in front.");
    obs_property_set_enabled(obs_properties_get(p, "subject_exposure"), false);
    obs_property_set_enabled(obs_properties_get(p, "background_exposure"), false);
    obs_property_set_visible(obs_properties_get(p, "subject_exposure"), false);
    obs_property_set_visible(obs_properties_get(p, "background_exposure"), false);
    for (const char *key : {"subject_exposure", "background_exposure", "exposure"}) exposure_units(p, key);
    obs_property_set_long_description(obs_properties_get(balance, "subject_exposure"),
        "0 keeps the original brightness. Adding Compositor directly starts the Subject at -1 stop. Adding it from Atmosphere starts it at 0.");
    obs_property_set_long_description(obs_properties_get(screen, "radius"),
        "Wider spread uses more GPU time, especially on larger canvases.");
    if (f) {
        auto *settings = obs_source_get_settings(f->source);
        add_missing_source_choice(reference,settings,"reference_source");
        add_missing_source_choice(light_source,settings,"light_source");
        update_subject_summary(p, nullptr, settings);
        follow_brightness_changed(p, nullptr, settings);
        mode_changed(p, nullptr, settings);
        reference_changed(p, nullptr, settings);
        effect_enabled_changed(p, rim_toggle, settings);
        obs_data_release(settings);
    } else {
        auto *status = obs_properties_get(subject_properties, "layer_status");
        obs_property_set_description(status, "Glowbox Compositor shader failed to load. Check the OBS log for details.");
        obs_property_set_visible(status, true);
    }
    add_glowbox_footer(p);
    return p;
}

}
