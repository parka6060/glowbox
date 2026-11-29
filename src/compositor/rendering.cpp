#include "compositor/source_participation.hpp"
#include "compositor/compositor_graphics.hpp"
#include "compositor/compositor.hpp"
#include "compositor/native_renderer.hpp"
#include "compositor/shader_preparation.hpp"
#include "effects/leaf_canopy.hpp"
#include "effects/atmosphere.hpp"
#include "effects/perceptual_color.hpp"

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
    if (source_reference_is_safe(reference, f->source)) {
        const gs_color_space preferred[] = {GS_CS_SRGB};
        uint32_t w = obs_source_get_width(reference), h = obs_source_get_height(reference);
        gs_texrender_reset(f->reference_render);
        if (w && h && obs_source_get_color_space(reference, 1, preferred) == GS_CS_SRGB &&
            gs_texrender_begin(f->reference_render, 112, 60)) {
            vec4 clear;
            vec4_zero(&clear);
            gs_clear(GS_CLEAR_COLOR, &clear, 0, 0);
            gs_ortho(0, (float)w, 0, (float)h, -100, 100);
            gs_blend_state_push();
            gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
            f->sampling_reference = true;
            obs_source_video_render(reference);
            f->sampling_reference = false;
            gs_blend_state_pop();
            gs_texrender_end(f->reference_render);
            input = gs_texrender_get_texture(f->reference_render);
        }
    }
    if (reference)
        obs_source_release(reference);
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

