#pragma once
#include "effects/atmosphere.hpp"
#include "compositor/compositor.hpp"
#include "effects/custom_image_loader.hpp"
#include "effects/particle_emitter.hpp"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace glowbox {

#define GLOWBOX_ATMO_PARAMS(X) \
    X(image) \
    X(auto_image) \
    X(particle_colour_size) \
    X(particle_participation_mask) \
    X(particle_render_excluded) \
    X(particle_render_body) \
    X(particle_screen_contribution) \
    X(particle_screen_receive) \
    X(particle_rays_receive) \
    X(particle_has_coverage) \
    X(particle_coverage) \
    X(particle_has_protection) \
    X(particle_protection) \
    X(particle_transform) \
    X(particle_crop) \
    X(particle_volume) \
    X(particle_depth_scale) \
    X(particle_behind_subject) \
    X(particle_cast_light_depth) \
    X(particle_size) \
    X(particle_shape) \
    X(particle_seed) \
    X(particle_time) \
    X(particle_motion_speed) \
    X(particle_response) \
    X(particle_shadow_darkening) \
    X(particle_opacity) \
    X(particle_size_variation) \
    X(particle_softness) \
    X(particle_emission) \
    X(particle_body) \
    X(particle_fleck) \
    X(particle_ash) \
    X(particle_source_exposure) \
    X(particle_source_saturation) \
    X(particle_source_tint) \
    X(particle_rain_length) \
    X(particle_rain_sheen) \
    X(particle_rain_shimmer) \
    X(particle_rain_shape_variation) \
    X(particle_color) \
    X(particle_rain_splashes) \
    X(particle_splash_size) \
    X(particle_splash_variation) \
    X(particle_symbol_material) \
    X(particle_symbol_style) \
    X(particle_end_color) \
    X(particle_custom_image_count) \
    X(particle_empty_image_tiles) \
    X(particle_custom_image_atlas) \
    X(particle_colour_field) \
    X(particle_match) \
    X(particle_treated) \
    X(particle_reactive) \
    X(particle_follow) \
    X(reactive_strength) \
    X(particle_reactive_override) \
    X(source_screen_mask) \
    X(particle_has_emission) \
    X(particle_field) \
    X(particle_has_body) \
    X(particle_body_field) \
    X(particle_has_screen_excluded) \
    X(particle_screen_excluded) \
    X(particle_exposure) \
    X(particle_has_material_exclusion) \
    X(particle_material_exclusion) \
    X(particle_cast_light) \
    X(particle_light_range) \
    X(particle_light_group_clip) \
    X(particle_receiver_plane) \
    X(spotlight_has_subject) \
    X(spotlight_mask) \
    X(particle_has_lighting) \
    X(particle_lighting) \
    X(particle_light_texel) \
    X(particle_material_blend) \
    X(particle_apply_lighting) \
    X(particle_material_only) \
    X(subject_field_input_linear) \
    X(subject_field_texel) \
    X(particle_selected_reactive) \
    X(particle_spill) \
    X(particle_spill_amount)

void notify_source_properties_on_ui(void *param);

struct ParticleSource {
    explicit ParticleSource(obs_source_t *owner)
        : source(owner),
          images([weak = std::shared_ptr<obs_weak_source_t>(
                      obs_source_get_weak_source(owner), obs_weak_source_release)] {
              if (!weak) return;
              obs_weak_source_addref(weak.get());
              obs_queue_task(OBS_TASK_UI, notify_source_properties_on_ui, weak.get(), false);
          }) {}

    obs_source_t *source;
    std::mutex mutex;
    ParticleSettings authored;
    std::shared_ptr<ParticleEmitter> primary = std::make_shared<ParticleEmitter>();
    std::vector<std::weak_ptr<ParticleEmitter>> extra_emitters;
    uint64_t next_emitter_id = 2;

    template <class Action> void each_emitter(Action action) {
        action(*primary);
        for (auto it = extra_emitters.begin(); it != extra_emitters.end();) {
            if (auto emitter = it->lock()) {
                action(*emitter);
                ++it;
            } else {
                it = extra_emitters.erase(it);
            }
        }
    }

