#include "compositor/source_participation.hpp"
#include "compositor/compositor_graphics.hpp"
#include "compositor/compositor.hpp"
#include "compositor/native_renderer.hpp"
#include "compositor/shader_preparation.hpp"
#include "effects/leaf_canopy.hpp"
#include "effects/atmosphere.hpp"
#include "effects/perceptual_color.hpp"
#include <util/platform.h>

namespace glowbox {
gs_eparam_t *shader_parameter(Compositor *f, const char *name) {
    if (!f->effect) return nullptr;
    if (f->parameter_effect != f->effect) {
        f->parameters.clear();
        f->parameter_effect = f->effect;
        for (size_t i = 0; i < gs_effect_get_num_params(f->effect); ++i) {
            auto *parameter = gs_effect_get_param_by_idx(f->effect, i);
            gs_effect_param_info info{};
            gs_effect_get_param_info(parameter, &info);
            f->parameters.emplace(info.name, parameter);
        }
    }
    const auto found = f->parameters.find(name);
    return found != f->parameters.end() ? found->second : nullptr;
}
void clear_cached_effect_params(Compositor *f) {
    if (!f) return;
    for (auto &slot : f->common_params) slot = {};
}

const Compositor::EffectCommonParams *cached_effect_params(const Compositor *f, gs_effect_t *effect) {
    if (!f || !effect) return nullptr;
    for (const auto &slot : f->common_params) {
        if (slot.effect == effect) return &slot.params;
    }
    int slot_index = -1;
    for (int i = 0; i < 3; ++i) {
        if (!f->common_params[i].effect) {
            slot_index = i;
            break;
        }
    }
    if (slot_index < 0) {
        f->common_params[2] = f->common_params[1];
        f->common_params[1] = f->common_params[0];
        slot_index = 0;
    }
    auto &slot = f->common_params[slot_index];
    slot = {};
    slot.effect = effect;
    auto *mut_f = const_cast<Compositor *>(f);
    const auto resolve = [&](const char *name) {
        return effect == mut_f->effect ? shader_parameter(mut_f, name) : gs_effect_get_param_by_name(effect, name);
    };
    auto &p = slot.params;
#define GLOWBOX_RESOLVE_COMMON_PARAM(name) p.name = resolve(#name);
    GLOWBOX_COMMON_EFFECT_PARAMS(GLOWBOX_RESOLVE_COMMON_PARAM)
#undef GLOWBOX_RESOLVE_COMMON_PARAM
    return &slot.params;
}

void bind_spotlight(Compositor *f, gs_effect_t *effect, gs_texture_t *fallback) {
    const auto *p = cached_effect_params(f, effect);
    if (!p) return;
    auto *participation = atmosphere_participation_mask(f);
    gs_effect_set_bool(p->atmosphere_has_participation, participation != nullptr);
    gs_effect_set_texture(p->atmosphere_participation, participation ? participation : fallback);
    gs_effect_set_bool(p->spotlight_shadow_field_ready, f->shadow_field_ready);
    gs_effect_set_texture(p->spotlight_shadow_field, f->shadow_field_ready
        ? gs_texrender_get_texture(f->shadow_field[0]) : fallback);
    gs_effect_set_float(p->spotlight_amount, f->lighting.spotlight_amount);
    gs_effect_set_float(p->spotlight_surface, f->lighting.spotlight_surface);
    gs_effect_set_float(p->rays_detail, f->lighting.rays_detail);
    gs_effect_set_float(p->scene_light_type, f->lighting.light_type);
    gs_effect_set_float(p->ray_width, f->lighting.ray_width);
    gs_effect_set_float(p->leaf_shadow_variation, f->lighting.leaf_shadow_variation);
    gs_effect_set_float(p->leaf_bottom_fade, f->lighting.leaf_bottom_fade);
    gs_effect_set_float(p->leaf_variation, f->lighting.leaf_variation);
    gs_effect_set_float(p->leaf_shadow_level, f->lighting.leaf_shadow_level);
    gs_effect_set_float(p->leaf_edge_amount, f->lighting.leaf_edge_amount);

    gs_effect_set_float(p->pattern_size, f->lighting.pattern_size);
    gs_effect_set_float(p->pattern_amount, f->lighting.pattern_amount);
    gs_effect_set_float(p->motion_drift, f->lighting.motion_drift);
    gs_effect_set_float(p->motion_opposing, f->lighting.motion_opposing);
    gs_effect_set_float(p->motion_fading, f->lighting.motion_fading);
    gs_effect_set_float(p->light_coverage, f->lighting.light_coverage);
    gs_effect_set_float(p->light_opacity, f->lighting.light_opacity);
    gs_effect_set_float(p->light_energy, f->lighting.light_type==1 ? f->lighting.lightwash_intensity : std::max(0.f,std::exp2(f->lighting.spotlight_brightness)-1.f));
    // Frame-clock time is shared by normal rendering and Move endpoint replay.
    const double seconds=light_animation_seconds();
    gs_effect_set_float(p->ray_time, (float)(seconds*f->lighting.ray_movement+f->lighting.ray_time_offset));
    vec2 travel={-std::sin(f->lighting.spotlight_direction*.01745329252f),std::cos(f->lighting.spotlight_direction*.01745329252f)};
    gs_effect_set_vec2(p->light_travel, &travel);
    gs_effect_set_float(p->rays_amount, f->rays_ready ? f->lighting.rays_amount : 0.f);
    gs_effect_set_texture(p->rays_field, f->rays_ready ? gs_texrender_get_texture(f->rays_field) : fallback);
    gs_effect_set_float(p->subject_depth, f->subject_depth);
    const vec2 view_offset = {f->view.x, f->view.y};
    gs_effect_set_vec2(p->scene_view_offset, &view_offset);
    gs_effect_set_float(p->spotlight_plane_scale, spotlight_plane_scale(f));
    gs_effect_set_float(p->shadow_scale, f->shadow_size);
    gs_effect_set_float(p->shadow_softness, f->shadow_softness);
    gs_effect_set_float(p->shadow_follow, f->shadow_follow ? f->lighting.spotlight_amount : 0.f);
    const float angle = f->shadow_angle * .01745329252f;
    vec2 offset = {std::sin(angle)*f->shadow_distance, -std::cos(angle)*f->shadow_distance};
    gs_effect_set_vec2(p->shadow_offset, &offset);
    gs_effect_set_vec2(p->shadow_pivot, &f->shadow_pivot);
    vec2 position = {f->lighting.spotlight_x, f->lighting.spotlight_y};
    vec2 canvas = {(float)f->width, (float)f->height};
    gs_effect_set_vec2(p->spotlight_position, &position);
    gs_effect_set_vec2(p->spotlight_canvas, &canvas);
    gs_effect_set_float(p->spotlight_size, f->lighting.spotlight_size);
    const auto emitter=spotlight_emitter_position(f,canvas.x/std::max(canvas.y,1.f));
    const float tilt=f->lighting.spotlight_tilt*.01745329252f;
    const float direction=f->lighting.spotlight_direction*.01745329252f;
    vec3 axis;vec3_set(&axis,-std::sin(tilt)*std::sin(direction),std::sin(tilt)*std::cos(direction),-std::cos(tilt));
    gs_effect_set_vec2(p->spotlight_emitter, &emitter);
    gs_effect_set_vec3(p->spotlight_axis, &axis);
    gs_effect_set_float(p->spotlight_height, 2.f*std::max(.01f,f->lighting.spotlight_size));
    gs_effect_set_float(p->spotlight_falloff, f->lighting.spotlight_falloff);
    gs_effect_set_bool(p->spotlight_source_overrides, f->has_spotlight_overrides && f->source_spotlight_mask);
    gs_effect_set_bool(p->spotlight_has_blended, f->has_blended_items);
    gs_effect_set_texture(p->spotlight_source_mask, f->source_spotlight_mask
        ? gs_texrender_get_texture(f->source_spotlight_mask) : fallback);
    gs_effect_set_float(p->spotlight_softness, f->lighting.spotlight_softness);
    gs_effect_set_float(p->spotlight_brightness, f->lighting.spotlight_brightness);
    gs_effect_set_float(p->spotlight_darkness, f->lighting.spotlight_darkness);
    vec3 leaf_color;
    vec3_set(&leaf_color, color::decode(f->lighting.leaf_shadow_color.x),
             color::decode(f->lighting.leaf_shadow_color.y),
             color::decode(f->lighting.leaf_shadow_color.z));
    gs_effect_set_vec3(p->leaf_shadow_color, &leaf_color);
    vec3_set(&leaf_color, color::decode(f->lighting.leaf_tint.x),
             color::decode(f->lighting.leaf_tint.y), color::decode(f->lighting.leaf_tint.z));
    gs_effect_set_vec3(p->leaf_tint, &leaf_color);
    vec3 color;
    vec3_set(&color, color::decode(f->lighting.spotlight_color.x),
             color::decode(f->lighting.spotlight_color.y), color::decode(f->lighting.spotlight_color.z));
    gs_effect_set_vec3(p->spotlight_edge_color, &color);
    vec3_set(&color, color::decode(f->lighting.spotlight_light_color.x),
             color::decode(f->lighting.spotlight_light_color.y),
             color::decode(f->lighting.spotlight_light_color.z));
    gs_effect_set_vec3(p->spotlight_light_color, &color);
    auto *mask = f->subject_mask ? gs_texrender_get_texture(f->subject_mask) : nullptr;
    gs_effect_set_bool(p->spotlight_has_subject, f->layered && mask);
    gs_effect_set_texture(p->spotlight_mask, mask ? mask : fallback);
    gs_effect_set_float(p->spotlight_shadow, f->layered && mask ? f->shadow_amount : 0.f);
    bind_leaf_canopy(f,effect,fallback);
}
bool prepare_spotlight_shadow(Compositor *f, gs_texture_t *original) {
    f->shadow_field_ready=false;
    if (f->lighting.light_type>0.5f || !f->layered || f->lighting.spotlight_amount<=0 || f->lighting.spotlight_surface<=0 || f->shadow_amount<=0 || !f->shadow_follow) {
        for(auto *&target : f->shadow_field){gs_texrender_destroy(target);target=nullptr;}
        return true;
    }
    // Depth animation must not resize the shadow buffer.

    const float plane=1.f+(spotlight_plane_scale(f)-1.f)*std::clamp(f->lighting.spotlight_amount,0.f,1.f);
    const float sigma=.05f*f->shadow_softness*(1.f/plane-1.f);
    const uint32_t h=std::min(f->height,270u);
    const uint32_t w=std::max(1u,(uint32_t)((uint64_t)f->width*h/f->height));
    for (auto *&target : f->shadow_field) {
        if (!target) target=gs_texrender_create(GS_RGBA,GS_ZS_NONE);
        if (!target) return false;
    }
    bind_spotlight(f,f->effect,original);
    vec2 texel={1.f/w,1.f/h};
    gs_effect_set_vec2(shader_parameter(f,"shadow_capture_texel"),&texel);
    if (!render_pass(f,f->shadow_field[0],original,w,h,"SpotlightShadowCapture")) return false;
    for (int axis=0;axis<2;++axis) {
        auto *input=gs_texrender_get_texture(f->shadow_field[axis]);
        vec2 step={axis==0?1.f/w:0.f,axis==1?1.f/h:0.f};
        gs_effect_set_vec2(shader_parameter(f,"shadow_blur_step"),&step);
        gs_effect_set_float(shader_parameter(f,"shadow_blur_sigma"),std::max(.5f,sigma*h));
        gs_effect_set_texture(shader_parameter(f,"shadow_blur_input"),input);
        if (!render_pass(f,f->shadow_field[1-axis],input,w,h,"SpotlightShadowBlur")) return false;
    }
    f->shadow_field_ready=true;
    return true;
}

bool render_pass(Compositor *f, gs_texrender_t *dest, gs_texture_t *input, uint32_t w, uint32_t h,
                 const char *technique) {
    gs_texrender_reset(dest);
    if (!gs_texrender_begin(dest, w, h))
        return false;
    gs_ortho(0, (float)w, 0, (float)h, -100, 100);
    gs_effect_set_texture(shader_parameter(f, "image"), input);
    while (gs_effect_loop(f->effect, technique))
        gs_draw_sprite(input, 0, w, h);
    gs_texrender_end(dest);
    return true;
}
// Copy only the 1x1 smoothed colour, not scene images or settings. Called at
// transition boundaries so the destination continues from the visible history.
bool copy_color_match_history(Compositor *from, Compositor *to) {
    auto *sample = from->color_sample ? gs_texrender_get_texture(from->color_sample) : nullptr;
    if (!sample || !to->effect || !to->color_sample) return true;
    gs_blend_state_push();
    gs_blend_op(GS_BLEND_OP_ADD);
    gs_blend_function(GS_BLEND_ONE, GS_BLEND_ZERO);
    const bool previous_srgb = gs_framebuffer_srgb_enabled();
    gs_enable_framebuffer_srgb(false);
    const bool ok = render_pass(to, to->color_sample, sample, 1, 1, "Copy");
    gs_enable_framebuffer_srgb(previous_srgb);
    gs_blend_state_pop();
    if (!ok) return false;
    to->color_sample_elapsed = from->color_sample_elapsed;
    return true;
}
bool sample_color_reference(Compositor *f, gs_texture_t *fallback) {
    gs_texture_t *input = fallback;
    auto *reference = acquire_color_reference(f);
    // Receiving scene effects and supplying a reference image are independent choices.
    if (reference) {
        const gs_color_space preferred[] = {GS_CS_SRGB};
        uint32_t w = obs_source_get_width(reference), h = obs_source_get_height(reference);
        const bool safe = source_reference_is_safe(reference, f->source);
        const bool sdr = obs_source_get_color_space(reference, 1, preferred) == GS_CS_SRGB;
        if (safe && w && h && sdr) {
            f->reference_failure_signature.clear();
            gs_texrender_reset(f->reference_render);
            if (gs_texrender_begin(f->reference_render, 112, 60)) {
                vec4 clear;
                vec4_zero(&clear);
                gs_clear(GS_CLEAR_COLOR, &clear, 0, 0);
                gs_ortho(0, (float)w, 0, (float)h, -100, 100);
                gs_blend_state_push();
                gs_blend_op(GS_BLEND_OP_ADD);
                gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
                f->sampling_reference = true;
                obs_source_video_render(reference);
                f->sampling_reference = false;
                gs_blend_state_pop();
                gs_texrender_end(f->reference_render);
                input = gs_texrender_get_texture(f->reference_render);
            }
        } else if (!safe || !sdr) {
            const char *ref_name = obs_source_get_name(reference);
            const char *reason = !safe ? "is recursive or unavailable" : "uses HDR or non-SDR color space";
            const std::string sig = std::string(ref_name ? ref_name : "") + "|" + reason;
            if (f->reference_failure_signature != sig) {
                auto *parent = f->source ? obs_filter_get_parent(f->source) : nullptr;
                const char *scene_name = parent ? obs_source_get_name(parent) : nullptr;
                blog(LOG_WARNING, "[Glowbox] Scene '%s': Color Match reference '%s' %s, using Scene Background",
                     scene_name && *scene_name ? scene_name : "unknown",
                     ref_name && *ref_name ? ref_name : "unknown", reason);
                f->reference_failure_signature = sig;
            }
        }
        obs_source_release(reference);
    } else {
        f->reference_failure_signature.clear();
    }
    bool history = gs_texrender_get_texture(f->color_sample) != nullptr;
    if (history)
        history =
            render_pass(f, f->color_sample_history, gs_texrender_get_texture(f->color_sample), 1, 1, "Copy");
    gs_effect_set_texture(shader_parameter(f, "average_previous"),
                          history ? gs_texrender_get_texture(f->color_sample_history) : input);
    gs_effect_set_float(shader_parameter(f, "average_response"),
                        history ? 1.f - std::exp(-10.f * f->color_sample_elapsed) : 1.f);
    bool ok = render_pass(f, f->color_sample, input, 1, 1, "Average");
    f->color_sample_elapsed = ok ? 0.f : .1f;
    return ok;
}
bool compositor_neutral(const Compositor *f) {
    bool neutral_color = f->exposure_gain == 1 && f->contrast == 1 && f->saturation == 1 && f->brightness == 0 &&
                         f->color_match_strength == 0 && f->color_filter.x == 1 && f->color_filter.y == 1 &&
                         f->color_filter.z == 1;
    bool neutral_screen = f->screen_mode == 0 || f->screen_opacity == 0;
    bool neutral_lightwash = f->lighting.lightwash_size == 0 || f->lighting.lightwash_intensity == 0 || f->lighting.lightwash_opacity == 0;
    return !f->atmosphere_morph &&
           !atmosphere_features(obs_scene_from_source(obs_filter_get_parent(f->source)), f->lighting).active && !scene_view_active(f->view) && ((!f->wants_layers || (f->subject_exposure_gain == 1 && f->background_exposure_gain == 1)) &&
         neutral_screen && neutral_color && neutral_lightwash && f->lighting.spotlight_amount == 0 && f->shadow_amount == 0 && !reactive_requested(f) &&
         (!f->rim_enabled || f->rim_opacity == 0 || !f->wants_layers)) &&
        !scene_has_source_treatment(obs_scene_from_source(obs_filter_get_parent(f->source)));
}

static void sync_group_child_warning(Compositor *f,
                                       const std::vector<std::pair<std::string, std::string>> &controls) {
    std::vector<std::string> entries;
    entries.reserve(controls.size());
    for (const auto &pair : controls)
        entries.push_back("'" + pair.second + "' inside '" + pair.first + "'");
    std::sort(entries.begin(), entries.end());
    entries.erase(std::unique(entries.begin(), entries.end()), entries.end());
    std::string signature;
    for (size_t i = 0; i < entries.size(); ++i) {
        if (i)
            signature += ", ";
        signature += entries[i];
    }
    if (signature == f->group_child_controls_signature)
        return;
    f->group_child_controls_signature = signature;
    if (!signature.empty()) {
        auto *parent = f->source ? obs_filter_get_parent(f->source) : nullptr;
        const char *scene_name = parent ? obs_source_get_name(parent) : nullptr;
        blog(LOG_WARNING,
             "[Glowbox] Scene '%s': Source Controls on item(s) inside OBS Group (%s) are ignored. Move Source Controls onto the Group source instead",
             scene_name && *scene_name ? scene_name : "unknown", signature.c_str());
    }
}

static std::string describe_pipeline_stage(const char *stage) {
    if (!stage)
        return "scene rendering failed";
    if (!strcmp(stage, "sample_background_color"))
        return "Background color sampling failed. Retrying automatically.";
    if (!strcmp(stage, "sample_color_reference"))
        return "Color reference sampling failed. Check the OBS log for details.";
    if (!strcmp(stage, "sample_reactive_light"))
        return "Reactive lighting analysis failed. Check the OBS log for details.";
    if (!strcmp(stage, "base_texrender"))
        return "Could not capture the base scene frame. Check the OBS log for details.";
    if (!strcmp(stage, "prepare_exclusions"))
        return "Source exclusion capture failed. Check the OBS log for details.";
    if (!strcmp(stage, "prepare_source_reactive_mask"))
        return "Reactive source mask capture failed. Check the OBS log for details.";
    if (!strcmp(stage, "render_effect_pipeline"))
        return "Glowbox lighting pipeline failed. Check the OBS log for details.";
    if (!strcmp(stage, "draw_final_stages"))
        return "Glowbox failed during final output stage. Check the OBS log for details.";
    return "Glowbox failed during scene rendering. Check the OBS log for details.";
}

static bool lighting_values_equal(const LightingValues &a, const LightingValues &b) {
    return a.canopy_coverage == b.canopy_coverage && a.canopy_curve == b.canopy_curve &&
           a.canopy_forks == b.canopy_forks && a.canopy_clumping == b.canopy_clumping &&
           a.canopy_leaf_size == b.canopy_leaf_size && a.canopy_seed == b.canopy_seed &&
           a.canopy_scale == b.canopy_scale && a.canopy_rotation == b.canopy_rotation &&
           a.lightwash_type == b.lightwash_type && a.lightwash_size == b.lightwash_size &&
           a.lightwash_intensity == b.lightwash_intensity && a.lightwash_angle == b.lightwash_angle &&
           a.lightwash_opacity == b.lightwash_opacity &&
           a.lightwash_color.x == b.lightwash_color.x && a.lightwash_color.y == b.lightwash_color.y &&
           a.lightwash_color.z == b.lightwash_color.z && a.lightwash_color.w == b.lightwash_color.w &&
           a.spotlight_amount == b.spotlight_amount && a.spotlight_x == b.spotlight_x &&
           a.spotlight_y == b.spotlight_y && a.spotlight_size == b.spotlight_size &&
           a.spotlight_softness == b.spotlight_softness && a.spotlight_tilt == b.spotlight_tilt &&
           a.spotlight_direction == b.spotlight_direction && a.spotlight_falloff == b.spotlight_falloff &&
           a.spotlight_brightness == b.spotlight_brightness && a.spotlight_darkness == b.spotlight_darkness &&
           a.spotlight_color.x == b.spotlight_color.x && a.spotlight_color.y == b.spotlight_color.y &&
           a.spotlight_color.z == b.spotlight_color.z && a.spotlight_color.w == b.spotlight_color.w &&
           a.spotlight_light_color.x == b.spotlight_light_color.x &&
           a.spotlight_light_color.y == b.spotlight_light_color.y &&
           a.spotlight_light_color.z == b.spotlight_light_color.z &&
           a.spotlight_light_color.w == b.spotlight_light_color.w &&
           a.rays_amount == b.rays_amount && a.rays_detail == b.rays_detail &&
           a.spotlight_surface == b.spotlight_surface && a.leaf_time_offset == b.leaf_time_offset &&
           a.ray_time_offset == b.ray_time_offset && a.light_type == b.light_type &&
           a.ray_width == b.ray_width && a.ray_movement == b.ray_movement &&
           a.leaf_shadow_variation == b.leaf_shadow_variation && a.leaf_bottom_fade == b.leaf_bottom_fade &&
           a.leaf_softness == b.leaf_softness && a.leaf_depth == b.leaf_depth &&
           a.leaf_speed == b.leaf_speed && a.leaf_sway == b.leaf_sway &&
           a.leaf_shimmer == b.leaf_shimmer && a.leaf_variation == b.leaf_variation &&
           a.leaf_shadow_level == b.leaf_shadow_level && a.leaf_edge_amount == b.leaf_edge_amount &&
           a.leaf_shadow_color.x == b.leaf_shadow_color.x && a.leaf_shadow_color.y == b.leaf_shadow_color.y &&
           a.leaf_shadow_color.z == b.leaf_shadow_color.z && a.leaf_shadow_color.w == b.leaf_shadow_color.w &&
           a.leaf_tint.x == b.leaf_tint.x && a.leaf_tint.y == b.leaf_tint.y &&
           a.leaf_tint.z == b.leaf_tint.z && a.leaf_tint.w == b.leaf_tint.w &&
           a.light_pattern == b.light_pattern && a.pattern_size == b.pattern_size &&
           a.pattern_amount == b.pattern_amount && a.motion_drift == b.motion_drift &&
           a.motion_opposing == b.motion_opposing && a.motion_fading == b.motion_fading &&
           a.light_coverage == b.light_coverage && a.light_opacity == b.light_opacity;
}
static bool scene_view_equal(const SceneView &a, const SceneView &b) {
    return a.x == b.x && a.y == b.y;
}

// At most one scratch target. The last stage draws directly into OBS, earlier
// stages ping-pong with final_capture. Disabled effects allocate/run no passes.
static bool draw_final_stages(Compositor *f,gs_texture_t *original) {
    const char *stages[5];int count=0;
    if(f->has_exclusions)stages[count++]="ExclusionComposite";
    if(f->bounded_reactive && f->reactive_ready && f->reactive_lighting_active)stages[count++]="FinalReactive";
    if(f->rays_ready && f->lighting.rays_amount>0)stages[count++]="FinalRays";
    if(atmosphere_has_protected(f))stages[count++]="ProtectedAtmosphere";
    const bool post_protected = f->has_post_protected && f->post_protected_mirror;
    if (post_protected)
        stages[count++] = "PostProtected";
    auto *input=gs_texrender_get_texture(f->final_capture);
    for(int i=0;i<count;++i) {
        if (!strcmp(stages[i], "PostProtected")) {
            auto *&compose = (i % 2 == 0) ? f->final_scratch : f->final_capture;
            if (!compose)
                compose = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
            if (!compose)
                return false;
            gs_texrender_reset(compose);
            if (!gs_texrender_begin(compose, f->width, f->height))
                return false;
            vec4 zero{};
            gs_clear(GS_CLEAR_COLOR, &zero, 0, 0);
            gs_ortho(0, (float)f->width, 0, (float)f->height, -100, 100);
            gs_blend_state_push();
            gs_blend_op(GS_BLEND_OP_ADD);
            gs_blend_function(GS_BLEND_ONE, GS_BLEND_ZERO);
            gs_effect_set_texture(shader_parameter(f, "image"), input);
            while (gs_effect_loop(f->effect, "Copy"))
                gs_draw_sprite(input, 0, f->width, f->height);
            gs_blend_state_pop();
            f->rendering_layers = true;
            draw_compositor_scene(f, f->post_protected_mirror);
            f->rendering_layers = false;
            gs_texrender_end(compose);
            if (f->scene_capture_failed)
                return false;
            auto *composed_tex = gs_texrender_get_texture(compose);
            gs_blend_state_push();
            gs_blend_op(GS_BLEND_OP_ADD);
            gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
            gs_effect_set_texture(shader_parameter(f, "image"), composed_tex);
            while (gs_effect_loop(f->effect, "Copy"))
                gs_draw_sprite(composed_tex, 0, f->width, f->height);
            gs_blend_state_pop();
            continue;
        }
        const bool intermediate=i+1<count;
        auto *&target=(i%2==0)?f->final_scratch:f->final_capture;
        if(intermediate) {
            if(!target)target=gs_texrender_create(GS_RGBA,GS_ZS_NONE);
            if(!target)return false;
            gs_texrender_reset(target);
            if(!gs_texrender_begin(target,f->width,f->height))return false;
            gs_ortho(0,(float)f->width,0,(float)f->height,-100,100);
            gs_blend_state_push();gs_blend_op(GS_BLEND_OP_ADD);gs_blend_function(GS_BLEND_ONE,GS_BLEND_ZERO);
        }
        if (!strcmp(stages[i], "ProtectedAtmosphere")) {
            if (!draw_protected_atmosphere(f, input)) {
                if (intermediate) {
                    gs_blend_state_pop();
                    gs_texrender_end(target);
                }
                return false;
            }
        } else if (i == 0 && f->has_exclusions) draw_exclusion_output(f, original, input);
        else {
            bind_reactive_controls(f,f->effect,original);
            bind_spotlight(f,f->effect,original);
            gs_effect_set_bool(shader_parameter(f,"bounded_enabled"),f->bounded_reactive && f->reactive_ready && f->reactive_lighting_active);
            gs_effect_set_bool(shader_parameter(f,"final_has_exclusions"),f->has_exclusions);
            auto *coverage = atmosphere_output(f);
            gs_effect_set_bool(shader_parameter(f,"final_has_atmosphere_alpha"), coverage != nullptr);
            gs_effect_set_texture(shader_parameter(f,"final_atmosphere_alpha"), coverage ? coverage : input);
            auto *particles = atmosphere_reactive_mask(f);
            gs_effect_set_bool(shader_parameter(f,"bounded_has_atmosphere"), particles != nullptr);
            gs_effect_set_texture(shader_parameter(f,"bounded_atmosphere"), particles ? particles : input);
            // Protection coverage also supplies participation when no overrides exist.
            if(f->has_exclusions)gs_effect_set_texture(shader_parameter(f,"bounded_overrides"),
                gs_texrender_get_texture(f->protection_mask));
            gs_effect_set_texture(shader_parameter(f,"image"),input);
            while(gs_effect_loop(f->effect,stages[i]))gs_draw_sprite(input,0,f->width,f->height);
        }
        if(intermediate) {
            gs_blend_state_pop();gs_texrender_end(target);
            input=gs_texrender_get_texture(target);
        }
    }
    if(count<=1 && !post_protected){gs_texrender_destroy(f->final_scratch);f->final_scratch=nullptr;}
    return true;
}

void render_filter(void *data, gs_effect_t *) {
    auto *f = (Compositor *)data;
    auto *raw_target = obs_filter_get_target(f->source);
    auto *parent = obs_filter_get_parent(f->source);
    auto *target = effective_filter_target(f->source);
    if (raw_target && target && parent && !f->effect && (f->support_pending || f->support_failed) && !f->sampling_reference && !f->rendering_layers) {
        if (!ensure_support_effect(f)) {
            if (f->support_failed)
                set_runtime_status(f, "Glowbox Compositor shader failed to load. Check the OBS log for details.");
            else if (f->support_pending)
                set_runtime_status(f, "Preparing Glowbox shaders...");
            obs_source_skip_video_filter(f->source);
            if (!f->scene_capture_callback) draw_shader_preparation(obs_source_get_base_width(target), obs_source_get_base_height(target), f->support_failed);
            return;
        }
    }
    if (!raw_target || !target || !parent || f->sampling_reference || f->rendering_layers) {
        obs_source_skip_video_filter(f->source);
        return;
    }
    if (source_protection(parent) != SourceProtection::None) {
        if (!f->scene_excluded_logged) {
            const char *scene_name = obs_source_get_name(parent);
            blog(LOG_INFO, "[Glowbox] Scene '%s' is excluded from Glowbox Compositor via Source Controls",
                 scene_name && *scene_name ? scene_name : "unknown");
            f->scene_excluded_logged = true;
        }
        f->hdr_failure_logged = false;
        f->composition_failure_signature.clear();
        f->pipeline_failure_stage.clear();
        f->final_capture_failure_stage.clear();
        f->mask_failure_signature.clear();
        f->reactive_failure_signature.clear();
        f->reference_failure_signature.clear();
        f->mask_failure_logged = false;
        f->sample_failure_logged = false;
        if (f->mirror)
            clear_mirror(f);
        f->layered = false;
        f->processed = false;
        set_runtime_status(f, "This scene is excluded from Glowbox via Source Controls.");
        obs_source_skip_video_filter(f->source);
        return;
    }
    f->scene_excluded_logged = false;
    if (!f->effect) {
        if (f->support_failed || shader_preparation_state() == ShaderPreparation::Failed)
            set_runtime_status(f, "Glowbox Compositor shader failed to load. Check the OBS log for details.");
        obs_source_skip_video_filter(f->source);
        return;
    }
    SceneLightScope scene_light(f,obs_scene_from_source(parent));
    if (f->reactive_capture && !reactive_requested(f))
        release_reactive_buffers(f);
    // A scene transform or Light property can change without updating this filter.
    if (!f->scene_capture_callback && (f->lighting.spotlight_amount > 0 || scene_view_active(f->view)) &&
        (!f->has_rendered_this_tick || !lighting_values_equal(f->lighting, f->last_rendered_lighting) ||
         !scene_view_equal(f->view, f->last_rendered_view)))
        f->processed = false;
    if (!f->scene_capture_callback && compositor_neutral(f)) {
        // Only a top-level neutral bypass may retire the private layers. Nested
        // sampling/render callbacks above must keep the active mirror intact.
        clear_mirror(f);
        destroy_atmosphere(f);
        destroy_leaf_canopy(f);
        release_native_targets(f);
        gs_texrender_destroy(f->final_capture);f->final_capture=nullptr;
        gs_texrender_destroy(f->final_scratch);f->final_scratch=nullptr;
        release_exclusion_buffers(f);
        gs_texrender_destroy(f->source_emission);f->source_emission=nullptr;
        gs_texrender_destroy(f->rim_boundary_mask);f->rim_boundary_mask=nullptr;f->rim_boundary_ready=false;
        for (auto *&field : f->shadow_field) {
            gs_texrender_destroy(field);
            field = nullptr;
        }
        f->shadow_field_ready=false;
        gs_texrender_destroy(f->rays_field);f->rays_field=nullptr;f->rays_ready=false;
        f->layered = false;
        f->processed = false;
        f->hdr_failure_logged = false;
        f->composition_failure_signature.clear();
        f->pipeline_failure_stage.clear();
        f->final_capture_failure_stage.clear();
        f->mask_failure_signature.clear();
        f->reactive_failure_signature.clear();
        f->reference_failure_signature.clear();
        f->mask_failure_logged = false;
        f->sample_failure_logged = false;
        f->scene_excluded_logged = false;
        f->native_init_failure_logged = false;
        f->group_child_controls_signature.clear();
        if (!f->pending_atmosphere_handoffs.empty()) {
            const uint64_t now_ns = os_gettime_ns();
            for (auto it = f->pending_atmosphere_handoffs.begin();
                 it != f->pending_atmosphere_handoffs.end();) {
                if (now_ns - it->second.created_ns > 500000000ULL)
                    it = f->pending_atmosphere_handoffs.erase(it);
                else
                    ++it;
            }
        }
        if (!f->sampling_reference && !f->rendering_layers)
            set_runtime_status(f, {});
        obs_source_skip_video_filter(f->source);
        return;
    }
    const gs_color_space preferred[] = {GS_CS_SRGB};
    if (obs_source_get_color_space(target, 1, preferred) != GS_CS_SRGB) {
        if (!f->hdr_failure_logged) {
            const char *scene_name = obs_source_get_name(parent);
            blog(LOG_WARNING, "[Glowbox] Scene '%s' uses HDR or non-SDR color space, Glowbox Compositor skipped",
                 scene_name && *scene_name ? scene_name : "unknown");
            f->hdr_failure_logged = true;
        }
        f->composition_failure_signature.clear();
        f->pipeline_failure_stage.clear();
        f->final_capture_failure_stage.clear();
        f->mask_failure_signature.clear();
        f->reactive_failure_signature.clear();
        f->reference_failure_signature.clear();
        f->mask_failure_logged = false;
        f->sample_failure_logged = false;
        if (f->mirror)
            clear_mirror(f);
        f->layered = false;
        f->processed = false;
        set_runtime_status(f, "Glowbox currently supports SDR scenes only.");
        obs_source_skip_video_filter(f->source);
        return;
    }
    f->hdr_failure_logged = false;
    uint32_t w = obs_source_get_base_width(target), h = obs_source_get_base_height(target);
    if (!w || !h) {
        obs_source_skip_video_filter(f->source);
        return;
    }
    if (w != f->width || h != f->height)
        f->processed = false;
    f->width = w;
    f->height = h;
    f->native_active = prepare_native_renderer(f);
    if (!f->native_active) {
        set_runtime_status(f, "Glowbox renderer failed to initialize. Check the OBS log for details.");
        obs_source_skip_video_filter(f->source);
        return;
    }
    gs_blend_state_push();
    bool previous_srgb = gs_framebuffer_srgb_enabled();
    gs_enable_framebuffer_srgb(false);
    gs_blend_op(GS_BLEND_OP_ADD);
    gs_blend_function(GS_BLEND_ONE, GS_BLEND_ZERO);
    bool success = true;
    bool capture_requested = false;
    bool composition_degraded = false;
    const bool ran_composition = !f->processed;
    if (!f->processed) {
        reset_atmosphere(f);
        if(++f->composition_epoch==0)++f->composition_epoch;
        auto *scene = obs_scene_from_source(parent);
        const auto features = scene_features(scene, f->move_policy_overrides.empty() ? nullptr : &f->move_policy_overrides);
        sync_group_child_warning(f, features.group_child_controls);
        const auto particles = atmosphere_features(scene, f->lighting);
        const bool morph_active = f->atmosphere_morph &&
                                  f->atmosphere_morph->settings.count > 0 &&
                                  f->atmosphere_morph->settings.opacity > 0;
        const bool dust_active = particles.active || morph_active;
        f->reactive_lighting_active = reactive_lighting_requested(f, features.reactive || particles.reactive);
        const bool exclusions=features.exclusions;
        f->has_screen_overrides=features.screen;
        f->has_reactive_overrides=features.reactive_overrides;
        f->has_spotlight_overrides=((f->lighting.spotlight_amount>0 || dust_active) && features.light) ||
            (f->lighting.spotlight_amount>0 && f->lighting.rays_amount>0 && features.rays) || (f->lighting.rays_amount>0 && exclusions);
        if (!exclusions && f->has_exclusions)
            release_exclusion_buffers(f);
        f->has_exclusions = exclusions;
        f->has_spill = false;
        f->composition_failure = target != parent ? "another active filter precedes composition" : nullptr;
        f->composition_failure_item_id = 0;
        f->composition_failure_blend_mode = 0;
        f->composition_issues.clear();
        if (!dust_active) destroy_atmosphere(f);
        const bool composition_required = dust_active || scene_view_active(f->view) || f->has_exclusions ||
                                          f->has_screen_overrides || f->has_spotlight_overrides || features.treatment;
        capture_requested = composition_required || f->scene_capture_callback ||
                            f->wants_layers || reactive_requested(f) || dust_active;
        f->layered = capture_requested && target == parent && sync_mirror(f, scene, &features, dust_active);
        if (f->scene_capture_callback && capture_requested && !f->layered) {
            success = false;
            f->scene_capture_failed = true;
        }
        if ((composition_required || (capture_requested && !f->scene_capture_callback)) && !f->layered) {
            const char *scene_name = obs_source_get_name(parent);
            std::string status_summary;
            std::string failure_signature;
            if (target != parent) {
                std::vector<std::string> blockers = preceding_video_filter_names(parent, f->source);
                std::string joined;
                for (size_t i = 0; i < blockers.size(); ++i) {
                    if (i)
                        joined += ", ";
                    joined += blockers[i];
                }
                failure_signature = std::string(composition_required ? "filter_full:" : "filter_layer:") + joined;
                if (f->composition_failure_signature != failure_signature) {
                    blog(LOG_WARNING,
                         "[Glowbox] Scene '%s' %s unavailable: active filter(s) above Glowbox (%s)%s",
                         scene_name && *scene_name ? scene_name : "unknown",
                         composition_required ? "composition" : "layered Subject lighting",
                         joined.empty() ? "unknown" : joined.c_str(),
                         composition_required ? ", showing original scene" : ", layer effects skipped");
                }
                status_summary = joined.empty()
                    ? (composition_required
                           ? "Move Glowbox above active filters to enable scene composition."
                           : "Move Glowbox above active filters to enable Subject and layered effects.")
                    : "Move Glowbox above active filters (" + joined + ") to enable " +
                          (composition_required ? "scene composition." : "Subject and layered effects.");
            } else {
                std::string items_summary;
                failure_signature = std::string(composition_required ? "plan_full:" : "plan_layer:") +
                                    (f->composition_failure ? f->composition_failure : "none");
                for (size_t i = 0; i < f->composition_issues.size(); ++i) {
                    const auto &issue = f->composition_issues[i];
                    const char *mode = blend_mode_name(static_cast<obs_blending_type>(issue.blend_mode));
                    failure_signature += "|" + std::to_string(issue.item_id) + ":" +
                                         std::to_string(issue.blend_mode) + ":" + issue.detail;
                    if (i < 3) {
                        if (i)
                            items_summary += ", ";
                        items_summary += issue.item_name + " (" + mode + ")";
                    }
                }
                if (f->composition_issues.size() > 3)
                    items_summary += ", +" + std::to_string(f->composition_issues.size() - 3) + " more";
                const bool should_log = f->composition_failure_signature != failure_signature;
                if (should_log) {
                    for (const auto &issue : f->composition_issues) {
                        const char *mode = blend_mode_name(static_cast<obs_blending_type>(issue.blend_mode));
                        blog(LOG_WARNING,
                             "[Glowbox] Scene '%s' composition item '%s' (id %lld, blend %s): %s",
                             scene_name && *scene_name ? scene_name : "unknown",
                             issue.item_name.c_str(), (long long)issue.item_id, mode,
                             issue.detail.empty() ? "incompatible arrangement" : issue.detail.c_str());
                    }
                    blog(LOG_WARNING, "[Glowbox] Scene '%s' %s unavailable: %s%s",
                         scene_name && *scene_name ? scene_name : "unknown",
                         composition_required ? "composition" : "layered Subject lighting",
                         f->composition_failure ? f->composition_failure : "composition could not start",
                         composition_required ? ", showing original scene" : ", layer effects skipped");
                    if (f->composition_issues.empty() && f->composition_failure_item_id) {
                        auto *item = obs_scene_find_sceneitem_by_id(scene, f->composition_failure_item_id);
                        auto *item_src = item ? obs_sceneitem_get_source(item) : nullptr;
                        const char *item_name = item_src ? obs_source_get_name(item_src) : nullptr;
                        blog(LOG_WARNING, "[Glowbox] Scene '%s' item '%s' (id %lld), blend mode %s",
                             scene_name && *scene_name ? scene_name : "unknown",
                             item_name && *item_name ? item_name : "unavailable",
                             (long long)f->composition_failure_item_id,
                             blend_mode_name(static_cast<obs_blending_type>(f->composition_failure_blend_mode)));
                    }
                }
                if (composition_required) {
                    status_summary = items_summary.empty()
                        ? std::string("Scene composition unavailable: ") +
                              (f->composition_failure ? f->composition_failure : "composition could not start") + "."
                        : "Scene composition disabled by incompatible blend items: " + items_summary + ".";
                } else {
                    status_summary = items_summary.empty()
                        ? std::string("Subject and layered effects unavailable: ") +
                              (f->composition_failure ? f->composition_failure : "composition could not start") + "."
                        : "Subject and layered effects disabled by incompatible blend items: " + items_summary + ".";
                }
            }
            set_runtime_status(f, status_summary);
            f->composition_failure_signature = failure_signature;
            if (composition_required)
                success = false;
            else
                composition_degraded = true;
        } else if (f->layered) {
            f->composition_failure_signature.clear();
        }
        if (!f->layered && f->mirror)
            clear_mirror(f);
        if(!f->scene_capture_callback)update_rim_direction(f,f->layered?scene:nullptr);
        const bool needs_match = f->color_match_strength > 0 || particles.matching ||
            std::any_of(f->items.begin(), f->items.end(), [](const MirrorItem &item) {
                return item.view->treatment.color_match > 0 || item.view->treatment.match_override > 0;
            });
        const char *failed_stage = nullptr;
        if (f->layered && needs_match &&
            (f->color_sample_elapsed >= .1f || !gs_texrender_get_texture(f->color_sample))) {
            success = sample_background_color(f);
            if (success && f->sample_failure_logged) {
                f->sample_failure_logged = false;
                f->pipeline_failure_stage.clear();
                set_runtime_status(f, {});
            } else if (!success) {
                failed_stage = "sample_background_color";
            }
        }
        const bool source_reactive = f->layered && std::any_of(f->items.begin(), f->items.end(),
            [](const MirrorItem &item) { return item.view->treatment.reactive > 0; });
        if (success && source_reactive) {
            configure_layers(f, false);
            success = sample_reactive_light(f, gs_texrender_get_texture(f->base));
            if (!success)
                failed_stage = "sample_reactive_light";
        }
        gs_texrender_reset(f->base);
        success = success && gs_texrender_begin(f->base, w, h);
        if (!success && !failed_stage)
            failed_stage = "base_texrender";
        const bool had_mask_failure = f->mask_failure_logged;
        const std::string prev_mask_signature = f->mask_failure_signature;
        if (success) {
            vec4 clear;
            vec4_zero(&clear);
            gs_clear(GS_CLEAR_COLOR, &clear, 0, 0);
            gs_ortho(0, (float)w, 0, (float)h, -100, 100);
            uint32_t flags = obs_source_get_output_flags(target);
            if (f->layered) {
                configure_layers(f, false);
                f->rendering_layers = true;
                AtmosphereCapture atmosphere_capture(f, dust_active);
                draw_compositor_scene(f, f->mirror);
                f->rendering_layers = false;
            } else if (target == parent && !(flags & OBS_SOURCE_CUSTOM_DRAW) && !(flags & OBS_SOURCE_ASYNC))
                obs_source_default_render(parent);
            else
                obs_source_video_render(raw_target);
            gs_texrender_end(f->base);
            auto *original = gs_texrender_get_texture(f->base);
            if (success && !f->layered && f->color_match_strength > 0 &&
                (f->color_sample_elapsed >= .1f || !gs_texrender_get_texture(f->color_sample))) {
                success = sample_color_reference(f, original);
                if (!success)
                    failed_stage = "sample_color_reference";
            }
            if (success && f->has_exclusions) {
                success = prepare_exclusions(f);
                if (!success)
                    failed_stage = "prepare_exclusions";
            }
            if (success) {
                success = prepare_source_reactive_mask(f);
                if (!success)
                    failed_stage = "prepare_source_reactive_mask";
            }
            if (success && !source_reactive) {
                success = sample_reactive_light(f, original);
                if (!success)
                    failed_stage = "sample_reactive_light";
            }
            if (success) {
                success = render_effect_pipeline(f, f->has_exclusions
                                                  ? gs_texrender_get_texture(f->exclusion_input) : original);
                if (!success)
                    failed_stage = "render_effect_pipeline";
            }
            f->processed = success;
        }
        const bool mask_failure_reported_this_frame =
            !success && f->mask_failure_logged &&
            (!had_mask_failure || f->mask_failure_signature != prev_mask_signature ||
             (failed_stage && strcmp(failed_stage, "render_effect_pipeline") == 0));
        if (!success && failed_stage) {
            const bool is_sample = strcmp(failed_stage, "sample_background_color") == 0;
            if (is_sample) {
                if (!f->sample_failure_logged) {
                    const char *scene_name = obs_source_get_name(parent);
                    blog(LOG_WARNING,
                         "[Glowbox] Scene '%s' background color sampling failed (%u x %u), showing source and retrying next frame",
                         scene_name && *scene_name ? scene_name : "unknown", w, h);
                    f->sample_failure_logged = true;
                }
                set_runtime_status(f, "Background color sampling failed. Retrying automatically.");
            } else if (!mask_failure_reported_this_frame && f->pipeline_failure_stage != failed_stage) {
                const char *scene_name = obs_source_get_name(parent);
                blog(LOG_WARNING, "[Glowbox] Scene '%s' composition stage '%s' failed (%u x %u)",
                     scene_name && *scene_name ? scene_name : "unknown", failed_stage, w, h);
                f->pipeline_failure_stage = failed_stage;
                if (!composition_degraded)
                    set_runtime_status(f, describe_pipeline_stage(failed_stage));
            }
        }
    }
    gs_blend_state_pop();
    if (success && f->processed) {
        auto *original = gs_texrender_get_texture(f->base);
        auto *processed_input = f->has_exclusions ? gs_texrender_get_texture(f->exclusion_input) : original;
        const bool staged=atmosphere_has_protected(f) || f->has_exclusions || (f->bounded_reactive && f->reactive_ready && f->reactive_lighting_active) ||
                          (f->rays_ready && f->lighting.rays_amount>0) || (f->has_post_protected && f->post_protected_mirror);
        if(!staged) {
            gs_texrender_destroy(f->final_capture);f->final_capture=nullptr;
            gs_texrender_destroy(f->final_scratch);f->final_scratch=nullptr;
            f->final_capture_failure_stage.clear();
        }
        const char *final_stage_failed = nullptr;
        if (staged) {
            if (!f->final_capture)
                f->final_capture = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
            if (!f->final_capture) {
                success = false;
                final_stage_failed = "final_capture_create";
            } else {
                gs_texrender_reset(f->final_capture);
                success = gs_texrender_begin(f->final_capture, w, h);
                if (!success)
                    final_stage_failed = "final_capture_begin";
            }
            if (success) {
                gs_ortho(0, (float)w, 0, (float)h, -100, 100);
                gs_blend_state_push();
                gs_blend_op(GS_BLEND_OP_ADD);
                gs_blend_function(GS_BLEND_ONE, GS_BLEND_ZERO);
            } else if (final_stage_failed && f->final_capture_failure_stage != final_stage_failed) {
                const char *scene_name = obs_source_get_name(parent);
                blog(LOG_WARNING, "[Glowbox] Scene '%s' stage '%s' failed (%u x %u), showing original scene",
                     scene_name && *scene_name ? scene_name : "unknown", final_stage_failed, w, h);
                f->final_capture_failure_stage = final_stage_failed;
                if (!composition_degraded)
                    set_runtime_status(f, "Glowbox could not allocate final output target. Check the OBS log for details.");
            }
        }
        if (success && f->native_active) {
            draw_native_output(f, processed_input);
        }
        if (staged && success) {
            gs_blend_state_pop();
            gs_texrender_end(f->final_capture);
            success = draw_final_stages(f, original);
            if (!success && f->pipeline_failure_stage != "draw_final_stages") {
                const char *scene_name = obs_source_get_name(parent);
                blog(LOG_WARNING, "[Glowbox] Scene '%s' stage 'draw_final_stages' failed (%u x %u)",
                     scene_name && *scene_name ? scene_name : "unknown", w, h);
                f->pipeline_failure_stage = "draw_final_stages";
                if (!composition_degraded)
                    set_runtime_status(f, describe_pipeline_stage("draw_final_stages"));
            }
        }
    }
    gs_enable_framebuffer_srgb(previous_srgb);
    if (!success) {
        f->processed = false;
        obs_source_skip_video_filter(f->source);
    } else if (!f->sampling_reference && !f->rendering_layers && !f->scene_capture_callback && ran_composition) {
        f->last_rendered_lighting = f->lighting;
        f->last_rendered_view = f->view;
        f->has_rendered_this_tick = true;
        f->pipeline_failure_stage.clear();
        f->final_capture_failure_stage.clear();
        f->mask_failure_logged = false;
        f->mask_failure_signature.clear();
        f->sample_failure_logged = false;
        if (!composition_degraded)
            f->composition_failure_signature.clear();
        f->pending_atmosphere_handoffs.clear();
        if (atmosphere_has_failure(f)) {
            if (!composition_degraded)
                set_runtime_status(f, "Atmosphere rendering failed. Check the OBS log for details.");
        } else if (!composition_degraded) {
            set_runtime_status(f, {});
        }
    }
}

void tick_filter(void *data, float seconds) {
    auto *f = (Compositor *)data;
    f->processed = false;
    f->has_rendered_this_tick = false;
    // empty or hidden scenes may never render, so release neutral mirrors on tick
    // to stop their references from keeping removed sources alive
    if (f->mirror && !f->scene_capture_callback && !f->sampling_reference && !f->rendering_layers &&
        compositor_neutral(f) && !scene_light_present(obs_scene_from_source(obs_filter_get_parent(f->source)))) {
        // A Light source borrows its values only during rendering. Saved neutral
        // controls must not retire and rebuild the active light's mirrors every tick.
        obs_enter_graphics();
        clear_mirror(f);
        gs_texrender_destroy(f->rays_field);f->rays_field=nullptr;f->rays_ready=false;
        f->layered = false;
        obs_leave_graphics();
        set_runtime_status(f, {});
    }
    f->reactive_elapsed = std::min(.1f, f->reactive_elapsed + seconds);
    f->color_sample_elapsed = std::min(.1f, f->color_sample_elapsed + seconds);
    if (f->property_views.load(std::memory_order_relaxed) > 0 &&
        !f->subject_picker_open.load(std::memory_order_relaxed) &&
        f->runtime_status_dirty.load(std::memory_order_acquire)) {
        ++f->runtime_status_pending_ticks;
        if (f->runtime_status_pending_ticks >= 2) {
            const uint64_t now_ns = os_gettime_ns();
            const uint64_t edit_ns = f->last_settings_edit_ns.load(std::memory_order_relaxed);
            if ((now_ns - f->last_ui_refresh_ns) >= 1000000000ULL &&
                (edit_ns == 0 || (now_ns - edit_ns) >= 750000000ULL)) {
                f->runtime_status_pending_ticks = 0;
                f->last_ui_refresh_ns = now_ns;
                acknowledge_runtime_status(f);
                obs_source_update_properties(f->source);
            }
        }
    } else {
        f->runtime_status_pending_ticks = 0;
    }
}

}

