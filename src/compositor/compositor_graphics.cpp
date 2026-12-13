#include "compositor/source_participation.hpp"
#include "compositor/compositor_graphics.hpp"
#include "compositor/compositor.hpp"
#include "effects/leaf_canopy.hpp"
#include "effects/atmosphere.hpp"
#include "compositor/native_renderer.hpp"
#include "compositor/shader_preparation.hpp"
#include <util/platform.h>

namespace glowbox {

static gs_effect_t *load_compositor_effect_source(const char *shader_source, char **shader_error) {
    if (!shader_source || !*shader_source)
        return nullptr;
    // A named path would keep this filter-owned effect in OBS's cache.
    return gs_effect_create(shader_source, nullptr, shader_error);
}

static gs_effect_t *load_compositor_effect(const char *effect_path, char **shader_error) {
    if (!effect_path)
        return nullptr;
    char *effect_source = os_quick_read_utf8_file(effect_path);
    if (!effect_source)
        return nullptr;
    auto *effect = load_compositor_effect_source(effect_source, shader_error);
    bfree(effect_source);
    return effect;
}

void prepare_compositor_graphics(Compositor *compositor, gs_effect_t *borrowed_effect) {
    compositor->parameters.clear();
    compositor->parameter_effect = nullptr;
    clear_cached_effect_params(compositor);
    char *effect_path = obs_module_file("compositor.effect");
    obs_enter_graphics();
    char *shader_error = nullptr;
    compositor->owns_effect = borrowed_effect == nullptr;
    const uint64_t preparation_started_ns = os_gettime_ns();
    blog(borrowed_effect ? LOG_DEBUG : LOG_INFO, "[Glowbox] preparing compositor shader");
    if (borrowed_effect) {
        compositor->effect = borrowed_effect;
    } else {
        char *support_shader_source = effect_path ? os_quick_read_utf8_file(effect_path) : nullptr;
        if (!effect_path || !support_shader_source || !*support_shader_source) {
            blog(LOG_ERROR, "[Glowbox] compositor.effect is missing or unreadable at '%s'",
                 effect_path ? effect_path : "null");
        }
        const auto preparation_state = request_shader_preparation(
            support_shader_source ? std::string(support_shader_source) : std::string());
        if (preparation_state == ShaderPreparation::Failed) {
            compositor->support_pending = false;
            compositor->support_failed = true;
            compositor->effect = nullptr;
        } else {
            compositor->support_pending = preparation_state != ShaderPreparation::Unsupported;
            if (compositor->support_pending)
                compositor->effect = nullptr;
            else {
                compositor->effect = load_compositor_effect_source(support_shader_source, &shader_error);
                if (!compositor->effect)
                    compositor->support_failed = true;
            }
        }
        bfree(support_shader_source);
    }
    if (compositor->support_pending && shader_preparation_state() == ShaderPreparation::Ready)
        ensure_support_effect(compositor);
    blog(borrowed_effect ? LOG_DEBUG : LOG_INFO, "[Glowbox] compositor shader preparation attempt took %.1f ms",
         (os_gettime_ns() - preparation_started_ns) / 1000000.0);
    if (shader_error) {
        blog(LOG_ERROR, "[Glowbox] %s", shader_error);
        bfree(shader_error);
    }
    if (compositor->effect || compositor->support_pending) {
        compositor->base = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
        compositor->color_sample = gs_texrender_create(GS_RGBA16F, GS_ZS_NONE);
        compositor->color_sample_history = gs_texrender_create(GS_RGBA16F, GS_ZS_NONE);
        compositor->reference_render = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
        compositor->background_render = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
    }
    obs_leave_graphics();
    bfree(effect_path);
}

void release_compositor_graphics(Compositor *compositor) {
    obs_enter_graphics();
    destroy_native_renderer(compositor);
    destroy_leaf_canopy(compositor);
    destroy_atmosphere(compositor);
    compositor->parameters.clear();
    compositor->parameter_effect = nullptr;
    clear_cached_effect_params(compositor);
    if (compositor->owns_effect)
        gs_effect_destroy(compositor->effect);
    gs_texrender_destroy(compositor->base);
    release_exclusion_buffers(compositor);
    gs_texrender_destroy(compositor->source_emission);
    release_reactive_buffers(compositor);
    gs_texrender_destroy(compositor->layout_render);
    gs_texrender_destroy(compositor->color_sample_history);
    gs_texrender_destroy(compositor->final_capture);
    gs_texrender_destroy(compositor->final_scratch);
    gs_texrender_destroy(compositor->subject_mask);
    gs_texrender_destroy(compositor->rim_boundary_mask);
    gs_texrender_destroy(compositor->rays_field);
    for (auto *target : compositor->shadow_field)
        gs_texrender_destroy(target);
    gs_texrender_destroy(compositor->color_sample);
    gs_texrender_destroy(compositor->reference_render);
    gs_texrender_destroy(compositor->background_render);
    obs_weak_source_t *reference = nullptr;
    {
        std::lock_guard<std::mutex> lock(compositor->settings_mutex);
        reference = compositor->reference;
        compositor->reference = nullptr;
    }
    if (reference)
        obs_weak_source_release(reference);
    obs_leave_graphics();
}


bool ensure_support_effect(Compositor *compositor) {
    if (compositor->effect)
        return true;
    if (shader_preparation_state() == ShaderPreparation::Failed) {
        compositor->support_pending = false;
        compositor->support_failed = true;
        return false;
    }
    if (!compositor->support_pending || shader_preparation_state() != ShaderPreparation::Ready)
        return false;
    char *effect_path = obs_module_file("compositor.effect"), *shader_error = nullptr;
    compositor->effect = load_compositor_effect(effect_path, &shader_error);
    if (!compositor->effect && !shader_error) {
        blog(LOG_ERROR, "[Glowbox] compositor.effect is missing or unreadable at '%s'",
             effect_path ? effect_path : "null");
    }
    bfree(effect_path);
    if (shader_error) {
        blog(LOG_ERROR, "[Glowbox] support shader: %s", shader_error);
        bfree(shader_error);
    }
    compositor->support_pending = false;
    compositor->support_failed = compositor->effect == nullptr;
    if (compositor->effect)
        release_shader_preparation_badge();
    clear_cached_effect_params(compositor);
    return !compositor->support_failed;
}

} // namespace glowbox