    std::shared_ptr<ParticleEmitter> acquire_emitter() {
        if (primary.use_count() == 1) return primary;
        auto emitter = std::make_shared<ParticleEmitter>();
        emitter->id = next_emitter_id++;
        emitter->set_settings(authored, false);
        if (primary->one_shot() && !primary->motion.is_burst_idle()) emitter->trigger();
        extra_emitters.push_back(emitter);
        return emitter;
    }

    // Move snapshots a source, so only a single ordinary placement can supply its state.
    std::shared_ptr<ParticleEmitter> motion_for_move() const {
        std::shared_ptr<ParticleEmitter> selected =
            primary.use_count() > 1 && primary->scene_placement ? primary : nullptr;
        for (const auto &weak : extra_emitters) {
            auto emitter = weak.lock();
            if (!emitter || !emitter->scene_placement) continue;
            if (selected) return nullptr;
            selected = std::move(emitter);
        }
        return selected ? selected : primary;
    }

    double custom_atlas_poll_timer = 0.0;
    obs_hotkey_id burst_hotkey = OBS_INVALID_HOTKEY_ID;
    bool showing = false;
    CustomImageLoader images;
};

struct ParticlePlacement {
    std::shared_ptr<ParticleEmitter> emitter;
    bool awaiting_burst_draw = false;
    ParticleSettings settings;
    double time = 0;
    float motion_speed = 1;
    std::vector<ParticleState> particles;
    std::vector<RainSplash> splashes;
    uint64_t motion_generation = 0;
    uint64_t motion_revision = 0;
    std::shared_ptr<obs_source_t> source_ref;
    obs_source_t *source = nullptr; // borrowed during capture
    obs_source_t *capture_source = nullptr; // borrowed, Move can draw either linked endpoint
    std::string source_uuid;
    int64_t item_id = 0;
    gs_vertbuffer_t *vertices = nullptr; // borrowed from Atmosphere
    gs_vertbuffer_t *splash_vertices = nullptr; // borrowed from Atmosphere
    unsigned draw_count = 0;
    unsigned splash_count = 0;
    std::shared_ptr<const CustomImageAtlasData> custom_atlas;
    gs_texture_t *custom_atlas_texture = nullptr; // borrowed from Atmosphere
    gs_texture_t *custom_symbol_texture = nullptr; // borrowed from Atmosphere
    matrix4 transform;
    vec4 crop = {0, 0, 1920, 1080};
    float opacity = 1;
    SourcePolicy policy;
    float color_match = 0;
    float reactive_override = -1;
    size_t layer_order = 0;
    std::vector<int64_t> group_path;
    std::vector<vec2> clip;
    gs_texture_t *coverage = nullptr; // borrowed from the compositor
};

struct GroupSubset {
    struct Child {
        int64_t id;
        obs_source_t *wrapper;
        LayerView *view;
        obs_sceneitem_t *item;
        std::unique_ptr<GroupSubset> nested;
    };
    obs_scene_t *scene = nullptr;
    std::vector<Child> children;
    ~GroupSubset();
    void clear();
    bool sync(Compositor *f, obs_source_t *source, const std::vector<int64_t> &path, size_t depth);
};

