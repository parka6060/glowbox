#include "effects/atmosphere_internal.hpp"
#include "compositor/native_renderer.hpp"
#include <util/platform.h>

namespace glowbox {
using namespace atmosphere_detail;

namespace {
// 160x90 used to tell when something moves.
void unpack_subject_field_rgba(
    const uint8_t *rgba, uint32_t linesize, Atmosphere *a,
    std::array<uint8_t, subject_field_width * subject_field_height> &out_luma,
    std::array<uint8_t, subject_field_width * subject_field_height> &out_alpha) {
    if (!rgba || linesize < subject_field_width * 4 || !a) {
        if (a) a->avoid_alpha_valid = false;
        return;
    }
    int min_x = int(subject_field_width), min_y = int(subject_field_height), max_x = -1, max_y = -1;
    for (uint32_t y = 0; y < subject_field_height; ++y) {
        const uint8_t *row = rgba + size_t(y) * size_t(linesize);
        const size_t row_off = size_t(y) * subject_field_width;
        for (uint32_t x = 0; x < subject_field_width; ++x) {
            const uint8_t *px = row + size_t(x) * 4;
            out_luma[row_off + x] = px[0];
            out_alpha[row_off + x] = px[1];
            if (px[1] > 16) {
                min_x = std::min(min_x, int(x));
                min_y = std::min(min_y, int(y));
                max_x = std::max(max_x, int(x));
                max_y = std::max(max_y, int(y));
            }
        }
    }
    if (max_x < min_x || max_y < min_y) {
        a->avoid_alpha_valid = false;
        return;
    }
    const float left = (float(min_x) / float(subject_field_width)) * 1920.f;
    const float top = (float(min_y) / float(subject_field_height)) * 1080.f;
    const float right = (float(max_x + 1) / float(subject_field_width)) * 1920.f;
    const float bottom = (float(max_y + 1) / float(subject_field_height)) * 1080.f;
    const float bw = right - left;
    const float bh = bottom - top;
    if (bw <= 2.f || bh <= 2.f || bw * bh >= .85f * (1920.f * 1080.f)) {
        a->avoid_alpha_valid = false;
        return;
    }
    const float inset_left = left + bw * .10f;
    const float inset_right = right - bw * .10f;
    const float inset_top = top + bh * .10f;
    const float inset_bottom = bottom - bh * .05f;
    if (inset_right > inset_left && inset_bottom > inset_top) {
        a->avoid_alpha_box = {inset_left, inset_top, inset_right, inset_bottom};
        a->avoid_alpha_valid = true;
    } else {
        a->avoid_alpha_valid = false;
    }
}

void publish_subject_alpha(Compositor *f, float plane,
                           const std::array<uint8_t, subject_field_width * subject_field_height> &alpha) {
    auto *a = f->atmosphere;
    auto field = std::make_shared<SubjectAlphaField>();
    field->valid = true;
    field->subject_plane = std::clamp(plane, .45f, 1.f);
    field->alpha = alpha;
    int min_x = int(subject_field_width), min_y = int(subject_field_height), max_x = -1, max_y = -1;
    for (uint32_t y = 0; y < subject_field_height; ++y) {
        const size_t row = size_t(y) * subject_field_width;
        for (uint32_t x = 0; x < subject_field_width; ++x) {
            if (alpha[row + x] == 0) continue;
            min_x = std::min(min_x, int(x));
            min_y = std::min(min_y, int(y));
            max_x = std::max(max_x, int(x));
            max_y = std::max(max_y, int(y));
        }
    }
    if (max_x >= min_x && max_y >= min_y) {
        constexpr float inv_w = 1.f / float(subject_field_width);
        constexpr float inv_h = 1.f / float(subject_field_height);
        field->has_opaque = true;
        field->min_u = std::max(0.f, (float(min_x) - 1.f) * inv_w);
        field->max_u = std::min(1.f, (float(max_x + 2)) * inv_w);
        field->min_v = std::max(0.f, (float(min_y) - 1.f) * inv_h);
        field->max_v = std::min(1.f, (float(max_y + 2)) * inv_h);
    } else {
        field->has_opaque = false;
        field->min_u = 1.f;
        field->max_u = 0.f;
        field->min_v = 1.f;
        field->max_v = 0.f;
    }
    a->subject_alpha = field;
    for (const auto &placement : a->placements) {
        if (!placement.source || !placement_uses_contacts(f, placement)) continue;
        auto *particles = static_cast<ParticleSource *>(obs_obj_get_data(placement.source));
        if (!particles) continue;
        std::lock_guard<std::mutex> lock(particles->mutex);
        if (placement.emitter) placement.emitter->subject_alpha = field;
    }
}
} // namespace

void destroy_subject_field(Atmosphere *a, bool clear_sources) {
    if (!a) return;
    if (clear_sources) {
        for (const auto &placement : a->placements) {
            clear_placement_subject_motion(placement);
            clear_placement_subject_alpha(placement);
        }
    }
    destroy_texrender(a->subject_field_target);
    for (int i = 0; i < 2; ++i) {
        gs_stagesurface_destroy(a->subject_field_stage[i]);
        a->subject_field_stage[i] = nullptr;
        a->subject_field_staged[i] = false;
        a->subject_field_stage_ns[i] = 0;
        a->subject_field_stage_has_luma[i] = false;
    }
    a->subject_field_stage_index = 0;
    a->subject_field_has_frame = false;
    a->subject_field_has_prev = false;
    a->subject_field_prev_has_luma = false;
    a->subject_field_prev_ns = 0;
    a->subject_field_last_stage_ns = 0;
    a->subject_field_last_knock_ns = 0;
    a->subject_field_last_width = 0;
    a->subject_field_last_height = 0;
    a->subject_field_last_plane = .8875f;
    a->prev_subject_luma.fill(0);
    a->prev_subject_alpha.fill(0);
    a->subject_alpha.reset();
    a->subject_motion = {};
    a->avoid_alpha_valid = false;
    a->avoid_alpha_box = {};
    a->subject_map_failure_logged = false;
}

bool prepare_subject_field(Compositor *f, gs_texture_t *input, bool knock_needed,
                           bool contacts_needed, bool avoid_alpha_needed) {
    auto *a = f->atmosphere;
    if (!a || !f->layered || !f->subject_texture) return false;
    if (!a->subject_field_target) a->subject_field_target = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
    if (!a->subject_field_target) return false;
    for (auto *&stage : a->subject_field_stage) {
        if (!stage) stage = gs_stagesurface_create(subject_field_width, subject_field_height, GS_RGBA);
        if (!stage) return false;
    }

    const float plane = spotlight_plane_scale(f);
    const bool dim_changed = a->subject_field_last_width != f->width || a->subject_field_last_height != f->height;
    const bool plane_jump = std::abs(plane - a->subject_field_last_plane) > .08f;
    if (dim_changed || plane_jump) {
        a->subject_field_staged[0] = a->subject_field_staged[1] = false;
        a->subject_field_stage_has_luma[0] = a->subject_field_stage_has_luma[1] = false;
        a->subject_field_has_prev = false;
        a->subject_field_prev_has_luma = false;
        a->subject_field_last_knock_ns = 0;
        a->subject_motion = {};
        a->subject_alpha.reset();
        for (const auto &placement : a->placements) {
            clear_placement_subject_motion(placement);
            clear_placement_subject_alpha(placement);
        }
    }
    a->subject_field_last_width = f->width;
    a->subject_field_last_height = f->height;
    a->subject_field_last_plane = plane;

    auto *base_tex = f->base ? gs_texrender_get_texture(f->base) : nullptr;
    auto *excl_tex = f->has_exclusions && f->exclusion_input
        ? gs_texrender_get_texture(f->exclusion_input) : nullptr;
    gs_texture_t *raw_scene = knock_needed
        ? (excl_tex ? excl_tex : (base_tex ? base_tex : input))
        : f->subject_texture;
    if (!raw_scene) return false;
    const bool linear_scene = knock_needed && !excl_tex && !base_tex;
    const vec2 field_texel = {1.f / float(subject_field_width), 1.f / float(subject_field_height)};
    const auto &p = ensure_atmosphere_params(f);

    const auto render_and_stage = [&](int slot, uint64_t ts) -> bool {
        gs_blend_state_push();
        gs_blend_op(GS_BLEND_OP_ADD);
        gs_blend_function(GS_BLEND_ONE, GS_BLEND_ZERO);
        bind_spotlight(f, f->effect, raw_scene);
        gs_effect_set_bool(p.spotlight_has_subject, true);
        gs_effect_set_texture(p.spotlight_mask, f->subject_texture);
        gs_effect_set_bool(p.subject_field_input_linear, linear_scene);
        gs_effect_set_vec2(p.subject_field_texel, &field_texel);
        const bool ok = render_pass(f, a->subject_field_target, raw_scene,
                                    subject_field_width, subject_field_height, "SubjectFieldSample");
        gs_blend_state_pop();
        if (!ok) return false;
        gs_stage_texture(a->subject_field_stage[slot], gs_texrender_get_texture(a->subject_field_target));
        a->subject_field_stage_ns[slot] = ts;
        return true;
    };

    const uint64_t now_ns = os_gettime_ns();
    if (!a->subject_field_has_frame && (avoid_alpha_needed || contacts_needed)) {
        if (!render_and_stage(0, now_ns)) return false;
        uint8_t *mapped = nullptr;
        uint32_t linesize = 0;
        if (gs_stagesurface_map(a->subject_field_stage[0], &mapped, &linesize)) {
            a->subject_map_failure_logged = false;
            unpack_subject_field_rgba(mapped, linesize, a, a->prev_subject_luma, a->prev_subject_alpha);
            gs_stagesurface_unmap(a->subject_field_stage[0]);
            a->subject_field_has_prev = true;
            a->subject_field_prev_has_luma = knock_needed;
            a->subject_field_prev_ns = now_ns;
            if (contacts_needed) publish_subject_alpha(f, plane, a->prev_subject_alpha);
        } else if (!a->subject_map_failure_logged) {
            auto *parent = f->source ? obs_filter_get_parent(f->source) : nullptr;
            const char *scene_name = parent ? obs_source_get_name(parent) : nullptr;
            blog(LOG_WARNING, "[Glowbox] Scene '%s': Atmosphere subject field map failed on initial frame",
                 scene_name && *scene_name ? scene_name : "unknown");
            a->subject_map_failure_logged = true;
        }
        a->subject_field_staged[0] = a->subject_field_staged[1] = false;
        a->subject_field_stage_has_luma[0] = a->subject_field_stage_has_luma[1] = false;
        a->subject_field_has_frame = true;
        a->subject_field_stage_index = 1;
        a->subject_field_last_stage_ns = now_ns;
        a->subject_field_last_knock_ns = knock_needed ? now_ns : 0;
        return true;
    }

    const int write_idx = a->subject_field_stage_index;
    const int read_idx = 1 - write_idx;
    if (a->subject_field_staged[read_idx]) {
        uint8_t *mapped = nullptr;
        uint32_t linesize = 0;
        if (gs_stagesurface_map(a->subject_field_stage[read_idx], &mapped, &linesize)) {
            a->subject_map_failure_logged = false;
            std::array<uint8_t, subject_field_width * subject_field_height> curr_luma{};
            std::array<uint8_t, subject_field_width * subject_field_height> curr_alpha{};
            unpack_subject_field_rgba(mapped, linesize, a, curr_luma, curr_alpha);
            gs_stagesurface_unmap(a->subject_field_stage[read_idx]);
            if (contacts_needed) publish_subject_alpha(f, plane, curr_alpha);
            if (knock_needed && a->subject_field_has_prev &&
                a->subject_field_prev_has_luma && a->subject_field_stage_has_luma[read_idx] &&
                a->subject_field_stage_ns[read_idx] > a->subject_field_prev_ns) {
                const float dt = float(double(a->subject_field_stage_ns[read_idx] - a->subject_field_prev_ns) * 1e-9);
                compute_subject_motion_field(a->prev_subject_luma, a->prev_subject_alpha,
                                             curr_luma, curr_alpha, dt, plane, a->subject_motion);
                for (const auto &placement : a->placements) {
                    if (!placement.source || placement.settings.subject_knock <= 0.f) continue;
                    auto *particles = static_cast<ParticleSource *>(obs_obj_get_data(placement.source));
                    if (!particles) continue;
                    std::lock_guard<std::mutex> lock(particles->mutex);
                    if (placement.emitter)
                        placement.emitter->subject_motion = placement.emitter->subject_space.to_local(a->subject_motion);
                }
            }
            if (!knock_needed || a->subject_field_stage_has_luma[read_idx] || !a->subject_field_prev_has_luma) {
                a->prev_subject_luma = curr_luma;
                a->prev_subject_alpha = curr_alpha;
                a->subject_field_prev_ns = a->subject_field_stage_ns[read_idx];
                a->subject_field_prev_has_luma = a->subject_field_stage_has_luma[read_idx];
            }
            a->subject_field_has_prev = true;
            a->subject_field_has_frame = true;
        } else if (!a->subject_map_failure_logged) {
            auto *parent = f->source ? obs_filter_get_parent(f->source) : nullptr;
            const char *scene_name = parent ? obs_source_get_name(parent) : nullptr;
            blog(LOG_WARNING, "[Glowbox] Scene '%s': Atmosphere subject field map failed",
                 scene_name && *scene_name ? scene_name : "unknown");
            a->subject_map_failure_logged = true;
        }
        a->subject_field_staged[read_idx] = false;
        a->subject_field_stage_has_luma[read_idx] = false;
    }

    // Optical flow runs at 30 Hz (33ms cadence) while contact alpha stays full-rate when active.
    const bool knock_due = knock_needed &&
        (a->subject_field_last_knock_ns == 0 || (now_ns - a->subject_field_last_knock_ns >= 33'000'000ULL));
    const bool stage_due = contacts_needed || knock_due ||
                           (now_ns - a->subject_field_last_stage_ns >= 100'000'000ULL);
    if (stage_due) {
        if (!render_and_stage(write_idx, now_ns)) return false;
        a->subject_field_staged[write_idx] = true;
        a->subject_field_stage_has_luma[write_idx] = knock_due;
        if (knock_due) a->subject_field_last_knock_ns = now_ns;
        a->subject_field_last_stage_ns = now_ns;
        a->subject_field_stage_index = read_idx;
    }
    return true;
}
} // namespace glowbox