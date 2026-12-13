#include "bounded_setting.hpp"
#include "effects/atmosphere.hpp"
#include "compositor/compositor.hpp"

namespace glowbox {
bool reactive_lighting_requested(const Compositor *f, bool source_reactive) {
    return !snapshot_reactive_source_id(f).empty() && (f->reactive_strength > 0 || f->follow_amount > 0) &&
           (f->wants_layers || f->reactive_background || (f->follow_amount > 0 && f->exposure_background) || source_reactive);
}
bool reactive_requested(const Compositor *f) {
    if (source_color_requested(f) || reactive_lighting_requested(f, false))
        return true;
    if (snapshot_reactive_source_id(f).empty() || (f->reactive_strength <= 0 && f->follow_amount <= 0))
        return false;
    auto *scene = obs_scene_from_source(obs_filter_get_parent(f->source));
    return scene_has_source_reactive(scene) || atmosphere_features(scene, f->lighting).reactive;
}
void release_reactive_buffers(Compositor *f) {
    release_source_color(f);
    for (auto target : {&f->reactive_capture, &f->reactive_history[0], &f->reactive_history[1],
                        &f->reactive_treatment, &f->reactive_spatial[0], &f->reactive_spatial[1]}) {
        gs_texrender_destroy(*target);
        *target = nullptr;
    }
    for (auto &target : f->follow_history) { gs_texrender_destroy(target); target = nullptr; }
    f->follow_ready = false;
    f->reactive_ready = false;
    f->reactive_lighting_active = false;
    f->reactive_spatial_ready = false;
    f->reactive_index = 0;
}
void update_reactive_source(Compositor *f, obs_data_t *settings) {
    f->bounded_reactive = obs_data_get_bool(settings, "experimental_bounded_reactive");
    // The old background toggle controlled both color and exposure. Preserve that
    // choice on first load, subsequent edits are independent and saved normally.
    if (!obs_data_has_user_value(settings, "exposure_background"))
        obs_data_set_bool(settings, "exposure_background", obs_data_get_bool(settings, "light_background"));
    // Fold the retired Amount into limits and metering slope exactly once.
    if (obs_data_has_user_value(settings, "follow_brightness_amount") &&
        !obs_data_get_bool(settings, "follow_controls_migrated")) {
        float amount = bounded_setting(settings, "follow_brightness_amount", 0.f, 1.f);
        if (amount == 0) obs_data_set_bool(settings, "follow_brightness", false);
        else {
            obs_data_set_double(settings, "follow_darken", obs_data_get_double(settings, "follow_darken") * amount);
            obs_data_set_double(settings, "follow_brighten", obs_data_get_double(settings, "follow_brighten") * amount);
            obs_data_set_double(settings, "follow_sensitivity", amount);
        }
        obs_data_unset_user_value(settings, "follow_brightness_amount");
        obs_data_set_bool(settings, "follow_controls_migrated", true);
    }
    std::string name = obs_data_get_string(settings, "light_source");
    auto *source = acquire_source_reference(name.c_str());
    if (source) {
        name = std::string("uuid:") + obs_source_get_uuid(source);
        obs_data_set_string(settings, "light_source", name.c_str());
        obs_source_release(source);
    }
    {
        std::lock_guard<std::mutex> lock(f->settings_mutex);
        if (name != f->reactive_source_id) {
            f->reactive_source_id = name;
            f->source_color_ready = false;
            f->reactive_ready = false;
            f->reactive_spatial_ready = false;
            f->follow_ready = false;
            f->follow_index = 0;
        }
    }
    f->follow_amount = obs_data_get_bool(settings, "follow_brightness") ? 1.f : 0.f;
    f->follow_sensitivity = bounded_setting(settings, "follow_sensitivity", 0.f, 1.f);
    f->follow_darken = bounded_setting(settings, "follow_darken", 0.f, 2.f);
    f->follow_brighten = bounded_setting(settings, "follow_brighten", 0.f, 1.f);
    if (!f->bounded_reactive && f->follow_darken == 0 && f->follow_brighten == 0) f->follow_amount = 0;
    f->reactive_background = obs_data_get_bool(settings, "light_background");
    f->exposure_background = obs_data_get_bool(settings, "exposure_background");
    f->reactive_strength = bounded_setting(settings, "light_strength", 0.f, 4.f);
    const int smoothing = std::clamp((int)obs_data_get_int(settings, "reactive_smoothing"), 0, 100);
    // Zero bypasses smoothing history.

    const float exponent = smoothing <= 25 ? (smoothing - 25) / 25.f : (smoothing - 25) * (8.f / 75.f);
    f->reactive_smoothing = smoothing == 0 ? 0.f : std::exp2(exponent);
}
bool sample_reactive_light(Compositor *f, gs_texture_t *fallback) {
    if ((!f->reactive_lighting_active && !source_color_requested(f)) || !f->layered ||
        (!f->reactive_background && !(f->follow_amount > 0 && f->exposure_background) && !atmosphere_receives_reactive(f) &&
         !std::any_of(f->items.begin(), f->items.end(), [](const MirrorItem &i) { return i.view->is_treated_subject || i.view->treatment.reactive > 0 || i.view->treatment.reactive_override > 0; }))) {
        release_reactive_buffers(f);
        return true;
    }
    if (!f->reactive_capture) f->reactive_capture = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
    for (auto &target : f->reactive_history)
        if (!target) target = gs_texrender_create(GS_RGBA16F, GS_ZS_NONE);
    if (!f->reactive_capture || !f->reactive_history[0] || !f->reactive_history[1]) return false;
    const std::string reactive_id = snapshot_reactive_source_id(f);
    auto *source = acquire_source_reference(reactive_id.c_str());
    const gs_color_space preferred[] = {GS_CS_SRGB};
    const uint32_t w = source ? obs_source_get_width(source) : 0;
    const uint32_t h = source ? obs_source_get_height(source) : 0;
    const bool safe = source && source_reference_is_safe(source, f->source);
    const bool sdr = source && obs_source_get_color_space(source, 1, preferred) == GS_CS_SRGB;
    bool valid = safe && w && h && sdr;
    if (source && (!safe || !sdr)) {
        const char *ref_name = obs_source_get_name(source);
        const char *reason = !safe ? "is recursive or unavailable" : "uses HDR or non-SDR color space";
        const std::string sig = std::string(ref_name ? ref_name : "") + "|" + reason;
        if (f->reactive_failure_signature != sig) {
            auto *parent = f->source ? obs_filter_get_parent(f->source) : nullptr;
            const char *scene_name = parent ? obs_source_get_name(parent) : nullptr;
            blog(LOG_WARNING, "[Glowbox] Scene '%s': Reactive Lighting source '%s' %s, skipping reactive input",
                 scene_name && *scene_name ? scene_name : "unknown",
                 ref_name && *ref_name ? ref_name : "unknown", reason);
            f->reactive_failure_signature = sig;
        }
    } else if (!source || valid) {
        f->reactive_failure_signature.clear();
    }
    if (valid) {
        gs_texrender_reset(f->reactive_capture);
        valid = gs_texrender_begin(f->reactive_capture, 128, 72);
        if (valid) {
            vec4 clear; vec4_zero(&clear); gs_clear(GS_CLEAR_COLOR, &clear, 0, 0);
            gs_ortho(0, (float)w, 0, (float)h, -100, 100);
            gs_blend_state_push(); gs_blend_op(GS_BLEND_OP_ADD); gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
            f->sampling_reference = true;
            obs_source_video_render(source);
            f->sampling_reference = false;
            gs_blend_state_pop(); gs_texrender_end(f->reactive_capture);
        }
    }
    if (source) obs_source_release(source);
    if (!valid && !fallback) { release_reactive_buffers(f); return true; }
    const int next = 1 - f->reactive_index;
    gs_effect_set_bool(shader_parameter(f, "bounded_analysis"), f->bounded_reactive);
    gs_effect_set_float(shader_parameter(f, "reactive_response_scale"), f->reactive_smoothing);
    gs_effect_set_bool(shader_parameter(f, "reactive_valid"), valid);
    gs_effect_set_bool(shader_parameter(f, "reactive_has_history"), f->reactive_ready);
    gs_effect_set_texture(shader_parameter(f, "reactive_previous"),
        f->reactive_ready ? gs_texrender_get_texture(f->reactive_history[f->reactive_index]) : fallback);
    gs_effect_set_float(shader_parameter(f, "reactive_elapsed"),
                        std::clamp(f->reactive_elapsed, 1.f / 240.f, .1f));
    if (!render_pass(f, f->reactive_history[next],
                    valid ? gs_texrender_get_texture(f->reactive_capture) : fallback,
                    2, 1, "ReactiveAnalysis")) return false;
    const bool lighting = f->reactive_lighting_active;
    if(lighting && !f->reactive_geometry_override)
        f->reactive_geometry=reactive_geometry(f,obs_scene_from_source(obs_filter_get_parent(f->source)));
    const auto &g=f->reactive_geometry;
    if(lighting && valid && g.valid) {
        for(auto &target:f->reactive_spatial)if(!target)target=gs_texrender_create(GS_RGBA16F,GS_ZS_NONE);
        if(!f->reactive_spatial[0] || !f->reactive_spatial[1])return false;
        gs_effect_set_bool(shader_parameter(f, "bounded_analysis"), f->bounded_reactive);
    gs_effect_set_float(shader_parameter(f, "reactive_response_scale"), f->reactive_smoothing);
        gs_effect_set_vec2(shader_parameter(f,"reactive_origin"),&g.origin);
        gs_effect_set_vec2(shader_parameter(f,"reactive_axis_x"),&g.axis_x);
        gs_effect_set_vec2(shader_parameter(f,"reactive_axis_y"),&g.axis_y);
        gs_effect_set_vec4(shader_parameter(f,"reactive_crop"),&g.crop);
        gs_effect_set_float(shader_parameter(f,"reactive_depth"),g.depth);
        gs_effect_set_float(shader_parameter(f,"reactive_aspect"),g.aspect);
        gs_effect_set_float(shader_parameter(f,"reactive_elapsed"),std::clamp(f->reactive_elapsed,1.f/240.f,.1f));
        gs_effect_set_bool(shader_parameter(f,"reactive_has_spatial_history"),f->reactive_spatial_ready);
        gs_effect_set_texture(shader_parameter(f,"reactive_spatial_previous"),f->reactive_spatial_ready?
            gs_texrender_get_texture(f->reactive_spatial[f->reactive_index]):fallback);
        if(!render_pass(f,f->reactive_spatial[next],gs_texrender_get_texture(f->reactive_capture),16,9,"ReactiveSpatialAnalysis"))return false;
        f->reactive_spatial_ready=true;
    } else f->reactive_spatial_ready=false;
    if (f->follow_amount > 0) {
        for (auto &target : f->follow_history) if (!target) target = gs_texrender_create(GS_RGBA16F, GS_ZS_NONE);
        if (!f->follow_history[0] || !f->follow_history[1]) return false;
        const int next_follow = 1 - f->follow_index;
        gs_effect_set_texture(shader_parameter(f, "follow_previous"), f->follow_ready
            ? gs_texrender_get_texture(f->follow_history[f->follow_index]) : (valid ? gs_texrender_get_texture(f->reactive_capture) : fallback));
        gs_effect_set_float(shader_parameter(f, "follow_sensitivity"), f->follow_sensitivity);
        gs_effect_set_float(shader_parameter(f, "follow_darken"), f->follow_darken);
        gs_effect_set_float(shader_parameter(f, "follow_brighten"), f->follow_brighten);
        gs_effect_set_bool(shader_parameter(f, "follow_valid"), valid);
        gs_effect_set_bool(shader_parameter(f, "follow_has_history"), f->follow_ready);
        gs_effect_set_bool(shader_parameter(f, "bounded_analysis"), f->bounded_reactive);
    gs_effect_set_float(shader_parameter(f, "reactive_response_scale"), f->reactive_smoothing);
        gs_effect_set_float(shader_parameter(f, "follow_elapsed"), std::clamp(f->reactive_elapsed, 1.f/240.f, .1f));
        if (!render_pass(f, f->follow_history[next_follow], valid ? gs_texrender_get_texture(f->reactive_capture) : fallback,
                         1, 1, "FollowBrightnessAnalysis")) return false;
        f->follow_index = next_follow; f->follow_ready = true;
        if (f->history_owner && !copy_follow_brightness(f, f->history_owner)) return false;
    } else f->follow_ready = false;
    f->reactive_index = next;
    f->reactive_ready = true;
    if (!sample_source_color(f, valid ? gs_texrender_get_texture(f->reactive_capture) : fallback, valid))
        return false;
    f->reactive_elapsed = 0;
    return true;
}
bool copy_follow_brightness(Compositor *from, Compositor *to) {
    if (!from->follow_ready || to->follow_amount <= 0) return true;
    if (!to->follow_history[to->follow_index]) to->follow_history[to->follow_index] = gs_texrender_create(GS_RGBA16F, GS_ZS_NONE);
    if (!to->follow_history[to->follow_index]) return false;
    gs_blend_state_push();
    gs_blend_op(GS_BLEND_OP_ADD);
    gs_blend_function(GS_BLEND_ONE, GS_BLEND_ZERO);
    const bool previous_srgb = gs_framebuffer_srgb_enabled();
    gs_enable_framebuffer_srgb(false);
    const bool ok = render_pass(to, to->follow_history[to->follow_index],
        gs_texrender_get_texture(from->follow_history[from->follow_index]), 1, 1, "Copy");
    gs_enable_framebuffer_srgb(previous_srgb);
    gs_blend_state_pop();
    if (!ok) return false;
    to->follow_ready = true;
    return true;
}
void bind_reactive_controls(Compositor *f, gs_effect_t *effect, gs_texture_t *fallback) {
    const auto *p = cached_effect_params(f, effect);
    if (!p) return;
    gs_effect_set_bool(p->bounded_pipeline, f->bounded_reactive);
    gs_effect_set_bool(p->bounded_enabled, f->bounded_reactive && f->reactive_ready && f->reactive_lighting_active && !f->has_exclusions);
    gs_effect_set_texture(p->bounded_spatial, f->reactive_spatial_ready ? gs_texrender_get_texture(f->reactive_spatial[f->reactive_index]) : fallback);
    gs_effect_set_texture(p->bounded_signal, f->reactive_ready ? gs_texrender_get_texture(f->reactive_history[f->reactive_index]) : fallback);
    gs_effect_set_texture(p->bounded_follow, f->follow_ready ? gs_texrender_get_texture(f->follow_history[f->follow_index]) : fallback);
    gs_effect_set_texture(p->bounded_mask, f->subject_texture ? f->subject_texture : fallback);
    gs_effect_set_texture(p->bounded_overrides, f->has_reactive_overrides ? gs_texrender_get_texture(f->protection_mask) : fallback);
    gs_effect_set_bool(p->bounded_has_overrides, f->has_reactive_overrides);
    gs_effect_set_bool(p->bounded_split_overrides, f->has_reactive_overrides && !f->has_spill);
    gs_effect_set_float(p->bounded_spatial_amount, f->reactive_spatial_ready ? f->reactive_geometry.amount : 0);
    gs_effect_set_float(p->bounded_strength, f->reactive_strength);
    gs_effect_set_float(p->bounded_follow_amount, f->follow_ready ? f->follow_amount : 0);
    gs_effect_set_float(p->bounded_darken, f->follow_darken);
    gs_effect_set_float(p->bounded_brighten, f->follow_brighten);
    gs_effect_set_bool(p->bounded_color_background, f->reactive_background);
    gs_effect_set_bool(p->bounded_exposure_background, f->exposure_background);

    auto *controls = f->follow_ready ? gs_texrender_get_texture(f->follow_history[f->follow_index]) : fallback;
    if (f->source_color_ready)
        controls = gs_texrender_get_texture(f->source_color_history[f->source_color_index]);
    gs_effect_set_texture(p->reactive_controls, controls);
    gs_effect_set_float(p->rim_source_color, f->source_color_ready ? f->rim_source_color : 0);
    gs_effect_set_float(p->rim_source_saturation, f->rim_source_saturation);
    gs_effect_set_float(p->shadow_source_color, f->source_color_ready ? f->shadow_source_color : 0);
    gs_effect_set_float(p->shadow_source_saturation, f->shadow_source_saturation);
    gs_effect_set_float(p->follow_amount, f->follow_ready ? f->follow_amount : 0);
    gs_effect_set_bool(p->follow_background, f->exposure_background);
}
void bind_source_reactive(Compositor *f, gs_texture_t *fallback) {
    const auto *p = cached_effect_params(f, f->effect);
    if (!p) return;
    gs_effect_set_bool(p->reactive_source_overrides, f->has_reactive_overrides);
    gs_effect_set_texture(p->reactive_override_mask, f->has_reactive_overrides
        ? gs_texrender_get_texture(f->protection_mask) : fallback);
    bind_reactive_controls(f, f->effect, fallback);
    gs_effect_set_texture(p->reactive_signal,
                         f->reactive_ready ? gs_texrender_get_texture(f->reactive_history[f->reactive_index]) : fallback);
    gs_effect_set_texture(p->reactive_mask, f->subject_texture ? f->subject_texture : fallback);
    gs_effect_set_texture(p->reactive_spatial, f->reactive_spatial_ready ?
        gs_texrender_get_texture(f->reactive_spatial[f->reactive_index]) : fallback);
    gs_effect_set_float(p->reactive_spatial_amount, f->reactive_spatial_ready ? f->reactive_geometry.amount : 0);
    gs_effect_set_float(p->reactive_strength, f->reactive_ready ? f->reactive_strength : 0);
    gs_effect_set_bool(p->reactive_background, f->reactive_background);
}
gs_texture_t *apply_reactive_light(Compositor *f, gs_texture_t *input) {
    if (f->bounded_reactive || !f->reactive_lighting_active || !f->reactive_ready) {
        gs_texrender_destroy(f->reactive_treatment);
        f->reactive_treatment = nullptr;
        return input;
    }
    if (!f->reactive_treatment) f->reactive_treatment = gs_texrender_create(GS_RGBA16F, GS_ZS_NONE);
    if (!f->reactive_treatment) return nullptr;
    bind_source_reactive(f, input);
    return render_pass(f, f->reactive_treatment, input, f->width, f->height, "ReactiveTreatment")
               ? gs_texrender_get_texture(f->reactive_treatment) : nullptr;
}
}