struct Atmosphere {
    std::vector<ParticlePlacement> placements;
    struct EmitterBinding {
        std::string source_uuid;
        int64_t item_id;
        std::vector<int64_t> group_path;
        std::shared_ptr<ParticleEmitter> emitter;
        bool used;
    };
    std::vector<EmitterBinding> emitters;
    std::shared_ptr<ParticleEmitter> emitter_for(ParticleSource &source, int64_t item,
                                                  const std::vector<int64_t> &path) {
        const char *uuid = obs_source_get_uuid(source.source);
        for (auto &binding : emitters) {
            if (binding.item_id == item && binding.group_path == path && binding.source_uuid == uuid) {
                binding.used = true;
                return binding.emitter;
            }
        }
        emitters.push_back({uuid, item, path, source.acquire_emitter(), true});
        return emitters.back().emitter;
    }
    struct Coverage {
        gs_texrender_t *target = nullptr;
        obs_scene_t *scene = nullptr;
        std::unique_ptr<GroupSubset> group;
        gs_texrender_t *group_target = nullptr;
    };
    std::vector<Coverage> coverage;
    struct ParticleBuffer {
        std::string source_uuid;
        uint64_t emitter_id = 0;
        uint64_t revision = 0;
        uint64_t splash_revision = 0;
        unsigned capacity = 0;
        unsigned draw_count = 0;
        unsigned upload_limit = 0;
        unsigned splash_capacity = 0;
        unsigned splash_count = 0;
        bool used = false;
        gs_vertbuffer_t *vertices = nullptr;
        gs_vertbuffer_t *splash_vertices = nullptr;
    };
    struct CustomAtlasGpu {
        std::string source_uuid;
        uint64_t revision = 0;
        gs_texture_t *texture = nullptr;
        gs_texture_t *symbol_texture = nullptr;
        bool used = false;
    };
    std::vector<ParticleBuffer> particle_buffers;
    gs_indexbuffer_t *particle_indices = nullptr;
    std::vector<CustomAtlasGpu> custom_atlases;
    Coverage *active_coverage = nullptr;
    const ParticlePlacement *covered_placement = nullptr;
    std::vector<const LayerView *> layers;
    size_t coverage_order = 0, coverage_layer = 0, current_layer = 0;
    std::vector<size_t> covering_layers;
    gs_texrender_t *field = nullptr, *body = nullptr, *combined = nullptr;
    gs_texrender_t *material_layer = nullptr, *material_surface = nullptr;
    gs_texrender_t *protected_body = nullptr, *protected_emission = nullptr;
    gs_texrender_t *protected_result = nullptr, *protected_scratch = nullptr;
    struct SymbolMaterial {
        gs_texture_t *texture = nullptr;
        uint64_t retry_after_ns = 0;
    };
    SymbolMaterial symbol_materials[2];
    gs_texrender_t *lighting = nullptr;
    gs_texrender_t *colour = nullptr, *reactive_mask = nullptr;
    gs_texrender_t *participation_mask = nullptr, *screen_excluded = nullptr, *screen_output = nullptr;
    gs_texrender_t *material_exclusion = nullptr, *material_exclusion_scratch = nullptr;
    bool material_exclusion_ready = false;
    gs_texrender_t *splashes = nullptr;
    struct AtmosphereParams {
        gs_effect_t *effect = nullptr;
#define GLOWBOX_DECLARE_ATMO_PARAM(name) gs_eparam_t *name = nullptr;
        GLOWBOX_ATMO_PARAMS(GLOWBOX_DECLARE_ATMO_PARAM)
#undef GLOWBOX_DECLARE_ATMO_PARAM
    } params;
    gs_texrender_t *subject_field_target = nullptr;
    gs_stagesurf_t *subject_field_stage[2] = {};
    bool subject_field_staged[2] = {};
    uint64_t subject_field_stage_ns[2] = {};
    int subject_field_stage_index = 0;
    bool subject_field_has_frame = false;
    bool subject_field_has_prev = false;
    bool subject_field_prev_has_luma = false;
    bool subject_field_stage_has_luma[2] = {};
    uint64_t subject_field_prev_ns = 0;
    uint64_t subject_field_last_stage_ns = 0;
    uint64_t subject_field_last_knock_ns = 0;
    uint32_t subject_field_last_width = 0, subject_field_last_height = 0;
    float subject_field_last_plane = .8875f;
    std::array<uint8_t, subject_field_width * subject_field_height> prev_subject_luma{};
    std::array<uint8_t, subject_field_width * subject_field_height> prev_subject_alpha{};
    std::shared_ptr<const SubjectAlphaField> subject_alpha;
    SubjectMotionField subject_motion;
    bool avoid_alpha_valid = false;
    vec4 avoid_alpha_box{};
    bool colour_ready = false, reactive_mask_ready = false;
    bool participation_ready = false, screen_excluded_ready = false;
    bool has_lighting = false, has_body = false, has_emission = false, has_protected = false;
    bool ready = false, failed = false;
};

