#pragma once
#include <obs-module.h>
#include <graphics/matrix4.h>
#include "effects/atmosphere_settings.hpp"
#include "effects/particle_motion.hpp"
#include <vector>

namespace glowbox {
struct Compositor;
struct LayerView;
struct LightingValues;
struct Atmosphere;
struct AtmosphereFeatures {
    bool active = false, matching = false, reactive = false;
};
struct AtmosphereMorphOverride {
    obs_source_t *target_source = nullptr; // borrowed source whose placements use morphed state
    obs_source_t *paired_source = nullptr; // borrowed counterpart, rendered by the other endpoint
    ParticleSettings settings;
    std::vector<ParticleState> particles;
    std::vector<RainSplash> splashes;
    double time = 0;
    float motion_speed = 1;
    uint64_t motion_generation = 0;
    uint64_t motion_revision = 0;
};
struct AtmosphereMatch {
    obs_source_t *a = nullptr; // retained ref when paired
    obs_source_t *b = nullptr; // retained ref when paired
    ParticleAreaRegion area_a;
    ParticleAreaRegion area_b;
};
AtmosphereMatch find_matched_atmosphere_pair(obs_scene_t *, obs_scene_t *);
bool snapshot_atmosphere_source(obs_source_t *, ParticleSettings &, ParticleMotion &, double &time,
                                float &motion_speed, float subject_plane = -1.f);
bool snapshot_atmosphere_settings(obs_source_t *, ParticleSettings &, float subject_plane);
uint64_t handoff_atmosphere_motion(obs_source_t *, const ParticleMotion &, double time, float motion_speed,
                                   const ParticleAreaRegion *target_area = nullptr);
AtmosphereFeatures atmosphere_features(obs_scene_t *, const LightingValues &);
bool atmosphere_receives_reactive(Compositor *);
bool atmosphere_has_placements(const Compositor *);
void register_atmosphere_source();
class AtmosphereCapture {
    Compositor *previous;
public:
    AtmosphereCapture(Compositor *, bool enabled);
    ~AtmosphereCapture();
    AtmosphereCapture(const AtmosphereCapture &) = delete;
    AtmosphereCapture &operator=(const AtmosphereCapture &) = delete;
};
void destroy_atmosphere(Compositor *); // graphics context held
gs_texture_t *apply_atmosphere(Compositor *, gs_texture_t *);
gs_texture_t *atmosphere_output(Compositor *);
bool atmosphere_has_protected(Compositor *);
bool draw_protected_atmosphere(Compositor *, gs_texture_t *);
gs_texture_t *atmosphere_reactive_mask(Compositor *);
gs_texture_t *atmosphere_participation_mask(Compositor *);
gs_texture_t *atmosphere_screen_emission(Compositor *, gs_texture_t *);

void collect_atmosphere_layer(const LayerView *);
void reset_atmosphere(Compositor *);
vec2 atmosphere_coverage_weights(const LayerView *);
gs_texture_t *atmosphere_group_coverage(LayerView *);
}
