#include "plugin_registration.hpp"
#include "compositor/compositor.hpp"
#include "effects/atmosphere.hpp"
#include "scene/capture_bounds.hpp"

namespace glowbox {
static thread_local obs_source_t *layer_seed = nullptr;
static thread_local gs_effect_t *layer_effect_seed = nullptr;
static thread_local LayerView *layer_created = nullptr;
static const char *layer_name(void *) {
    return "Glowbox internal layer";
}
static void *layer_create(obs_data_t *, obs_source_t *) {
    auto *v = new LayerView;
    v->original = obs_source_get_ref(layer_seed);
    obs_enter_graphics();
    // The layer borrows the effect.
    v->effect = layer_effect_seed;
    obs_leave_graphics();
    layer_created = v;
    return v;
}
static void layer_destroy(void *data) {
    auto *v = (LayerView *)data;
    obs_enter_graphics();
    gs_texrender_destroy(v->capture);
    obs_leave_graphics();
    obs_source_release(v->coverage_input);
    obs_source_release(v->transition);
    obs_source_release(v->original);
    delete v;
}
static obs_source_t *layer_input(LayerView *view) {
    if (view->capture_input)
        return view->capture_input;
    if (view->coverage_input) return view->coverage_input;
    return view->transition ? view->transition : view->original;
}
static uint32_t clamped_layer_axis(const LayerView *v, uint32_t raw_axis, int crop_first, int crop_second) {
    if (!v || !raw_axis)
        return raw_axis;
    const int64_t crop_sum = int64_t(std::max(0, crop_first)) + int64_t(std::max(0, crop_second));
    return int64_t(raw_axis) > crop_sum ? std::max(1u, uint32_t(int64_t(raw_axis) - crop_sum)) : 1u;
}
static uint32_t layer_width(void *data) {
    auto *v = static_cast<LayerView *>(data);
    uint32_t raw_w = obs_source_get_width(layer_input(v));
    const uint32_t raw_h = obs_source_get_height(layer_input(v));
    if (v->coverage_input)
        return raw_w ? raw_w : obs_source_get_width(v->original);
    if (!raw_w || !raw_h || v->capture_filter)
        return raw_w;
    if (!v->clamped_capture && !clamp_capture_extent(raw_w, raw_h, v->capture_axis_limit).clamped)
        return raw_w;
    const uint32_t vis_w = clamped_layer_axis(v, raw_w, v->raw_crop.left, v->raw_crop.right);
    const uint32_t vis_h = clamped_layer_axis(v, raw_h, v->raw_crop.top, v->raw_crop.bottom);
    return clamp_capture_extent(vis_w, vis_h, v->capture_axis_limit).width;
}
static uint32_t layer_height(void *data) {
    auto *v = static_cast<LayerView *>(data);
    const uint32_t raw_w = obs_source_get_width(layer_input(v));
    const uint32_t raw_h = obs_source_get_height(layer_input(v));
    if (v->coverage_input)
        return raw_h ? raw_h : obs_source_get_height(v->original);
    if (!raw_w || !raw_h || v->capture_filter)
        return raw_h;
    if (!v->clamped_capture && !clamp_capture_extent(raw_w, raw_h, v->capture_axis_limit).clamped)
        return raw_h;
    const uint32_t vis_w = clamped_layer_axis(v, raw_w, v->raw_crop.left, v->raw_crop.right);
    const uint32_t vis_h = clamped_layer_axis(v, raw_h, v->raw_crop.top, v->raw_crop.bottom);
    return clamp_capture_extent(vis_w, vis_h, v->capture_axis_limit).height;
}
struct LayerMatrixScope {
    LayerMatrixScope() {
        gs_matrix_push();
    }
    ~LayerMatrixScope() {
        gs_matrix_pop();
    }
};
static void render_layer_input(LayerView *v) {
    if (v->capture_filter)
        obs_source_skip_video_filter(v->capture_filter);
    else
        obs_source_video_render(layer_input(v));
}
static void layer_render(void *data, gs_effect_t *) {
    auto *v = (LayerView *)data;
    if (v->skip || v->rendering || !v->original)
        return;
    v->rendering = true;
    LayerMatrixScope matrix_scope;
    gs_matrix_translate3f(v->offset_x, v->offset_y, 0);
    if (v->owner && v->owner->scene_capture_project_view && !v->owner->sampling_reference && scene_view_active(v->owner->view)) {
        const float distance = v->is_subject_plane ? subject_plane_distance(v->owner->subject_depth) : 1.f;
        const auto offset = scene_plane_translation(v->owner->view, distance, float(v->owner->height));
        matrix4 placement;
        gs_matrix_get(&placement);
        placement.t.x += offset.x;
        placement.t.y += offset.y;
        gs_matrix_set(&placement);
    }
    collect_atmosphere_layer(v);
    const vec2 coverage_weights = v->capture_mode == LayerCaptureMode::AtmosphereCoverage
        ? atmosphere_coverage_weights(v) : vec2{};
    const uint32_t source_width = obs_source_get_width(layer_input(v));
    const uint32_t source_height = obs_source_get_height(layer_input(v));
    const bool clamp_eligible = !v->viewport_capture && !v->coverage_input;
    const bool needs_clamp = clamp_eligible &&
        ((!v->capture_filter && v->clamped_capture) ||
         clamp_capture_extent(source_width, source_height, v->capture_axis_limit).clamped);
    const bool pass_through = !v->mask && v->capture_mode == LayerCaptureMode::None &&
        v->color_match_amount == 0 && !has_color_adjustment(v->treatment) &&
        v->treatment.reactive == 0 && (!needs_clamp || v->capture_filter != nullptr);
    if (pass_through || !v->effect) {
        render_layer_input(v);
        v->rendering = false;
        return;
    }
    const bool custom = has_color_adjustment(v->treatment) ||
                        v->treatment.reactive > 0;
    const bool use_raw_crop = needs_clamp && !v->capture_filter;
    const uint32_t vis_w = use_raw_crop ? clamped_layer_axis(v, source_width, v->raw_crop.left, v->raw_crop.right) : source_width;
    const uint32_t vis_h = use_raw_crop ? clamped_layer_axis(v, source_height, v->raw_crop.top, v->raw_crop.bottom) : source_height;
    uint32_t w = vis_w, h = vis_h;
    bool clamped_this_frame = needs_clamp;
    if (needs_clamp) {
        const auto clamped = clamp_capture_extent(vis_w, vis_h, v->capture_axis_limit);
        w = clamped.width;
        h = clamped.height;
        if (v->capture_clamp_logged_limit != v->capture_axis_limit) {
            const char *src_name = obs_source_get_name(v->original);
            auto *owner_parent = (v->owner && v->owner->source) ? obs_filter_get_parent(v->owner->source) : nullptr;
            const char *scene_name = owner_parent ? obs_source_get_name(owner_parent) : nullptr;
            blog(LOG_INFO, "[Glowbox] Clamped oversized layer '%s' on scene '%s' from %u x %u to %u x %u",
                 src_name && *src_name ? src_name : "unknown",
                 scene_name && *scene_name ? scene_name : "unknown", source_width, source_height, w, h);
            v->capture_clamp_logged_limit = v->capture_axis_limit;
        }
    } else {
        v->capture_clamp_logged_limit = 0;
    }
    matrix4 incoming;
    gs_matrix_get(&incoming);
    if (v->viewport_capture) {
        gs_rect viewport{};
        gs_get_viewport(&viewport);
        const auto clamped_vp = clamp_capture_extent(uint32_t(std::max(viewport.cx, 0)),
                                                     uint32_t(std::max(viewport.cy, 0)),
                                                     v->capture_axis_limit);
        w = clamped_vp.width;
        h = clamped_vp.height;
    }
    if (!w || !h || !source_width || !source_height) {
        v->rendering = false;
        return;
    }
    const uint32_t expected_draw_w = w, expected_draw_h = h;
    bool srgb = gs_framebuffer_srgb_enabled();
    gs_enable_framebuffer_srgb(false);
    gs_blend_state_push();
    if (v->viewport_capture || v->coverage_input) {
        gs_blend_op(GS_BLEND_OP_ADD);
        gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
    } else {
        // Match obs-scene's scene item capture state so straight-alpha sources premultiply once
        // and non-Normal blend ops cannot corrupt the cleared capture target.
        gs_reset_blend_state();
    }
    if (!v->capture)
        v->capture = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
    // Reuse raw pixels within one composition.
    // Replay and filter hooks must capture again.
    const bool cacheable = v->owner && !v->owner->scene_capture_callback && !v->capture_filter;
    const bool reused = cacheable && v->capture && gs_texrender_get_texture(v->capture) &&
                        v->capture_epoch == v->owner->composition_epoch && v->capture_owner == v->owner &&
                        v->capture_width == w && v->capture_height == h &&
                        v->capture_offset_x == v->offset_x && v->capture_offset_y == v->offset_y &&
                        v->capture_reference_context == v->owner->sampling_reference;
    bool ok = reused;
    if (!reused) {
        v->capture_epoch = 0;
        if (v->capture)
            gs_texrender_reset(v->capture);
        ok = v->capture && gs_texrender_begin(v->capture, w, h);
        if (!ok && v->capture && v->capture_axis_limit > capture_fallback_axis &&
            std::max(w, h) > capture_fallback_axis) {
            v->capture_axis_limit = capture_fallback_axis;
            const auto retry = clamp_capture_extent(v->viewport_capture ? w : vis_w,
                                                    v->viewport_capture ? h : vis_h,
                                                    v->capture_axis_limit);
            w = retry.width;
            h = retry.height;
            clamped_this_frame = !v->viewport_capture;
            gs_texrender_reset(v->capture);
            ok = gs_texrender_begin(v->capture, w, h);
            if (ok && v->capture_clamp_logged_limit != v->capture_axis_limit) {
                const char *src_name = obs_source_get_name(v->original);
                auto *owner_parent = (v->owner && v->owner->source) ? obs_filter_get_parent(v->owner->source) : nullptr;
                const char *scene_name = owner_parent ? obs_source_get_name(owner_parent) : nullptr;
                blog(LOG_INFO, "[Glowbox] Latched fallback clamp on layer '%s' (scene '%s') from %u x %u to %u x %u",
                     src_name && *src_name ? src_name : "unknown",
                     scene_name && *scene_name ? scene_name : "unknown", source_width, source_height, w, h);
                v->capture_clamp_logged_limit = v->capture_axis_limit;
            }
        }
        if (ok) {
            vec4 clear;
            vec4_zero(&clear);
            gs_clear(GS_CLEAR_COLOR, &clear, 0, 0);
            // Texrender preserves projection but resets the model. Whole-group
            // replay needs the caller's model to retain its exact pixel coverage.
            if (v->viewport_capture)
                gs_matrix_set(&incoming);
            else if (clamped_this_frame) {
                const float crop_l = use_raw_crop ? float(std::max(0, v->raw_crop.left)) : 0.f;
                const float crop_t = use_raw_crop ? float(std::max(0, v->raw_crop.top)) : 0.f;
                gs_ortho(crop_l, crop_l + float(vis_w),
                         crop_t, crop_t + float(vis_h), -100, 100);
            } else
                gs_ortho(0, (float)w, 0, (float)h, -100, 100);
            render_layer_input(v);
            gs_texrender_end(v->capture);
            if (cacheable) {
                v->capture_epoch = v->owner->composition_epoch;
                v->capture_owner = v->owner;
                v->capture_width = w;
                v->capture_height = h;
                v->capture_offset_x = v->offset_x;
                v->capture_offset_y = v->offset_y;
                v->capture_reference_context = v->owner->sampling_reference;
            }
        }
    }
    gs_blend_state_pop();
    gs_enable_framebuffer_srgb(srgb);
    if (ok) {
        auto *group_coverage = v->capture_mode == LayerCaptureMode::AtmosphereCoverage ? atmosphere_group_coverage(v) : nullptr;
        auto *tex = gs_texrender_get_texture(v->capture);
        const auto *p = cached_effect_params(v->owner, v->effect);
        const auto param = [&](const char *name, gs_eparam_t *cached) {
            return p ? cached : gs_effect_get_param_by_name(v->effect, name);
        };
        gs_effect_set_texture(param("image", p ? p->image : nullptr), tex);
        gs_effect_set_texture(param("auto_image", p ? p->auto_image : nullptr),
                              v->color_sample_texture ? v->color_sample_texture : tex);
        gs_effect_set_float(param("auto_blend", p ? p->auto_blend : nullptr), v->color_match_amount);
        gs_effect_set_float(param("source_exposure", p ? p->source_exposure : nullptr), v->treatment.exposure);
        gs_effect_set_float(param("source_saturation", p ? p->source_saturation : nullptr), v->treatment.saturation);
        gs_effect_set_vec4(param("source_tint", p ? p->source_tint : nullptr), &v->treatment.tint);
        const std::string reactive_id = v->owner ? snapshot_reactive_source_id(v->owner) : std::string();
        const bool emitter = v->owner &&
            source_matches_reference(v->original, reactive_id.c_str());
        gs_effect_set_float(param("source_reactive_amount", p ? p->source_reactive_amount : nullptr), emitter ? 0 : v->treatment.reactive);
        vec2 canvas = {v->owner ? (float)v->owner->width : (float)w, v->owner ? (float)v->owner->height : (float)h};
        gs_effect_set_vec2(param("source_canvas", p ? p->source_canvas : nullptr), &canvas);
        if (custom && v->owner) bind_source_reactive(v->owner, tex);
        // The shader works in encoded SDR, native scene blending owns sRGB state.
        gs_enable_framebuffer_srgb(false);
        gs_effect_set_float(param("mask_value", p ? p->mask_value : nullptr), v->is_treated_subject ? 1.f : 0.f);
        vec2 screen_weights = {1 - v->treatment.produce_effects, 1 - v->treatment.receive_effects};
        gs_effect_set_vec2(param("source_screen_weights", p ? p->source_screen_weights : nullptr), &screen_weights);
        if (v->capture_mode == LayerCaptureMode::AtmosphereCoverage) {
            gs_effect_set_vec2(param("atmosphere_coverage_weights", p ? p->atmosphere_coverage_weights : nullptr), &coverage_weights);
            gs_effect_set_bool(param("atmosphere_has_group", p ? p->atmosphere_has_group : nullptr), group_coverage != nullptr);
            gs_effect_set_texture(param("atmosphere_group", p ? p->atmosphere_group : nullptr), group_coverage ? group_coverage : tex);
        }
        if (v->capture_mode == LayerCaptureMode::LightingCoverage) {
            const float unprotected=v->protection == SourceProtection::None ? 1.f : 0.f;
            vec3 weights;
            vec3_set(&weights, (1 - v->treatment.receive_spotlight) * unprotected, unprotected,
                     v->is_treated_subject ? 0.f : v->treatment.receive_rays * unprotected);
            gs_effect_set_vec3(param("source_spotlight_weights", p ? p->source_spotlight_weights : nullptr), &weights);
        }
        if (v->capture_mode != LayerCaptureMode::None) {
            float color_receiving = v->treatment.reactive_override >= 0 ? (emitter ? 0.f : v->treatment.reactive_override)
                : (v->is_treated_subject || (v->owner && v->owner->reactive_background)) ? 1.f : 0.f;
            float exposure_receiving = v->treatment.reactive_override >= 0 ? (emitter ? 0.f : v->treatment.reactive_override)
                : (v->is_treated_subject || (v->owner && v->owner->exposure_background)) ? 1.f : 0.f;
            if (v->protection != SourceProtection::None) {
                color_receiving = 0;
                exposure_receiving = 0;
            }
            const float spill_or_exposure =
                (v->owner && v->owner->has_spill) ? std::max(v->treatment.receive, 0.f) : exposure_receiving;
            gs_effect_set_float(param("source_receive_amount", p ? p->source_receive_amount : nullptr), color_receiving);
            gs_effect_set_float(param("protected_value", p ? p->protected_value : nullptr),
                                v->protection != SourceProtection::None ? 1.f : 0.f);
            gs_effect_set_float(param("spill_value", p ? p->spill_value : nullptr), spill_or_exposure);
        }
        if (v->viewport_capture) {
            vec2 size = {float(source_width) / w, float(source_height) / h};
            gs_effect_set_vec2(param("layer_source_scale", p ? p->layer_source_scale : nullptr), &size);
            // Replay bypasses ViewProj, so it applies OBS's Y flip for OpenGL texture targets here.
            const float y_sign = gs_get_device_type() == GS_DEVICE_OPENGL && gs_get_render_target() ? -1.f : 1.f;
            gs_effect_set_float(param("layer_viewport_y_sign", p ? p->layer_viewport_y_sign : nullptr), y_sign);
        }
        const char *technique = v->capture_mode == LayerCaptureMode::AtmosphereCoverage ? "AtmosphereCoverage"
                                : v->capture_mode == LayerCaptureMode::ProtectedColor
                                    ? (custom ? "ProtectionCustomColor" : "ProtectionColor")
                                : v->capture_mode == LayerCaptureMode::ProtectionCoverage ? "ProtectionMask"
                                : v->capture_mode == LayerCaptureMode::LightingCoverage
                                    ? "SourceSpotlightMask"
                                : v->mask ? "SubjectMask"
                                : custom  ? "SourceLayer"
                                          : "Layer";
        std::string viewport_technique;
        if (v->viewport_capture) {
            viewport_technique = std::string("Viewport") + technique;
            technique = viewport_technique.c_str();
        }
        // Scene rendering resets blending to SRCALPHA. Coverage and captured RGB
        // are already premultiplied, so multiplying alpha again breaks overlaps.
        const bool premultiplied_blend =
            v->viewport_capture || v->capture_mode != LayerCaptureMode::None || v->mask || !v->capture_filter ||
            v->blend_mode == OBS_BLEND_NORMAL;
        if (premultiplied_blend) {
            gs_blend_state_push();
            gs_blend_op(GS_BLEND_OP_ADD);
            gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
        }
        const uint32_t draw_w = (v->capture_filter && clamped_this_frame) ? source_width : expected_draw_w;
        const uint32_t draw_h = (v->capture_filter && clamped_this_frame) ? source_height : expected_draw_h;
        if (v->mask && v->owner && v->owner->scene_capture_callback &&
            !v->owner->scene_capture_discovering && v->owner->capturing_rim_boundary &&
            !v->viewport_capture) {
            v->rim_replay_placements.push_back({incoming, draw_w, draw_h});
        }
        while (gs_effect_loop(v->effect, technique))
            gs_draw_sprite(tex, 0, draw_w, draw_h);
        if (premultiplied_blend)
            gs_blend_state_pop();
        gs_enable_framebuffer_srgb(srgb);
    } else if (v->mask || v->capture_mode != LayerCaptureMode::None) {
        v->failed_capture_width = w;
        v->failed_capture_height = h;
        v->failed_capture_stage = v->capture ? "gs_texrender_begin" : "gs_texrender_create";
        v->mask_capture_failed = true;
    } else
        render_layer_input(v);
    v->rendering = false;
}

obs_source_t *create_layer_source(obs_source_t *source, gs_effect_t *effect, LayerView **view) {
    layer_seed = source;
    layer_effect_seed = effect;
    layer_created = nullptr;
    auto *wrapper = obs_source_create_private("glowbox_internal_layer", "Glowbox layer", nullptr);
    *view = layer_created;
    layer_seed = nullptr;
    layer_effect_seed = nullptr;
    return wrapper;
}
void register_layer_source() {
    obs_source_info layer = {};
    layer.id = "glowbox_internal_layer";
    layer.type = OBS_SOURCE_TYPE_INPUT;
    layer.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_CUSTOM_DRAW | OBS_SOURCE_CAP_DISABLED;
    layer.get_name = layer_name;
    layer.create = layer_create;
    layer.destroy = layer_destroy;
    layer.video_render = layer_render;
    layer.get_width = layer_width;
    layer.get_height = layer_height;
    obs_register_source(&layer);
}

}