namespace atmosphere_detail {
constexpr const char *atmosphere_source_id = "glowbox_atmosphere";

inline bool is_atmosphere(obs_source_t *source) {
    return source && std::strcmp(obs_source_get_unversioned_id(source), atmosphere_source_id) == 0;
}

inline bool atmosphere_light_active(const LightingValues &light) {
    if (light.spotlight_amount <= 0 || light.light_opacity <= 0) return false;
    // Foliage's neutral sun still illuminates suspended material, as it does rays.
    if (light.light_pattern > .5f) return true;
    return light.light_type == 1 ? light.lightwash_intensity > 0
                                 : light.spotlight_brightness > 0;
}

inline bool uses_custom_artwork(const ParticleSettings &settings) {
    return !settings.fleck && (is_custom_image_shape(settings.shape) ||
        (settings.symbol_style && is_symbol_shape(settings.shape)));
}

inline bool particles_visible(const ParticleSettings &settings, const SourcePolicy &policy, bool lit) {
    return settings.body > 0 || settings.emission > 0 || settings.has_ash_body() || settings.show_depth_guide ||
           (lit && settings.response > 0 && policy.receive_spotlight > 0);
}

inline bool protected_particle(const ParticlePlacement &placement) {
    return source_protection(placement.policy) != SourceProtection::None;
}

inline bool placement_uses_bounce(const ParticleSettings &s) {
    return s.shape != 4 && s.subject_bounce > 0.f;
}

inline bool placement_uses_contacts(const Compositor *f, const ParticlePlacement &placement) {
    const auto &s = placement.settings;
    if (placement.opacity <= 0 || s.opacity <= 0 || !f->subject_texture) return false;
    return (s.shape == 4 && s.rain_splashes > 0) || placement_uses_bounce(s);
}

inline matrix4 full_canvas_transform(uint32_t width, uint32_t height) {
    matrix4 m;
    matrix4_identity(&m);
    matrix4_scale3f(&m, &m, float(width) / 1920.f, float(height) / 1080.f, 1.f);
    return m;
}

inline float transition_opacity(obs_source_t *transition) {
    if (!transition) return 1;
    auto *from = obs_transition_get_source(transition, OBS_TRANSITION_SOURCE_A);
    auto *to = obs_transition_get_source(transition, OBS_TRANSITION_SOURCE_B);
    const float t = obs_transition_get_time(transition);
    const float opacity = from && to ? 1.f : from ? 1.f - t : to ? t : 0.f;
    obs_source_release(from);
    obs_source_release(to);
    return std::clamp(opacity, 0.f, 1.f);
}

inline bool item_is_visible_or_hiding(obs_sceneitem_t *item) {
    if (obs_sceneitem_visible(item)) return true;
    auto *hide = obs_sceneitem_get_transition(item, false);
    return hide && transition_opacity(hide) > 0;
}

inline SourcePolicy particle_source_policy(obs_source_t *source, const SourcePolicy &parent = {}) {
    if (source_protection(parent) != SourceProtection::None) {
        auto policy = parent;
        // Protection changes scene treatment, never the emitter's existence or its authored Cast Light.
        policy.produce_effects = policy.receive_effects = policy.receive_spotlight = policy.receive_rays = 0;
        policy.match_override = policy.color_match;
        policy.reactive_override = policy.reactive;
        return policy;
    }
    auto policy = source_policy(source);
    if (source_protection(policy) != SourceProtection::None) {
        policy.produce_effects = policy.receive_effects = policy.receive_spotlight = policy.receive_rays = 0;
        policy.match_override = policy.color_match;
        policy.reactive_override = policy.reactive;
        return policy;
    }
    policy.produce_effects = std::min(policy.produce_effects, parent.produce_effects);
    policy.receive_effects = std::min(policy.receive_effects, parent.receive_effects);
    policy.receive_spotlight = std::min(policy.receive_spotlight, parent.receive_spotlight);
    policy.receive_rays = std::min(policy.receive_rays, parent.receive_rays);
    if (policy.match_override < 0)
        policy.match_override = parent.match_override;
    if (policy.reactive_override < 0)
        policy.reactive_override = parent.reactive_override;
    return policy;
}

inline void copy_sceneitem_visual_state(obs_sceneitem_t *dst, obs_sceneitem_t *src, bool visible) {
    obs_transform_info transform{};
    obs_sceneitem_crop crop{};
    obs_sceneitem_get_info2(src, &transform);
    obs_sceneitem_get_crop(src, &crop);
    obs_sceneitem_set_info2(dst, &transform);
    obs_sceneitem_set_crop(dst, &crop);
    obs_sceneitem_set_visible(dst, visible);
    obs_sceneitem_set_scale_filter(dst, obs_sceneitem_get_scale_filter(src));
    obs_sceneitem_set_blending_method(dst, obs_sceneitem_get_blending_method(src));
    obs_sceneitem_set_blending_mode(dst, obs_sceneitem_get_blending_mode(src));
}

inline matrix4 compose_item_transform(obs_sceneitem_t *item, const matrix4 &parent, obs_sceneitem_crop &crop_out) {
    obs_sceneitem_force_update_transform(item);
    matrix4 local, placed, origin;
    obs_sceneitem_get_draw_transform(item, &local);
    crop_out = visible_item_crop(item, local);
    matrix4_identity(&origin);
    matrix4_translate3f(&origin, &origin, -float(crop_out.left), -float(crop_out.top), 0.f);
    matrix4_mul(&local, &origin, &local);
    matrix4_mul(&placed, &local, &parent);
    return placed;
}

inline void clear_placement_subject_motion(const ParticlePlacement &placement) {
    if (!placement.source) return;
    auto *particles = static_cast<ParticleSource *>(obs_obj_get_data(placement.source));
    if (!particles) return;
    std::lock_guard<std::mutex> lock(particles->mutex);
    if (placement.emitter) placement.emitter->subject_motion.valid = false;
}

inline void clear_placement_subject_alpha(const ParticlePlacement &placement) {
    if (!placement.source) return;
    auto *particles = static_cast<ParticleSource *>(obs_obj_get_data(placement.source));
    if (!particles) return;
    std::lock_guard<std::mutex> lock(particles->mutex);
    if (placement.emitter) placement.emitter->subject_alpha.reset();
}

inline void destroy_texrender(gs_texrender_t *&target) {
    gs_texrender_destroy(target);
    target = nullptr;
}

inline bool begin_clear_target(gs_texrender_t *&target, gs_color_format format,
                               uint32_t width, uint32_t height,
                               uint32_t ortho_width, uint32_t ortho_height) {
    if (!target) target = gs_texrender_create(format, GS_ZS_NONE);
    if (!target) return false;
    gs_texrender_reset(target);
    if (!gs_texrender_begin(target, width, height)) return false;
    vec4 clear{};
    gs_clear(GS_CLEAR_COLOR, &clear, 0, 0);
    gs_ortho(0, float(ortho_width), 0, float(ortho_height), -100, 100);
    return true;
}

inline void destroy_coverage(Atmosphere::Coverage &c) {
    destroy_texrender(c.target);
    destroy_texrender(c.group_target);
    obs_scene_release(c.scene);
    c.scene = nullptr;
}
} // namespace atmosphere_detail

// Coverage & scene bounds helpers (atmosphere_coverage.cpp)
bool subject_item_sim_bounds(const Compositor *f, const MirrorItem &item, float subject_plane,
                             float &left, float &top, float &right, float &bottom);
bool has_full_canvas_subject_item(const Compositor *f);
SubjectAvoidBoxes collect_subject_boxes(const Compositor *f);
bool prepare_coverage(Compositor *f);

// Subject field, motion knock, and alpha-avoid bounds (atmosphere_subject.cpp)
void destroy_subject_field(Atmosphere *a, bool clear_sources = false);
bool prepare_subject_field(Compositor *f, gs_texture_t *input, bool knock_needed,
                           bool contacts_needed, bool avoid_alpha_needed);

// Render parameter caching & per-placement binding (atmosphere.cpp)
const Atmosphere::AtmosphereParams &ensure_atmosphere_params(Compositor *f);
void bind_particles(Compositor *f, const ParticlePlacement &placement, gs_texture_t *input, bool lit);

} // namespace glowbox
