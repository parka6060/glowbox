#include "compositor/compositor.hpp"

namespace glowbox {
bool source_color_requested(const Compositor *f) {
    return !snapshot_reactive_source_id(f).empty() &&
           ((f->wants_layers && f->rim_enabled && f->rim_size > 0 && f->rim_opacity > 0 && f->rim_source_color > 0) ||
            (f->shadow_amount > 0 && f->shadow_source_color > 0 && f->shadow_source_saturation > 0));
}

void release_source_color(Compositor *f) {
    for (auto &target : f->source_color_history) {
        gs_texrender_destroy(target);
        target = nullptr;
    }
    f->source_color_ready = false;
    f->source_color_index = 0;
}

bool sample_source_color(Compositor *f, gs_texture_t *input, bool valid) {
    if (!source_color_requested(f)) {
        release_source_color(f);
        return true;
    }
    for (auto &target : f->source_color_history)
        if (!target)
            target = gs_texrender_create(GS_RGBA16F, GS_ZS_NONE);
    if (!f->source_color_history[0] || !f->source_color_history[1])
        return false;
    gs_effect_set_bool(shader_parameter(f, "bounded_analysis"), f->bounded_reactive);
    gs_effect_set_float(shader_parameter(f, "reactive_response_scale"), f->reactive_smoothing);
    gs_effect_set_float(shader_parameter(f, "reactive_elapsed"), std::clamp(f->reactive_elapsed, 1.f / 240.f, .1f));
    gs_effect_set_bool(shader_parameter(f, "follow_has_history"), f->follow_ready);
    gs_effect_set_texture(shader_parameter(f, "follow_previous"), f->follow_ready
        ? gs_texrender_get_texture(f->follow_history[f->follow_index]) : input);
    gs_effect_set_texture(shader_parameter(f, "reactive_signal"),
        gs_texrender_get_texture(f->reactive_history[f->reactive_index]));
    gs_effect_set_bool(shader_parameter(f, "reactive_valid"), valid);
    gs_effect_set_bool(shader_parameter(f, "reactive_has_history"), f->source_color_ready);
    gs_effect_set_texture(shader_parameter(f, "reactive_previous"), f->source_color_ready
        ? gs_texrender_get_texture(f->source_color_history[f->source_color_index]) : input);
    const int next = 1 - f->source_color_index;
    if (!render_pass(f, f->source_color_history[next], input, 2, 1, "SourceColorAnalysis"))
        return false;
    f->source_color_index = next;
    f->source_color_ready = true;
    return !f->history_owner || copy_source_color(f, f->history_owner);
}

bool copy_source_color(Compositor *from, Compositor *to) {
    if (!from->source_color_ready || !source_color_requested(to) ||
        snapshot_reactive_source_id(from) != snapshot_reactive_source_id(to))
        return true;
    auto *&target = to->source_color_history[to->source_color_index];
    auto *&analysis = to->reactive_history[to->reactive_index];
    if (!target)
        target = gs_texrender_create(GS_RGBA16F, GS_ZS_NONE);
    if (!analysis)
        analysis = gs_texrender_create(GS_RGBA16F, GS_ZS_NONE);
    if (!target || !analysis)
        return false;
    // History alpha stores signal strength, copy it without blending.
    gs_blend_state_push();
    gs_blend_op(GS_BLEND_OP_ADD);
    gs_blend_function(GS_BLEND_ONE, GS_BLEND_ZERO);
    const bool previous_srgb = gs_framebuffer_srgb_enabled();
    gs_enable_framebuffer_srgb(false);
    const bool copied = render_pass(to, target,
        gs_texrender_get_texture(from->source_color_history[from->source_color_index]), 2, 1, "Copy") &&
        render_pass(to, analysis,
        gs_texrender_get_texture(from->reactive_history[from->reactive_index]), 2, 1, "Copy");
    gs_enable_framebuffer_srgb(previous_srgb);
    gs_blend_state_pop();
    if (!copied)
        return false;
    to->reactive_ready = true;
    to->source_color_ready = true;
    return true;
}

}
