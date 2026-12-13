#include "move_capture.hpp"
#include "move_bridge.hpp"
#include "scene/capture_bounds.hpp"
#include "sources/source_reference.hpp"

namespace glowbox::move {
namespace {
thread_local const SceneCaptureLayer *capture_layers = nullptr;
thread_local size_t capture_count = 0;
thread_local uint8_t *capture_seen = nullptr;
thread_local unsigned capture_depth = 0;
thread_local bool capture_failed = false;
thread_local bool capture_mask = false;
thread_local float capture_fade_opacity = 1.f;
thread_local bool capture_one_side_glowbox = false;
// Count each draw to tell repeated placements of the same source apart.
struct CaptureOccurrence {
    obs_source_t *source;
    bool is_subject_plane;
};
struct PlacementReplayState {
    std::vector<CaptureOccurrence> observed_order;
    bool discovering = true, mixed_plane_fade = false;
    size_t ordinal = 0, run_begin = 0, run_end = 0;
    int endpoint_index = 0;
    const std::vector<obs_source_t *> *group_moves = nullptr;
};
thread_local PlacementReplayState *placement_replay_state =
    nullptr; // borrowed for this replay
struct PlacementReplayScope {
    PlacementReplayState *previous;
    explicit PlacementReplayScope(PlacementReplayState &state) : previous(placement_replay_state) {
        placement_replay_state = &state;
    }
    ~PlacementReplayScope() {
        placement_replay_state = previous;
    }
};

struct MovePreparation {
    struct Node {
        obs_source_t *source; // owned ref, released when preparation ends
        std::string parent;
    };
    obs_source_t *root;    // borrowed from the bridge for this preparation
    obs_source_t *current; // borrowed parent, restored after visiting each child
    std::vector<Node> nodes;
    explicit MovePreparation(obs_source_t *source) : root(source), current(source) {
        add(source, nullptr);
    }
    ~MovePreparation() {
        for (auto &node : nodes)
            obs_source_release(node.source);
    }
    void add(obs_source_t *source, obs_source_t *parent) {
        if (!source)
            return;
        const char *id = obs_source_get_unversioned_id(source);
        if (strcmp(id, "move_transition") && strcmp(id, "fade_transition"))
            return;
        for (const auto &node : nodes)
            if (node.source == source)
                return;
        nodes.push_back({obs_source_get_ref(source), parent ? obs_source_get_uuid(parent) : ""});
    }
};
thread_local MovePreparation *move_preparation =
    nullptr; // borrowed while preparing the child transitions
struct MovePreparationScope {
    MovePreparation *previous;
    explicit MovePreparationScope(MovePreparation &preparation) : previous(move_preparation) {
        move_preparation = &preparation;
    }
    ~MovePreparationScope() {
        move_preparation = previous;
    }
};

struct Tag {
    obs_source_t *source;
    bool owned = false, nested_move = false, fade_failure_logged = false;
    gs_effect_t *fade_effect = nullptr; // borrowed from the bridge
    signal_handler_t *transition_signals =
        nullptr; // borrowed from the parent, disconnect before releasing it
    gs_texrender_t *fade_inputs[2]{};
};
void observe_tag_start(void *, calldata_t *params) {
    if (move_preparation)
        move_preparation->add(static_cast<obs_source_t *>(calldata_ptr(params, "source")),
                              move_preparation->current);
}
void disconnect_tag_start(Tag *tag) {
    if (tag->transition_signals) {
        signal_handler_disconnect(tag->transition_signals, "transition_start", observe_tag_start, tag);
        tag->transition_signals = nullptr;
    }
}
const char *tag_name(void *) {
    return "Glowbox internal capture";
}
void *tag_create(obs_data_t *, obs_source_t *source) {
    return new Tag{source};
}
void tag_destroy(void *data) {
    auto *tag = static_cast<Tag *>(data);
    disconnect_tag_start(tag);
    obs_enter_graphics();
    for (auto *input : tag->fade_inputs)
        gs_texrender_destroy(input);
    obs_leave_graphics();
    delete tag;
}
// Before the first tick, a stationary transition may report zero size. Use its live input size.
uint32_t tag_dimension(void *data, bool width) {
    auto *tag = static_cast<Tag *>(data);
    auto *target = effective_filter_target(tag->source);
    uint32_t size = width ? obs_source_get_base_width(target) : obs_source_get_base_height(target);
    if (!tag->fade_effect && !tag->nested_move)
        return size;
    if (tag->nested_move && (move_preparation || placement_replay_state)) {
        auto *parent = obs_filter_get_parent(tag->source);
        uint32_t w = 0, h = 0;
        obs_transition_get_size(parent, &w, &h);
        if (w && h)
            return width ? w : h;
    }
    size = 0; // reused transitions can have stale nonzero sizes too
    auto *parent = obs_filter_get_parent(tag->source);
    for (auto which : {OBS_TRANSITION_SOURCE_A, OBS_TRANSITION_SOURCE_B}) {
        auto *child = obs_transition_get_source(parent, which);
        if (child)
            size = std::max(size, width ? obs_source_get_width(child) : obs_source_get_height(child));
        obs_source_release(child);
    }
    return size;
}
uint32_t tag_width(void *data) {
    return tag_dimension(data, true);
}
uint32_t tag_height(void *data) {
    return tag_dimension(data, false);
}
// Before the first tick, Fade can have a zero transform matrix. Use its size and alignment.
void render_transition_child(obs_source_t *transition, obs_source_t *child) {
    const float cw = (float)obs_source_get_width(child), ch = (float)obs_source_get_height(child);
    uint32_t width = 0, height = 0;
    obs_transition_get_size(transition, &width, &height);
    const float w = width ? (float)width : cw, h = height ? (float)height : ch;
    if (!w || !h || !cw || !ch)
        return;
    auto scale = obs_transition_get_scale_type(transition);
    float sx = 1, sy = 1;
    if (scale == OBS_TRANSITION_SCALE_STRETCH) {
        sx = w / cw;
        sy = h / ch;
    } else if (scale == OBS_TRANSITION_SCALE_ASPECT || cw > w || ch > h)
        sx = sy = std::min(w / cw, h / ch);
    const uint32_t align = obs_transition_get_alignment(transition);
    const float dx = w - cw * sx, dy = h - ch * sy;
    const float x = (align & OBS_ALIGN_LEFT) ? 0 : (align & OBS_ALIGN_RIGHT) ? dx : dx * .5f;
    const float y = (align & OBS_ALIGN_TOP) ? 0 : (align & OBS_ALIGN_BOTTOM) ? dy : dy * .5f;
    gs_matrix_push();
    gs_matrix_translate3f(x, y, 0);
    gs_matrix_scale3f(sx, sy, 1);
    obs_source_video_render(child);
    gs_matrix_pop();
}
bool capture_stationary_transition(obs_source_t *parent) {
    auto *only = obs_transition_get_source(parent, OBS_TRANSITION_SOURCE_A);
    auto *other = obs_transition_get_source(parent, OBS_TRANSITION_SOURCE_B);
    auto *active = obs_transition_get_active_source(parent);
    const bool stationary = only && !other && active == only;
    if (stationary)
        render_transition_child(parent, only);
    obs_source_release(only);
    obs_source_release(other);
    obs_source_release(active);
    return stationary;
}
// Fade caches its inputs for the frame, replay needs fresh colour and masks. no reheated masks please
bool capture_fade(Tag *tag, obs_source_t *parent) {
    struct FadePlaneScope {
        PlacementReplayState *state;
        size_t begin;
        ~FadePlaneScope() {
            if (!state)
                return;
            const auto &order = state->observed_order;
            const size_t end = state->discovering ? order.size() : state->ordinal;
            if (begin >= end || end > order.size())
                return;
            for (size_t i = begin + 1; i < end; ++i)
                if (order[i].is_subject_plane != order[begin].is_subject_plane) {
                    state->mixed_plane_fade = true;
                    capture_failed = true;
                    break;
                }
        }
    } plane_scope{placement_replay_state,
                  placement_replay_state
                      ? (placement_replay_state->discovering ? placement_replay_state->observed_order.size()
                                                             : placement_replay_state->ordinal)
                      : 0};
    const uint32_t w = obs_source_get_base_width(parent), h = obs_source_get_base_height(parent);
    const float progress = obs_transition_get_time(parent);
    if (capture_stationary_transition(parent))
        return true;
    if (progress <= 0 || progress >= 1) {
        // A child at zero weight draws nothing, so a missing mask is expected.
        auto *hidden = obs_transition_get_source(parent, progress <= 0 ? OBS_TRANSITION_SOURCE_B
                                                                       : OBS_TRANSITION_SOURCE_A);
        for (size_t i = 0; i < capture_count; ++i)
            if (capture_layers[i].original == hidden && capture_seen)
                capture_seen[i] = 1;
        obs_source_release(hidden);
        auto *shown = obs_transition_get_source(parent, progress >= 1 ? OBS_TRANSITION_SOURCE_B
                                                                      : OBS_TRANSITION_SOURCE_A);
        if (shown) {
            render_transition_child(parent, shown);
            obs_source_release(shown);
        } else {
            obs_transition_video_render_direct(parent,
                                               progress >= 1 ? OBS_TRANSITION_SOURCE_B : OBS_TRANSITION_SOURCE_A);
        }
        return true;
    }
    if (!w || !h)
        return true;
    const auto bounded = clamp_capture_extent(w, h);
    auto *a = obs_transition_get_source(parent, OBS_TRANSITION_SOURCE_A);
    auto *b = obs_transition_get_source(parent, OBS_TRANSITION_SOURCE_B);
    bool preserve_caller_blend = false;
    if (!capture_mask && capture_layers) {
        for (size_t i = 0; i < capture_count; ++i) {
            if (capture_layers[i].wrapper == capture_layers[i].original)
                continue;
            if (capture_layers[i].original == a || capture_layers[i].original == b) {
                const auto *view = static_cast<const LayerView *>(obs_obj_get_data(capture_layers[i].wrapper));
                if (view && view->blend_mode != OBS_BLEND_NORMAL) {
                    preserve_caller_blend = true;
                    break;
                }
            }
        }
    }
    const bool linear = gs_set_linear_srgb(true), srgb = gs_framebuffer_srgb_enabled();
    const float t = obs_transition_get_time(parent);
    bool ok = true;
    gs_texture_t *inputs[2]{};
    for (int n = 0; n < 2 && ok; ++n) {
        if (!(n ? b : a))
            continue;
        auto *&target = tag->fade_inputs[n];
        if (!target)
            target = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
        if (!target) {
            if (!tag->fade_failure_logged) {
                const char *a_name = a ? obs_source_get_name(a) : nullptr;
                const char *b_name = b ? obs_source_get_name(b) : nullptr;
                blog(LOG_WARNING,
                     "[Glowbox] Move fade target allocation failed for '%s' / '%s' (%u x %u)",
                     a_name && *a_name ? a_name : "none",
                     b_name && *b_name ? b_name : "none", bounded.width, bounded.height);
                tag->fade_failure_logged = true;
            }
            ok = false;
            break;
        }
        gs_texrender_reset(target);
        if (!gs_texrender_begin(target, bounded.width, bounded.height)) {
            if (!tag->fade_failure_logged) {
                const char *a_name = a ? obs_source_get_name(a) : nullptr;
                const char *b_name = b ? obs_source_get_name(b) : nullptr;
                blog(LOG_WARNING,
                     "[Glowbox] Move fade texrender begin failed for '%s' / '%s' (%u x %u)",
                     a_name && *a_name ? a_name : "none",
                     b_name && *b_name ? b_name : "none", bounded.width, bounded.height);
                tag->fade_failure_logged = true;
            }
            ok = false;
            break;
        }
        vec4 zero{};
        gs_clear(GS_CLEAR_COLOR, &zero, 0, 0);
        gs_ortho(0, (float)w, 0, (float)h, -100, 100);
        gs_blend_state_push();
        gs_reset_blend_state();
        const float prev_fade_opacity = capture_fade_opacity;
        capture_fade_opacity = prev_fade_opacity * std::clamp(n ? t : (1.f - t), 0.f, 1.f);
        obs_transition_video_render_direct(parent, n ? OBS_TRANSITION_SOURCE_B : OBS_TRANSITION_SOURCE_A);
        capture_fade_opacity = prev_fade_opacity;
        gs_blend_state_pop();
        gs_texrender_end(target);
        inputs[n] = gs_texrender_get_texture(target);
    }
    if (ok && (inputs[0] || inputs[1])) {
        auto *effect = tag->fade_effect;
        auto *ap = gs_effect_get_param_by_name(effect, "tex_a"),
             *bp = gs_effect_get_param_by_name(effect, "tex_b");
        // Keep coverage linear, gamma conversion changes mask weights at fade edges.
        float mix = t;
        const char *technique = capture_mask ? "FadeLinear" : "Fade";
        gs_enable_framebuffer_srgb(!capture_mask);
        if (!inputs[0] || !inputs[1]) {
            technique = "FadeSingle";
            mix = inputs[0] ? 1 - t : t;
            if (capture_mask)
                gs_effect_set_texture(ap, inputs[0] ? inputs[0] : inputs[1]);
            else
                gs_effect_set_texture_srgb(ap, inputs[0] ? inputs[0] : inputs[1]);
        } else {
            gs_effect_set_texture(ap, inputs[0]);
            gs_effect_set_texture(bp, inputs[1]);
        }
        gs_effect_set_float(gs_effect_get_param_by_name(effect, "fade_val"), mix);
        if (!preserve_caller_blend) {
            gs_blend_state_push();
            gs_blend_op(GS_BLEND_OP_ADD);
            gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
        }
        while (gs_effect_loop(effect, technique))
            gs_draw_sprite(nullptr, 0, w, h);
        if (!preserve_caller_blend)
            gs_blend_state_pop();
    }
    gs_enable_framebuffer_srgb(srgb);
    gs_set_linear_srgb(linear);
    obs_source_release(a);
    obs_source_release(b);
    return ok;
}
void tag_render(void *data, gs_effect_t *) {
    auto *tag = static_cast<Tag *>(data);
    if (move_preparation && tag->nested_move && !capture_layers) {
        auto *parent = obs_filter_get_parent(tag->source);
        auto *previous = move_preparation->current;
        if (parent != previous) {
            move_preparation->add(parent, previous);
            move_preparation->current = parent;
        }
        if (!capture_stationary_transition(parent))
            obs_source_skip_video_filter(tag->source);
        move_preparation->current = previous;
        return;
    }
    // Group capture skips child treatments, but stationary child transitions still need their transform fix.
    if (capture_layers && capture_depth && tag->nested_move &&
        capture_stationary_transition(obs_filter_get_parent(tag->source)))
        return;
    if (capture_layers && !capture_depth) {
        auto *parent = obs_filter_get_parent(tag->source);
        if (tag->fade_effect) {
            if (!capture_fade(tag, parent))
                capture_failed = true;
            return;
        }
        obs_source_t *a = nullptr, *b = nullptr, *identity = parent;
        if (tag->nested_move) {
            if (capture_stationary_transition(parent))
                return;
            a = obs_transition_get_source(parent, OBS_TRANSITION_SOURCE_A);
            b = obs_transition_get_source(parent, OBS_TRANSITION_SOURCE_B);
            identity = (a == b || !b) ? a : !a ? b : nullptr;
            if (!identity && placement_replay_state && placement_replay_state->group_moves &&
                std::find(placement_replay_state->group_moves->begin(),
                          placement_replay_state->group_moves->end(),
                          parent) != placement_replay_state->group_moves->end()) {
                // Treat the whole group once, using this scene's group settings.
                auto *preferred = placement_replay_state->endpoint_index ? b : a;
                for (size_t i = 0; i < capture_count; ++i)
                    if (capture_layers[i].original == preferred) {
                        identity = preferred;

                        break;
                    }
            }
        }
        bool handled = false;
        for (size_t i = 0; i < capture_count; ++i)
            if (capture_layers[i].original == identity) {
                handled = true;
                if (capture_seen)
                    capture_seen[i] = 1;
                bool selected = true;
                if (auto *state = placement_replay_state) {
                    auto *wrapper = capture_layers[i].wrapper;
                    const bool subject =
                        wrapper != identity &&
                        static_cast<LayerView *>(obs_obj_get_data(wrapper))->is_subject_plane;
                    if (state->discovering)
                        state->observed_order.push_back({identity, subject});
                    else {
                        const size_t ordinal = state->ordinal++;
                        if (ordinal >= state->observed_order.size() ||
                            state->observed_order[ordinal].source != identity ||
                            state->observed_order[ordinal].is_subject_plane != subject)
                            capture_failed = true;
                        selected = ordinal >= state->run_begin && ordinal < state->run_end;
                    }
                }
                if (selected && capture_layers[i].visible) {
                    ++capture_depth;
                    auto *wrapper = capture_layers[i].wrapper;
                    if (wrapper == identity)
                        obs_source_skip_video_filter(tag->source);
                    else {
                        auto *view = static_cast<LayerView *>(obs_obj_get_data(wrapper));
                        auto *input = view->capture_input, *hook = view->capture_filter;
                        const bool viewport = view->viewport_capture;
                        const float offset_x = view->offset_x, offset_y = view->offset_y;
                        const float prev_opacity = view->capture_opacity;
                        // Move already applies the group transform, skip the mirror scene's group offset.
                        view->offset_x = view->offset_y = 0;
                        view->capture_opacity = capture_one_side_glowbox ? 1.f : capture_fade_opacity;
                        view->capture_input = parent;
                        view->capture_filter = tag->source;
                        if (tag->nested_move && placement_replay_state && placement_replay_state->group_moves)
                            view->viewport_capture =
                                std::find(placement_replay_state->group_moves->begin(),
                                          placement_replay_state->group_moves->end(),
                                          parent) != placement_replay_state->group_moves->end();
                        obs_source_video_render(wrapper);
                        view->capture_input = input;
                        view->capture_filter = hook;
                        view->viewport_capture = viewport;
                        view->offset_x = offset_x;
                        view->offset_y = offset_y;
                        view->capture_opacity = prev_opacity;
                    }
                    --capture_depth;
                }
                break;
            }
        obs_source_release(a);
        obs_source_release(b);
        if (handled)
            return;
    }
    obs_source_skip_video_filter(tag->source);
}
struct ReplayContext {
    obs_source_t *transition;
    Compositor *filter = nullptr;
    std::vector<obs_source_t *> drawn;
    Bridge *bridge = nullptr;
    int endpoint_index = 0;
};
bool replay_uses_coverage(const SceneCaptureLayer *layers, size_t count) {
    for (size_t i = 0; i < count; ++i) {
        if (layers[i].wrapper == layers[i].original)
            continue;
        auto *view = static_cast<LayerView *>(obs_obj_get_data(layers[i].wrapper));
        return view->mask || is_coverage_capture(view->capture_mode);
    }
    return false;
}
bool replay_capture(void *data, const SceneCaptureLayer *layers, size_t count) {
    auto *context = static_cast<ReplayContext *>(data);
    if (capture_layers)
        return false;
    std::vector<uint8_t> seen(count, 0);
    capture_failed = false;
    capture_layers = layers;
    capture_count = count;
    capture_seen = seen.data();
    const bool was_mask = replay_uses_coverage(layers, count);
    capture_mask = was_mask;
    const float prev_fade_opacity = capture_fade_opacity;
    capture_fade_opacity = 1.f;
    obs_source_video_render(context->transition);
    capture_fade_opacity = prev_fade_opacity;
    capture_layers = nullptr;
    capture_count = 0;
    capture_seen = nullptr;
    capture_mask = false;
    if (capture_failed)
        return false;
    if (context->filter && context->filter->scene_capture_is_base_pass) {
        context->drawn.clear();
        for (size_t i = 0; i < count; ++i)
            if (seen[i])
                context->drawn.push_back(layers[i].original);
    } else
        for (size_t i = 0; i < count; ++i) {
            // Only require masks for sources Move drew in this frame's color pass.
            const bool required = !context->filter || std::find(context->drawn.begin(), context->drawn.end(),
                                                                layers[i].original) != context->drawn.end();
            if (required && layers[i].visible && !seen[i] && obs_source_get_width(layers[i].original) &&
                obs_source_get_height(layers[i].original)) {
                if (!context->bridge || !context->bridge->warned) {
                    const char *src_name = obs_source_get_name(layers[i].original);
                    blog(LOG_WARNING, "[Glowbox] Move missing replay %s for '%s'",
                         was_mask ? "coverage mask" : "mask", src_name && *src_name ? src_name : "unknown");
                    if (context->bridge)
                        context->bridge->warned = true;
                }
                return false;
            }
        }
    return true;
}
// Source hooks run before Move applies crop and bounds. Replay the placed items to preserve its paths and order.
bool replay(void *data, const SceneCaptureLayer *layers, size_t count) {
    auto *context = static_cast<ReplayContext *>(data);
    auto *f = context->filter;
    auto *b = context->bridge;
    if (!b || (!b->replay_placements && !b->has_recursive_groups) || !f)
        return replay_capture(data, layers, count);
    const bool prev_one_side = capture_one_side_glowbox;
    capture_one_side_glowbox = b->one_side_glowbox;
    struct OneSideScope {
        bool prev;
        ~OneSideScope() { capture_one_side_glowbox = prev; }
    } one_side_scope{prev_one_side};
    PlacementReplayState state;
    state.endpoint_index = context->endpoint_index;
    state.group_moves = &b->group_moves;
    PlacementReplayScope scope(state);
    auto validate = [&](bool ok) {
        if (state.mixed_plane_fade) {
            if (!b->warned)
                blog(LOG_WARNING, "[Glowbox] Camera parallax cannot split a Move Fade across subject and "
                                  "background planes, using ordinary Move rendering");
            b->warned = true;
            b->ready = false;
        }
        return ok;
    };
    // Without a camera offset, replay Move directly. Reference sampling also needs the unshifted image.
    if (!b->replay_placements || !scene_view_active(f->view) || f->sampling_reference)
        return validate(replay_capture(data, layers, count));
    const uint32_t width = f->width, height = f->height;
    if (!width || !height)
        return false;
    const uint32_t pad_x = f->rim_boundary_pad_x, pad_y = f->rim_boundary_pad_y;
    const uint32_t raw_target_w = width + 2 * pad_x, raw_target_h = height + 2 * pad_y;
    const auto clamped_target = clamp_capture_extent(raw_target_w, raw_target_h);
    if (!b->placement_replay)
        b->placement_replay = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
    if (!b->placement_replay)
        return false;
    auto &order = state.observed_order;
    auto capture = [&](vec2 offset) {
        gs_texrender_reset(b->placement_replay);
        if (!gs_texrender_begin(b->placement_replay, clamped_target.width, clamped_target.height))
            return false;
        vec4 zero{};
        gs_clear(GS_CLEAR_COLOR, &zero, 0, 0);
        gs_ortho(-float(pad_x), float(width + pad_x), -float(pad_y), float(height + pad_y), -100, 100);
        gs_matrix_translate3f(offset.x, offset.y, 0);
        const bool ok = replay_capture(data, layers, count);
        gs_texrender_end(b->placement_replay);
        return validate(ok);
    };
    // Move can change draw order each frame. Each consecutive run on the same depth plane needs one full replay.
    f->scene_capture_discovering = true;
    bool ok = capture({0, 0});
    f->scene_capture_discovering = false;
    if (!ok)
        return false;
    state.discovering = false;
    const bool coverage = replay_uses_coverage(layers, count);
    const bool srgb = gs_framebuffer_srgb_enabled(), linear = gs_set_linear_srgb(false);
    gs_enable_framebuffer_srgb(false);
    gs_blend_state_push();
    gs_blend_op(GS_BLEND_OP_ADD);
    gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
    for (size_t begin = 0; begin < order.size() && ok;) {
        size_t end = begin + 1;
        while (end < order.size() && order[end].is_subject_plane == order[begin].is_subject_plane)
            ++end;
        state.ordinal = 0;
        state.run_begin = begin;
        state.run_end = end;
        const auto offset = scene_plane_translation(
            f->view, order[begin].is_subject_plane ? subject_plane_distance(f->subject_depth) : 1.f,
            float(height));
        ok = capture(offset);
        ok = ok && state.ordinal == order.size();
        if (ok) {
            auto *effect = obs_get_base_effect(OBS_EFFECT_DEFAULT);
            auto *image = gs_effect_get_param_by_name(effect, "image");
            auto *texture = gs_texrender_get_texture(b->placement_replay);
            if (coverage) {
                gs_effect_set_texture(image, texture);
            } else {
                // Blend these sRGB textures in linear light, then encode the result back to sRGB.
                gs_set_linear_srgb(true);
                gs_enable_framebuffer_srgb(true);
                gs_effect_set_texture_srgb(image, texture);
            }
            if (pad_x || pad_y) {
                gs_matrix_push();
                gs_matrix_translate3f(-float(pad_x), -float(pad_y), 0.f);
            }
            while (gs_effect_loop(effect, "Draw"))
                gs_draw_sprite(nullptr, 0, raw_target_w, raw_target_h);
            if (pad_x || pad_y)
                gs_matrix_pop();
            if (!coverage) {
                gs_enable_framebuffer_srgb(false);
                gs_set_linear_srgb(false);
            }
        }
        begin = end;
    }
    gs_blend_state_pop();
    gs_enable_framebuffer_srgb(srgb);
    gs_set_linear_srgb(linear);
    return ok;
}

bool collect_capture_transitions(void *data, obs_source_t *source) {
    if (!strcmp(obs_source_get_unversioned_id(source), "fade_transition") ||
        !strcmp(obs_source_get_unversioned_id(source), "move_transition"))
        static_cast<std::vector<obs_source_t *> *>(data)->push_back(obs_source_get_ref(source));
    return true;
}
bool source_in_treatment(Bridge *b, obs_source_t *source) {
    if (!source)
        return false;
    struct Search {
        obs_source_t *source;
        bool found = false;
    } search{source};
    auto *scene =
        b->endpoints[0].treatment_scene ? b->endpoints[0].treatment_scene : b->endpoints[1].treatment_scene;
    if (scene)
        obs_scene_enum_items(
            scene,
            [](obs_scene_t *, obs_sceneitem_t *item, void *data) {
                auto *search = static_cast<Search *>(data);
                search->found = search->found || obs_sceneitem_get_source(item) == search->source;
                return !search->found;
            },
            &search);
    return search.found;
}
bool same_source_policy(const SourcePolicy &a, const SourcePolicy &b) {
    return a.receive == b.receive && a.color_match == b.color_match && a.reactive == b.reactive &&
           a.exposure == b.exposure && a.saturation == b.saturation &&
           a.produce_effects == b.produce_effects && a.receive_effects == b.receive_effects &&
           a.receive_spotlight == b.receive_spotlight && a.receive_rays == b.receive_rays &&
           a.match_override == b.match_override && a.reactive_override == b.reactive_override &&
           a.tint.x == b.tint.x && a.tint.y == b.tint.y && a.tint.z == b.tint.z && a.tint.w == b.tint.w;
}
bool prepare_transition_captures(Bridge *b, bool *discovered = nullptr) {
    std::vector<obs_source_t *> transitions;
    obs_enum_all_sources(collect_capture_transitions, &transitions);
    if (transitions.empty())
        return true;
    const bool needs_fade = std::any_of(transitions.begin(), transitions.end(), [](obs_source_t *s) {
        return !strcmp(obs_source_get_unversioned_id(s), "fade_transition");
    });
    gs_effect_t *effect = b->fade_effect;
    if (needs_fade && !effect) {
        auto *module = obs_get_module("obs-transitions");
        char *path = module ? obs_find_module_file(module, "fade_transition.effect") : nullptr;
        if (path) {
            effect = gs_effect_create_from_file(path, nullptr);
            bfree(path);
        }
        if (!effect && !b->warned) {
            blog(LOG_WARNING, "[Glowbox] Move fade_transition.effect is missing or could not be compiled");
            b->warned = true;
        }
    }
    // Attach helpers only after they all succeed, so a failed attempt can retry next frame.
    std::vector<std::pair<obs_source_t *, obs_source_t *>> captures;
    bool ok = !needs_fade || effect != nullptr;
    for (auto *source : transitions) {
        const bool known = std::any_of(b->tags.begin(), b->tags.end(), [&](const auto &entry) {
            auto *tag = static_cast<Tag *>(obs_obj_get_data(entry.second));
            return entry.first == source && (tag->nested_move || tag->fade_effect);
        });
        if (ok && !known && source != obs_filter_get_parent(b->source)) {
            auto *filter = obs_source_create_private(tag_id, "Glowbox Fade capture", nullptr);
            auto *tag = filter ? static_cast<Tag *>(obs_obj_get_data(filter)) : nullptr;
            if (tag) {
                tag->owned = true;
                tag->nested_move = !strcmp(obs_source_get_unversioned_id(source), "move_transition");
                tag->fade_effect = tag->nested_move ? nullptr : effect;
                captures.push_back({obs_source_get_ref(source), filter});
            } else {
                obs_source_release(filter);
                ok = false;
            }
        }
        obs_source_release(source);
    }
    if (!ok) {
        for (auto &capture : captures) {
            obs_source_release(capture.second);
            obs_source_release(capture.first);
        }
        if (effect != b->fade_effect)
            gs_effect_destroy(effect);
        return false;
    }
    for (auto &capture : captures) {
        obs_source_filter_add(capture.first, capture.second);
        auto *tag = static_cast<Tag *>(obs_obj_get_data(capture.second));
        tag->transition_signals = obs_source_get_signal_handler(capture.first);
        signal_handler_connect(tag->transition_signals, "transition_start", observe_tag_start, tag);
    }
    if (discovered)
        *discovered = !captures.empty();
    b->tags.insert(b->tags.end(), captures.begin(), captures.end());
    b->fade_effect = effect;
    return true;
}
struct ChildLayoutSnapshot {
    std::string source, input_a, input_b;
    uint32_t width = 0, height = 0, input_aw = 0, input_ah = 0, input_bw = 0, input_bh = 0;
    bool operator==(const ChildLayoutSnapshot &other) const {
        return source == other.source && input_a == other.input_a && input_b == other.input_b &&
               width == other.width && height == other.height && input_aw == other.input_aw &&
               input_ah == other.input_ah && input_bw == other.input_bw && input_bh == other.input_bh;
    }
};
std::vector<ChildLayoutSnapshot> snapshot_child_layout(const MovePreparation &preparation) {
    std::vector<ChildLayoutSnapshot> result;
    for (const auto &node : preparation.nodes) {
        ChildLayoutSnapshot layout;
        layout.source = obs_source_get_uuid(node.source);
        auto *a = obs_transition_get_source(node.source, OBS_TRANSITION_SOURCE_A);
        auto *z = obs_transition_get_source(node.source, OBS_TRANSITION_SOURCE_B);
        obs_transition_get_size(node.source, &layout.width, &layout.height);
        if (a) {
            layout.input_a = obs_source_get_uuid(a);
            layout.input_aw = obs_source_get_width(a);
            layout.input_ah = obs_source_get_height(a);
        }
        if (z) {
            layout.input_b = obs_source_get_uuid(z);
            layout.input_bw = obs_source_get_width(z);
            layout.input_bh = obs_source_get_height(z);
        }
        obs_source_release(a);
        obs_source_release(z);
        result.push_back(std::move(layout));
    }
    std::sort(result.begin(), result.end(),
              [](const ChildLayoutSnapshot &a, const ChildLayoutSnapshot &b) {
                  return a.source < b.source;
              });
    return result;
}
bool prepare_child_layout(Bridge *b, obs_source_t *transition, uint32_t width, uint32_t height) {
    MovePreparation preparation(transition);
    bool ok = prepare_transition_captures(b), stable = false;
    unsigned passes = 0;
    for (; ok && !stable && passes < 16; ++passes) {
        auto before = snapshot_child_layout(preparation);
        auto *target = b->endpoints[0].output_target;
        gs_texrender_reset(target);
        ok = gs_texrender_begin(target, width, height);
        if (!ok)
            break;
        vec4 zero{};
        gs_clear(GS_CLEAR_COLOR, &zero, 0, 0);
        gs_ortho(0, float(width), 0, float(height), -100, 100);
        {
            MovePreparationScope scope(preparation);
            obs_source_video_render(transition);
        }
        gs_texrender_end(target);
        bool discovered = false;
        ok = prepare_transition_captures(b, &discovered);
        stable = !discovered && before == snapshot_child_layout(preparation);
    }
    if (ok && stable) {
        for (const auto &node : preparation.nodes)
            if (node.parent == obs_source_get_uuid(transition)) {
                auto *a = obs_transition_get_source(node.source, OBS_TRANSITION_SOURCE_A);
                auto *z = obs_transition_get_source(node.source, OBS_TRANSITION_SOURCE_B);
                if (((a && obs_source_is_group(a)) || (z && obs_source_is_group(z))) &&
                    source_in_treatment(b, a) && source_in_treatment(b, z)) {
                    b->group_moves.push_back(node.source);
                    b->has_recursive_groups = true;
                    if (!same_source_policy(source_policy(a), source_policy(z)))
                        b->identical = b->animated = false;
                }
                obs_source_release(a);
                obs_source_release(z);
            }
    }
    if (ok && stable) {
        blog(LOG_DEBUG, "[Glowbox] Move public layout preparation: passes=%u nodes=%zu groups=%zu stable=1",
             passes, preparation.nodes.size(), b->group_moves.size());
    } else if (!b->warned) {
        const char *from_name = b->from ? obs_source_get_name(b->from) : nullptr;
        const char *to_name = b->to ? obs_source_get_name(b->to) : nullptr;
        blog(LOG_WARNING,
             "[Glowbox] Move public layout preparation failed for '%s' -> '%s': passes=%u nodes=%zu groups=%zu ok=%d stable=%d",
             from_name && *from_name ? from_name : "unknown",
             to_name && *to_name ? to_name : "unknown",
             passes, preparation.nodes.size(), b->group_moves.size(), int(ok), int(stable));
        b->warned = true;
    }
    return ok && stable;
}
} // namespace
bool render_transition_endpoint(Bridge *b, TransitionEndpoint &endpoint, obs_source_t *transition, uint32_t w,
                                uint32_t h) {
    gs_texrender_reset(endpoint.output_target);
    if (!gs_texrender_begin(endpoint.output_target, w, h))
        return false;
    vec4 zero{};
    gs_clear(GS_CLEAR_COLOR, &zero, 0, 0);
    gs_ortho(0, (float)w, 0, (float)h, -100, 100);
    bool ok = true;
    if (endpoint.treatment_filter &&
        !compositor_neutral(static_cast<Compositor *>(obs_obj_get_data(endpoint.treatment_filter)))) {
        auto *f = static_cast<Compositor *>(obs_obj_get_data(endpoint.treatment_filter));
        ReplayContext context{transition, f, {}, b, &endpoint == &b->endpoints[1] ? 1 : 0};
        ok = render_with_scene_capture(f, replay, &context, !b->replay_placements);
    } else {
        const bool prev_one_side = capture_one_side_glowbox;
        capture_one_side_glowbox = b && b->one_side_glowbox;
        obs_source_video_render(transition);
        capture_one_side_glowbox = prev_one_side;
    }
    gs_texrender_end(endpoint.output_target);
    return ok;
}

void register_capture() {
    obs_source_info tag{};
    tag.id = tag_id;
    tag.type = OBS_SOURCE_TYPE_FILTER;
    tag.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_CAP_DISABLED | OBS_SOURCE_CAP_DONT_SHOW_PROPERTIES;
    tag.get_width = tag_width;
    tag.get_height = tag_height;
    tag.get_name = tag_name;
    tag.create = tag_create;
    tag.destroy = tag_destroy;
    tag.video_render = tag_render;
    obs_register_source(&tag);
}
bool capture_owned(obs_source_t *filter) {
    auto *tag = static_cast<Tag *>(obs_obj_get_data(filter));
    return tag && tag->owned;
}
bool attach_capture(Bridge *b, obs_source_t *source) {
    auto *tag = obs_source_create_private(tag_id, "Glowbox internal capture", nullptr);
    auto *state = tag ? static_cast<Tag *>(obs_obj_get_data(tag)) : nullptr;
    if (!state) {
        obs_source_release(tag);
        return false;
    }
    state->owned = true;
    obs_source_filter_add(source, tag);
    // OBS puts the outermost filter at the bottom. Capture after other filters so cached colour cannot replace our masks.
    obs_source_filter_set_order(source, tag, OBS_ORDER_MOVE_BOTTOM);
    b->tags.push_back({obs_source_get_ref(source), tag});
    return true;
}
void release_captures(Bridge *b) {
    for (auto &tag : b->tags) {
        disconnect_tag_start(static_cast<Tag *>(obs_obj_get_data(tag.second)));
        obs_source_filter_remove(tag.first, tag.second);
        obs_source_release(tag.second);
        obs_source_release(tag.first);
    }
    b->tags.clear();
    gs_texrender_destroy(b->placement_replay);
    b->placement_replay = nullptr;
    b->replay_placements = false;
    b->has_group_inputs = false;
    b->has_recursive_groups = false;
    b->group_moves.clear();
    gs_effect_destroy(b->fade_effect);
    b->fade_effect = nullptr;
}
bool prime_captures(Bridge *b, obs_source_t *parent, uint32_t w, uint32_t h) {
    // Let Move create its child transitions before replaying masks.
    bool initialized = true;
    if (!b->primed && w && h) {
        if (b->replay_placements || b->has_group_inputs)
            initialized = prepare_child_layout(b, parent, w, h);
        else {
            auto *target = b->endpoints[0].output_target;
            gs_texrender_reset(target);
            initialized = gs_texrender_begin(target, w, h);
            if (initialized) {
                vec4 zero{};
                gs_clear(GS_CLEAR_COLOR, &zero, 0, 0);
                gs_ortho(0, (float)w, 0, (float)h, -100, 100);
                obs_source_video_render(parent);
                gs_texrender_end(target);
                initialized = prepare_transition_captures(b);
            } else if (!b->warned) {
                const char *from_name = b->from ? obs_source_get_name(b->from) : nullptr;
                const char *to_name = b->to ? obs_source_get_name(b->to) : nullptr;
                blog(LOG_WARNING,
                     "[Glowbox] Move capture priming failed for '%s' -> '%s': output_target begin failed (%u x %u)",
                     from_name && *from_name ? from_name : "unknown",
                     to_name && *to_name ? to_name : "unknown", w, h);
                b->warned = true;
            }
        }
        b->primed = initialized;
    }
    return initialized;
}
} // namespace glowbox::move
