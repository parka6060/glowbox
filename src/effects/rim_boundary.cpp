#include "compositor/compositor.hpp"
#include "scene/capture_bounds.hpp"

namespace glowbox {
static bool subject_near_edge(const Compositor *f, uint32_t pad_x, uint32_t pad_y) {
    for (const auto &item : f->items) {
        if (!item.view->is_treated_subject || !obs_sceneitem_visible(item.mask_item)) continue;
        obs_sceneitem_force_update_transform(item.mask_item);
        matrix4 box;
        obs_sceneitem_get_box_transform(item.mask_item, &box);
        float left = (float)f->width, right = 0, top = (float)f->height, bottom = 0;
        for (float x : {0.f, 1.f}) for (float y : {0.f, 1.f}) {
            vec3 point;
            vec3_set(&point, x, y, 0);
            vec3_transform(&point, &point, &box);
            left = std::min(left, point.x); right = std::max(right, point.x);
            top = std::min(top, point.y); bottom = std::max(bottom, point.y);
        }
        if (right >= -(float)pad_x && left <= f->width + (float)pad_x &&
            bottom >= -(float)pad_y && top <= f->height + (float)pad_y &&
            (left < pad_x || right > f->width - pad_x ||
             top < pad_y || bottom > f->height - pad_y)) return true;
    }
    return false;
}
static void draw_rim_border_extensions(Compositor *f, uint32_t pad_x, uint32_t pad_y) {
    if (!f->effect) return;
    const auto *p = cached_effect_params(f, f->effect);
    auto *p_image = p ? p->image : gs_effect_get_param_by_name(f->effect, "image");
    auto *p_clamp = p ? p->rim_border_uv_clamp : gs_effect_get_param_by_name(f->effect, "rim_border_uv_clamp");
    auto *p_inner = p ? p->rim_border_uv_inner : gs_effect_get_param_by_name(f->effect, "rim_border_uv_inner");
    if (!p_image || !p_clamp || !p_inner) return;
    gs_projection_push();
    gs_ortho(-(float)pad_x, (float)(f->width + pad_x),
             -(float)pad_y, (float)(f->height + pad_y), -100, 100);
    gs_blend_state_push();
    gs_enable_blending(true);
    gs_blend_op(GS_BLEND_OP_ADD);
    gs_blend_function(GS_BLEND_INVDSTALPHA, GS_BLEND_ONE);
    const auto prev_cull = gs_get_cull_mode();
    gs_set_cull_mode(GS_NEITHER);
    // Draw from topmost subject downward so closer subjects win empty background pixels.
    for (auto it = f->items.rbegin(); it != f->items.rend(); ++it) {
        const auto &item = *it;
        if (!item.view || !item.view->is_treated_subject || item.view->viewport_capture ||
            !item.mask_item || !obs_sceneitem_visible(item.mask_item))
            continue;
        auto *tex = item.view->capture ? gs_texrender_get_texture(item.view->capture) : nullptr;
        const uint32_t cw = tex ? gs_texture_get_width(tex) : 0;
        const uint32_t ch = tex ? gs_texture_get_height(tex) : 0;
        if (!tex || !cw || !ch) continue;
        const bool use_replay = f->scene_capture_callback && !item.view->rim_replay_placements.empty();
        if (f->scene_capture_callback && !use_replay) continue;
        const size_t placement_count = use_replay ? item.view->rim_replay_placements.size() : 1u;
        for (size_t pi = 0; pi < placement_count; ++pi) {
            matrix4 draw{};
            float x0 = 0.f, y0 = 0.f, x1 = float(cw), y1 = float(ch);
            float u0 = 0.f, v0 = 0.f, u1 = 1.f, v1 = 1.f;
            float q_denom_w = float(cw), q_denom_h = float(ch);
            if (use_replay) {
                const auto &placement = item.view->rim_replay_placements[pi];
                draw = placement.matrix;
                x1 = placement.width ? float(placement.width) : float(cw);
                y1 = placement.height ? float(placement.height) : float(ch);
                q_denom_w = x1;
                q_denom_h = y1;
            } else {
                obs_sceneitem_force_update_transform(item.mask_item);
                obs_sceneitem_get_draw_transform(item.mask_item, &draw);
                const obs_sceneitem_crop crop = visible_item_crop(item.mask_item, draw);
                x0 = std::clamp(float(crop.left), 0.f, float(cw));
                y0 = std::clamp(float(crop.top), 0.f, float(ch));
                x1 = std::clamp(float(cw) - float(crop.right), 0.f, float(cw));
                y1 = std::clamp(float(ch) - float(crop.bottom), 0.f, float(ch));
                if (x1 <= x0 || y1 <= y0) continue;
                u0 = x0 / float(cw);
                v0 = y0 / float(ch);
                u1 = x1 / float(cw);
                v1 = y1 / float(ch);
            }
            const float det = std::abs(draw.x.x * draw.y.y - draw.y.x * draw.x.y);
            if (det <= 1e-4f) continue;
            const float lpad_x = (std::abs(draw.y.y) * float(pad_x) + std::abs(draw.y.x) * float(pad_y)) / det + 2.f;
            const float lpad_y = (std::abs(draw.x.y) * float(pad_x) + std::abs(draw.x.x) * float(pad_y)) / det + 2.f;
            const float half_u = .5f / float(cw), half_v = .5f / float(ch);
            const float mid_u = (u0 + u1) * .5f, mid_v = (v0 + v1) * .5f;
            vec4 uv_clamp, uv_inner;
            vec4_set(&uv_clamp,
                     std::clamp(std::min(u0 + half_u, mid_u), 0.f, 1.f),
                     std::clamp(std::min(v0 + half_v, mid_v), 0.f, 1.f),
                     std::clamp(std::max(u1 - half_u, mid_u), 0.f, 1.f),
                     std::clamp(std::max(v1 - half_v, mid_v), 0.f, 1.f));
            vec4_set(&uv_inner, u0, v0, u1, v1);
            const float qx0 = x0 - lpad_x, qy0 = y0 - lpad_y;
            const float qx1 = x1 + lpad_x, qy1 = y1 + lpad_y;
            const float qu0 = qx0 / q_denom_w, qv0 = qy0 / q_denom_h;
            const float qu1 = qx1 / q_denom_w, qv1 = qy1 / q_denom_h;
            gs_effect_set_texture(p_image, tex);
            gs_effect_set_vec4(p_clamp, &uv_clamp);
            gs_effect_set_vec4(p_inner, &uv_inner);
            gs_matrix_push();
            gs_matrix_identity();
            gs_matrix_mul(&draw);
            if (!use_replay)
                gs_matrix_translate3f(-x0 + item.view->offset_x, -y0 + item.view->offset_y, 0.f);
            while (gs_effect_loop(f->effect, "RimBorderExtend")) {
                gs_render_start(false);
                gs_texcoord(qu0, qv0, 0);
                gs_vertex2f(qx0, qy0);
                gs_texcoord(qu1, qv0, 0);
                gs_vertex2f(qx1, qy0);
                gs_texcoord(qu0, qv1, 0);
                gs_vertex2f(qx0, qy1);
                gs_texcoord(qu1, qv1, 0);
                gs_vertex2f(qx1, qy1);
                gs_render_stop(GS_TRISTRIP);
            }
            gs_matrix_pop();
        }
    }
    gs_set_cull_mode(prev_cull);
    gs_blend_state_pop();
    gs_projection_pop();
}
bool prepare_rim_boundary(Compositor *f) {
    f->rim_boundary_ready = false;
    // The longest current rim ray is .06 canvas units. Include a bilinear guard.
    const uint32_t pad_x = (uint32_t)std::ceil(f->width * .06f * f->rim_size) + 2;
    const uint32_t pad_y = (uint32_t)std::ceil(f->height * .06f * f->rim_size) + 2;
    if (!f->layered || !f->rim_enabled || f->rim_opacity <= 0 || f->rim_size <= 0 ||
        (!f->rim_ignore_borders && !f->scene_capture_callback && !subject_near_edge(f, pad_x, pad_y))) {
        gs_texrender_destroy(f->rim_boundary_mask);
        f->rim_boundary_mask = nullptr;
        return true;
    }
    const uint32_t raw_width = f->width + 2 * pad_x, raw_height = f->height + 2 * pad_y;
    const auto clamped = clamp_capture_extent(raw_width, raw_height);
    uint32_t width = clamped.width, height = clamped.height;
    if (!f->rim_boundary_mask) f->rim_boundary_mask = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
    if (!f->rim_boundary_mask) return false;
    gs_texrender_reset(f->rim_boundary_mask);
    if (!gs_texrender_begin(f->rim_boundary_mask, width, height)) {
        if (std::max(width, height) <= capture_fallback_axis)
            return false;
        const auto retry = clamp_capture_extent(raw_width, raw_height, capture_fallback_axis);
        width = retry.width;
        height = retry.height;
        gs_texrender_reset(f->rim_boundary_mask);
        if (!gs_texrender_begin(f->rim_boundary_mask, width, height))
            return false;
        auto *parent = f->source ? obs_filter_get_parent(f->source) : nullptr;
        const char *scene_name = parent ? obs_source_get_name(parent) : nullptr;
        blog(LOG_INFO, "[Glowbox] Clamped rim boundary target on scene '%s' from %u x %u to %u x %u",
             scene_name && *scene_name ? scene_name : "unknown", raw_width, raw_height, width, height);
    }
    vec4 clear;
    vec4_zero(&clear);
    gs_clear(GS_CLEAR_COLOR, &clear, 0, 0);
    gs_ortho(-(float)pad_x, (float)(f->width + pad_x),
             -(float)pad_y, (float)(f->height + pad_y), -100, 100);
    f->rim_boundary_pad_x = pad_x;
    f->rim_boundary_pad_y = pad_y;
    if (f->rim_ignore_borders) {
        size_t first_subject = f->items.size();
        for (size_t i = 0; i < f->items.size(); ++i) {
            auto &item = f->items[i];
            if (item.view) item.view->rim_replay_placements.clear();
            if (first_subject == f->items.size() && item.view && item.view->is_treated_subject &&
                item.mask_item && obs_sceneitem_visible(item.mask_item))
                first_subject = i;
        }
        // Hide background items strictly below all visible subjects so OBS skips cached draws and alpha stays zero.
        std::vector<bool> saved_skip(first_subject, false);
        std::vector<bool> saved_visible(first_subject, false);
        for (size_t i = 0; i < first_subject; ++i) {
            saved_skip[i] = f->items[i].view ? f->items[i].view->skip : false;
            if (f->items[i].view) f->items[i].view->skip = true;
            if (f->items[i].mask_item && obs_sceneitem_visible(f->items[i].mask_item)) {
                saved_visible[i] = true;
                obs_sceneitem_set_visible(f->items[i].mask_item, false);
            }
        }
        f->capturing_rim_boundary = true;
        draw_mask_scene(f, f->mask_mirror, LayerCaptureMode::SubjectCoverage);
        f->capturing_rim_boundary = false;
        for (size_t i = 0; i < first_subject; ++i) {
            if (saved_visible[i] && f->items[i].mask_item)
                obs_sceneitem_set_visible(f->items[i].mask_item, true);
            if (f->items[i].view) f->items[i].view->skip = saved_skip[i];
        }
        if (std::none_of(f->items.begin(), f->items.end(),
                         [](const MirrorItem &item) { return item.view->mask_capture_failed; }) &&
            first_subject < f->items.size())
            draw_rim_border_extensions(f, pad_x, pad_y);
    } else {
        draw_mask_scene(f, f->mask_mirror, LayerCaptureMode::SubjectCoverage);
    }
    f->rim_boundary_pad_x = 0;
    f->rim_boundary_pad_y = 0;
    gs_texrender_end(f->rim_boundary_mask);
    if (std::any_of(f->items.begin(), f->items.end(),
                   [](const MirrorItem &item) { return item.view->mask_capture_failed; })) {
        log_mask_capture_failure(f, "Rim boundary");
        return false;
    }
    vec4_set(&f->rim_boundary_uv, (float)f->width / raw_width, (float)f->height / raw_height,
             (float)pad_x / raw_width, (float)pad_y / raw_height);
    f->rim_boundary_ready = true;
    return true;
}
}
