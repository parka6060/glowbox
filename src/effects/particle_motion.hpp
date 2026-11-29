#pragma once

#include "effects/atmosphere_settings.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

namespace glowbox {

struct ParticleState {
    vec2 position{};
    vec2 velocity{};
    float plane = .45f;
    vec2 start{};
    float grain = 0;
    float depth_sample = 0;
    float area_sample = 0;
    float phase = 0;
    float life = 0;
    float appearance_age = 0; // Normalized age since this particle last spawned.
    float spin_angle = 0; // Rotation phase, petals use this as their bounded noise clock.
    float energy = 1;
    float opacity = 1;
    float birth_progress = 1;
    float birth_duration = .15f;
    float tint_mix = 0;
    float rise_tumble_progress = 0;
    float margin = 0;
    bool relocated = false;
    float burst_delay = 0;
    bool burst_spawned = true;
    bool burst_expired = false;
    bool bounced = false;
    bool contact_initialized = false;
    bool contact_suppressed = false;
    float rain_suppressed = 0.f;
    float bounce_age = 0.f;
    float bounce_spin_speed = 0.f;
    float bounce_spin_angle = 0.f;
    float bounce_base_opacity = 1.f;
    uint64_t cycle = 0;
    vec2 knock_velocity{};
    float knock_spin = 0;
    float knock_spin_angle = 0;
    bool knocked = false;
    float respawn_delay = 0.f;
};

constexpr uint32_t subject_field_width = 160;
constexpr uint32_t subject_field_height = 90;
constexpr uint32_t subject_motion_grid_width = 40;
constexpr uint32_t subject_motion_grid_height = 22;
constexpr float subject_motion_max_velocity = 1800.f;
constexpr unsigned max_rain_splashes = 512;

struct SubjectAlphaField {
    bool valid = false;
    bool has_opaque = true;
    float subject_plane = .8875f;
    float min_u = 0.f;
    float max_u = 1.f;
    float min_v = 0.f;
    float max_v = 1.f;
    std::array<uint8_t, subject_field_width * subject_field_height> alpha{};
};

struct SubjectContactSpace {
    const SubjectAlphaField *field = nullptr;
    matrix4 local_to_scene{};
    vec4 crop = {0.f, 0.f, 1920.f, 1080.f};
    bool transformed = false;
    bool valid = true;
};

struct RainSplash {
    vec2 origin{};
    vec2 normal{};
    vec2 velocity{};
    float age = 0.f;
    float strength = 0.f; // negative allows drawing over silhouette (impact_width inset)
    float id = 0.f;
    float grain = 0.f;
    float tint_mix = 0.f;
    float heat = 1.f;
};

struct SubjectMotionField {
    bool valid = false;
    float subject_plane = .8875f;
    std::array<vec2, subject_motion_grid_width * subject_motion_grid_height> velocity{};
};

void compute_subject_motion_field(
    const std::array<uint8_t, subject_field_width * subject_field_height> &prev_luma,
    const std::array<uint8_t, subject_field_width * subject_field_height> &prev_alpha,
    const std::array<uint8_t, subject_field_width * subject_field_height> &curr_luma,
    const std::array<uint8_t, subject_field_width * subject_field_height> &curr_alpha,
    float dt, float subject_plane, SubjectMotionField &out);
vec2 sample_subject_motion(const SubjectMotionField &field, vec2 position);

struct PetalAppearance {
    float angle;
    float bank;
};

struct FrameMotionContext;

float particle_heat(const ParticleState &, const ParticleSettings &);
PetalAppearance petal_appearance(const ParticleState &, float turbulence);

class ParticleMotion {
public:
    void update(const ParticleSettings &settings, double elapsed_particle_seconds,
                float motion_speed, float pixel_radius = .65f,
                const SubjectMotionField *subject_motion = nullptr,
                const SubjectContactSpace *subject_contacts = nullptr);
    void reset_area(const ParticleSettings &settings, float motion_speed);
    void move_replay_area(const ParticleSettings &previous, const ParticleAreaRegion &area);
    void trigger_burst(const ParticleSettings &settings, float motion_speed);
    void set_burst_idle();
    bool is_burst_idle() const { return burst_idle_; }
    bool is_burst_active() const { return burst_active_; }
    double burst_elapsed() const { return burst_elapsed_; }

    void adopt_state(const ParticleMotion &source, const ParticleSettings &target_settings);
    void begin_morph_target(const ParticleMotion &source, const ParticleSettings &settings);
    void update_morph(ParticleMotion &target, const ParticleSettings &from, const ParticleSettings &to,
                      float progress, double elapsed_seconds, float motion_speed);
    void cover_pixel_radius(float radius);

    const std::vector<ParticleState> &particles() const { return particles_; }
    const std::vector<RainSplash> &splashes() const { return splashes_; }
    uint64_t generation() const { return generation_; }
    double elapsed_time() const { return elapsed_time_; }

private:
    void advance(const ParticleSettings &settings, double elapsed_seconds, float motion_speed,
                 float pixel_radius, std::optional<size_t> matched_count,
                 const SubjectMotionField *subject_motion = nullptr,
                 const SubjectContactSpace *subject_contacts = nullptr);

    FrameMotionContext build_frame_context(const ParticleSettings &settings) const;
    void reset_simulation_state(const ParticleSettings &settings);
    void reset(const ParticleSettings &settings, float motion_speed);
    void append_particle(const ParticleSettings &settings, unsigned id, bool prefill = true);
    void remap_planes(const ParticleSettings &previous, const ParticleSettings &current);
    void spawn_burst_particle(unsigned id, ParticleState &particle,
                              const ParticleSettings &settings, float required_margin,
                              const FrameMotionContext &ctx);
    void update_burst_particle(unsigned id, ParticleState &particle,
                               const ParticleSettings &settings, const FrameMotionContext &ctx,
                               double elapsed_seconds, float required_margin,
                               bool is_new, bool area_member);
    void update_continuous_particle(unsigned id, ParticleState &particle,
                                    const ParticleSettings &settings, const FrameMotionContext &ctx,
                                    double elapsed_seconds, float required_margin,
                                    bool is_new, bool defer_relocation,
                                    bool area_member, uint64_t previous_cycle);
    void update_particle(unsigned id, ParticleState &particle,
                         const ParticleSettings &settings, const FrameMotionContext &ctx,
                         double elapsed_seconds, float motion_speed, bool is_new,
                         bool defer_relocation = false,
                         const SubjectMotionField *subject_motion = nullptr,
                         const SubjectContactSpace *subject_contacts = nullptr);

    std::vector<ParticleState> particles_;
    std::vector<RainSplash> splashes_;
    ParticleSettings last_settings_{};
    unsigned seed_ = 0;
    bool initialized_ = false;
    bool has_settings_ = false;
    uint64_t generation_ = 0;
    float maximum_pixel_radius_ = .65f;
    float last_motion_speed_ = 1.f;
    double elapsed_time_ = 0;
    double gust_phase_ = 0;
    double flutter_phase_ = 0;
    bool burst_active_ = false;
    bool burst_idle_ = false;
    double burst_elapsed_ = 0;
    double burst_last_live_time_ = 0;
};

} // namespace glowbox