// At most one scratch target. The last stage draws directly into OBS, earlier
// stages ping-pong with final_capture. Disabled effects allocate/run no passes.
static bool draw_final_stages(Compositor *f,gs_texture_t *original) {
    const char *stages[4];int count=0;
    if(f->has_exclusions)stages[count++]="ExclusionComposite";
    if(f->bounded_reactive && f->reactive_ready && f->reactive_lighting_active)stages[count++]="FinalReactive";
    if(f->rays_ready && f->lighting.rays_amount>0)stages[count++]="FinalRays";
    if(atmosphere_has_protected(f))stages[count++]="ProtectedAtmosphere";
    auto *input=gs_texrender_get_texture(f->final_capture);
    for(int i=0;i<count;++i) {
        const bool intermediate=i+1<count;
        auto *&target=(i%2==0)?f->final_scratch:f->final_capture;
        if(intermediate) {
            if(!target)target=gs_texrender_create(GS_RGBA,GS_ZS_NONE);
            if(!target)return false;
            gs_texrender_reset(target);
            if(!gs_texrender_begin(target,f->width,f->height))return false;
            gs_ortho(0,(float)f->width,0,(float)f->height,-100,100);
            gs_blend_state_push();gs_blend_function(GS_BLEND_ONE,GS_BLEND_ZERO);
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
    if(count<=1){gs_texrender_destroy(f->final_scratch);f->final_scratch=nullptr;}
    return true;
}

void render_filter(void *data, gs_effect_t *) {
    auto *f = (Compositor *)data;
    auto *raw_target = obs_filter_get_target(f->source);
    auto *parent = obs_filter_get_parent(f->source);
    auto *target = effective_filter_target(f->source);
    if (raw_target && target && parent && !f->effect && (f->support_pending || f->support_failed) && !f->sampling_reference && !f->rendering_layers) {
        if (!ensure_support_effect(f)) {
            obs_source_skip_video_filter(f->source);
            if (!f->scene_capture_callback) draw_shader_preparation(obs_source_get_base_width(target), obs_source_get_base_height(target), f->support_failed);
            return;
        }
    }
    if (!raw_target || !target || !parent || source_protection(parent) != SourceProtection::None || !f->effect || f->sampling_reference || f->rendering_layers) {
        obs_source_skip_video_filter(f->source);
        return;
    }
    SceneLightScope scene_light(f,obs_scene_from_source(parent));
    if (f->reactive_capture && !reactive_requested(f))
        release_reactive_buffers(f);
    // A scene transform or Light property can change without updating this filter.
    if (!f->scene_capture_callback && (f->lighting.spotlight_amount>0 || scene_view_active(f->view))) f->processed=false;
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
        obs_source_skip_video_filter(f->source);
        return;
    }
    const gs_color_space preferred[] = {GS_CS_SRGB};
    if (obs_source_get_color_space(target, 1, preferred) != GS_CS_SRGB) {
        obs_source_skip_video_filter(f->source);
        return;
    }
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
        obs_source_skip_video_filter(f->source);
        return;
    }
    gs_blend_state_push();
    bool previous_srgb = gs_framebuffer_srgb_enabled();
    gs_enable_framebuffer_srgb(false);
    gs_blend_function(GS_BLEND_ONE, GS_BLEND_ZERO);
    bool success = true;
    if (!f->processed) {
        reset_atmosphere(f);
        if(++f->composition_epoch==0)++f->composition_epoch;
        auto *scene = obs_scene_from_source(parent);
        const auto features=scene_features(scene);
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
        if (!dust_active) destroy_atmosphere(f);
        const bool composition_required = dust_active || scene_view_active(f->view) || f->has_exclusions ||
                                          f->has_screen_overrides || f->has_spotlight_overrides || features.treatment;
        const bool capture_requested = composition_required || f->scene_capture_callback ||
                                       f->wants_layers || reactive_requested(f) || dust_active;
        f->layered = capture_requested && target == parent && sync_mirror(f, scene);
        if (composition_required && !f->layered) {
            if (!f->exclusion_failure_logged) {
                blog(LOG_WARNING, "[Glowbox] scene composition unavailable: %s, showing the original scene",
                     f->composition_failure ? f->composition_failure : "composition could not start");
                if (f->composition_failure_item_id) {
                    auto *item = obs_scene_find_sceneitem_by_id(scene, f->composition_failure_item_id);
                    blog(LOG_WARNING, "[Glowbox] scene item '%s' (id %lld), blend mode %d",
                         item ? obs_source_get_name(obs_sceneitem_get_source(item)) : "unavailable",
                         (long long)f->composition_failure_item_id, f->composition_failure_blend_mode);
                }
            }
            f->exclusion_failure_logged = true;
            success = false;
        } else
            f->exclusion_failure_logged = false;
        if (!f->layered && f->mirror)
            clear_mirror(f);
        if(!f->scene_capture_callback)update_rim_direction(f,f->layered?scene:nullptr);
        const bool needs_match = f->color_match_strength > 0 || particles.matching ||
            std::any_of(f->items.begin(), f->items.end(), [](const MirrorItem &item) {
                return item.view->treatment.color_match > 0 || item.view->treatment.match_override > 0;
            });
        if (f->layered && needs_match &&
            (f->color_sample_elapsed >= .1f || !gs_texrender_get_texture(f->color_sample))) {
            success = sample_background_color(f);
            if (!success && !f->sample_failure_logged)
                blog(LOG_WARNING, "[Glowbox] background color sampling failed, showing source and retrying next frame");
            f->sample_failure_logged = !success;
        }
        const bool source_reactive = f->layered && std::any_of(f->items.begin(), f->items.end(),
            [](const MirrorItem &item) { return item.view->treatment.reactive > 0; });
        if (success && source_reactive) {
            configure_layers(f, false);
            success = sample_reactive_light(f, gs_texrender_get_texture(f->base));
        }
        gs_texrender_reset(f->base);
        success = success && gs_texrender_begin(f->base, w, h);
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
                (f->color_sample_elapsed >= .1f || !gs_texrender_get_texture(f->color_sample)))
                success = sample_color_reference(f, original);
            if (success && f->has_exclusions)
                success = prepare_exclusions(f);
            if (success) success = prepare_source_reactive_mask(f);
            if (success && !source_reactive)
                success = sample_reactive_light(f, original);
            if (success)
                success = render_effect_pipeline(f, f->has_exclusions
                                                  ? gs_texrender_get_texture(f->exclusion_input) : original);
            f->processed = success;
        }
    }
    gs_blend_state_pop();
    if (success && f->processed) {
        auto *original = gs_texrender_get_texture(f->base);
        auto *processed_input = f->has_exclusions ? gs_texrender_get_texture(f->exclusion_input) : original;
        const bool staged=atmosphere_has_protected(f) || f->has_exclusions || (f->bounded_reactive && f->reactive_ready && f->reactive_lighting_active) ||
                          (f->rays_ready && f->lighting.rays_amount>0);
        if(!staged) {
            gs_texrender_destroy(f->final_capture);f->final_capture=nullptr;
            gs_texrender_destroy(f->final_scratch);f->final_scratch=nullptr;
        }
        if (staged) {
            if (!f->final_capture)
                f->final_capture = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
            success = f->final_capture != nullptr;
            if (success) {
                gs_texrender_reset(f->final_capture);
                success = gs_texrender_begin(f->final_capture, w, h);
            }
            if (success) {
                gs_ortho(0, (float)w, 0, (float)h, -100, 100);
                gs_blend_state_push();
                gs_blend_function(GS_BLEND_ONE, GS_BLEND_ZERO);
            }
        }
        if (success && f->native_active) {
            draw_native_output(f, processed_input);
        }
        if (staged && success) {
            gs_blend_state_pop();
            gs_texrender_end(f->final_capture);
            success = draw_final_stages(f, original);
        }
    }
    gs_enable_framebuffer_srgb(previous_srgb);
    if (!success) {
        f->processed = false;
        obs_source_skip_video_filter(f->source);
    }
}

void tick_filter(void *data, float seconds) {
    auto *f = (Compositor *)data;
    f->processed = false;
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
    }
    f->reactive_elapsed = std::min(.1f, f->reactive_elapsed + seconds);
    f->color_sample_elapsed = std::min(.1f, f->color_sample_elapsed + seconds);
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
