#include "compositor/source_participation.hpp"
#include "effects/leaf_canopy.hpp"
#include "compositor/compositor.hpp"
#include "compositor/native_renderer.hpp"

namespace glowbox {
void log_mask_capture_failure(Compositor *f, const char *pass_name) {
    if (!f)
        return;
    auto *parent = f->source ? obs_filter_get_parent(f->source) : nullptr;
    const char *scene_name = parent ? obs_source_get_name(parent) : nullptr;
    std::string detail;
    std::string signature = pass_name ? pass_name : "layer";
    for (const auto &item : f->items) {
        if (!item.view || !item.view->mask_capture_failed)
            continue;
        const char *source_name = item.view->original ? obs_source_get_name(item.view->original) : nullptr;
        const char *stage = item.view->failed_capture_stage ? item.view->failed_capture_stage : "capture";
        signature += "|" + std::string(source_name && *source_name ? source_name : "unknown") + ":" +
                     std::to_string(item.view->failed_capture_width) + "x" +
                     std::to_string(item.view->failed_capture_height) + ":" + stage;
        if (detail.empty()) {
            detail = std::string(pass_name ? pass_name : "Layer") + " capture failed for '" +
                     (source_name && *source_name ? source_name : "source") + "' (" +
                     std::to_string(item.view->failed_capture_width) + "x" +
                     std::to_string(item.view->failed_capture_height) + ").";
        }
    }
    if (detail.empty())
        detail = std::string(pass_name ? pass_name : "Layer") + " mask capture failed.";
    set_runtime_status(f, detail);
    if (f->mask_failure_logged && f->mask_failure_signature == signature)
        return;
    f->mask_failure_signature = signature;
    f->mask_failure_logged = true;
    bool logged_item = false;
    for (const auto &item : f->items) {
        if (!item.view || !item.view->mask_capture_failed)
            continue;
        const char *source_name = item.view->original ? obs_source_get_name(item.view->original) : nullptr;
        const char *stage = item.view->failed_capture_stage ? item.view->failed_capture_stage : "capture";
        blog(LOG_WARNING,
             "[Glowbox%s] %s mask capture failed on scene '%s' for source '%s' (%u x %u at %s), showing source and retrying next frame",
             f->native_active ? " native" : "", pass_name ? pass_name : "layer",
             scene_name && *scene_name ? scene_name : "unknown scene",
             source_name && *source_name ? source_name : "unknown source",
             item.view->failed_capture_width, item.view->failed_capture_height, stage);
        logged_item = true;
    }
    if (!logged_item) {
        blog(LOG_WARNING,
             "[Glowbox%s] %s mask capture failed on scene '%s', showing source and retrying next frame",
             f->native_active ? " native" : "", pass_name ? pass_name : "layer",
             scene_name && *scene_name ? scene_name : "unknown scene");
    }
}

static bool render_subject_mask(Compositor *f, gs_texture_t *original) {
    if (!f->layered) {
        gs_texrender_destroy(f->subject_mask);
        f->subject_mask = nullptr;
    } else {
        if (!f->subject_mask)
            f->subject_mask = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
        if (!f->subject_mask)
            return false;
        gs_texrender_reset(f->subject_mask);
        if (!gs_texrender_begin(f->subject_mask, f->width, f->height))
            return false;
        vec4 clear;
        vec4_zero(&clear);
        gs_clear(GS_CLEAR_COLOR, &clear, 0, 0);
        gs_ortho(0, (float)f->width, 0, (float)f->height, -100, 100);
        draw_mask_scene(f, f->mask_mirror, LayerCaptureMode::SubjectCoverage);
        gs_texrender_end(f->subject_mask);
        if (std::any_of(f->items.begin(), f->items.end(),
                        [](const MirrorItem &item) { return item.view->mask_capture_failed; })) {
            log_mask_capture_failure(f, "Subject");
            return false;
        }
    }
    f->subject_texture = f->layered ? gs_texrender_get_texture(f->subject_mask) : original;
    if (f->has_exclusions && (f->has_screen_overrides || std::any_of(f->items.begin(), f->items.end(),
                                        [](const MirrorItem &item) { return item.view->is_treated_subject; }))) {
        // Keep subject/background weights correct beneath translucent protected overlays.
        if (!f->exclusion_subject)
            f->exclusion_subject = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
        // OBS clears texture inputs at technique end, bind this pass explicitly.
        gs_effect_set_texture(shader_parameter(f, "protection_mask"),
                              gs_texrender_get_texture(f->protection_mask));
        if (!f->exclusion_subject ||
            !render_pass(f, f->exclusion_subject, f->subject_texture,
                         f->width, f->height, "ExclusionSubjectMask"))
            return false;
        f->subject_texture = gs_texrender_get_texture(f->exclusion_subject);
    }
    return true;
}


bool render_effect_pipeline(Compositor *f, gs_texture_t *original) {
    prepare_leaf_canopy(f);
    if (!render_subject_mask(f, original) || !prepare_source_spotlight_mask(f) || !prepare_rim_boundary(f) ||
        !prepare_spotlight_shadow(f,original) || !prepare_light_rays(f,original))
        return false;
    if (f->native_active)
        return render_native_pipeline(f, original);
    // Let the caller show the source when rendering fails.

    return false;
}
}