namespace glowbox {

bool prepare_light_rays(Compositor *f,gs_texture_t *original) {
    f->rays_ready=false;
    if (f->lighting.rays_amount<=0 || !f->layered) {
        gs_texrender_destroy(f->rays_field);f->rays_field=nullptr;return true;
    }
    if (!f->rays_field) f->rays_field=gs_texrender_create(GS_RGBA,GS_ZS_NONE);
    if (!f->rays_field) return false;
    const uint32_t h=std::min(f->height,270u);
    const uint32_t w=std::max(1u,(uint32_t)((uint64_t)f->width*h/f->height));
    bind_spotlight(f,f->effect,original);
    if (!render_pass(f,f->rays_field,original,w,h,"LightRaysCapture")) return false;
    f->rays_ready=true;return true;
}
bool render_with_scene_capture(Compositor *compositor, SceneCaptureCallback capture, void *context,bool project_view) {
    if (!capture || compositor->scene_capture_callback) return false;
    compositor->scene_capture_callback = capture;
    compositor->scene_capture_context = context;
    compositor->scene_capture_project_view = project_view;
    compositor->scene_capture_failed = false;
    compositor->processed = false;
    render_filter(compositor, nullptr);
    const bool render_succeeded = compositor->processed && !compositor->scene_capture_failed;
    compositor->scene_capture_callback = nullptr;
    compositor->scene_capture_context = nullptr;
    compositor->scene_capture_project_view = false;
    compositor->processed = false;
    return render_succeeded;
}

}
