#pragma once
#include "effects/particle_motion.hpp"
#include <memory>

namespace glowbox {
// Particle knock and avoidance are measured in a 1920 x 1080 scene space.
struct ParticleSubjectSpace {
    matrix4 local_to_scene{}, scene_to_local{};
    vec4 crop = {0.f, 0.f, 1920.f, 1080.f};
    bool transformed = false, valid = true;
    void set(const matrix4 &draw_transform, uint32_t width, uint32_t height);
    SubjectAvoidBoxes to_local(const SubjectAvoidBoxes &) const;
    SubjectMotionField to_local(const SubjectMotionField &) const;
    SubjectContactSpace contact_space(const SubjectAlphaField *field) const;
};
// One simulation per placement. The OBS source shares controls, artwork and burst triggers.
struct ParticleEmitter {
    enum class BurstStart { WaitingForDraw, FirstTick, Running };
    ParticleSettings settings;
    ParticleMotion motion;
    SubjectMotionField subject_motion;
    std::shared_ptr<const SubjectAlphaField> subject_alpha;
    ParticleSubjectSpace subject_space;
    double time = 0;
    float motion_speed = 1;
    float subject_plane = subject_plane_distance(.25f);
    bool placed = false;
    bool scene_placement = false;
    BurstStart burst_start = BurstStart::Running;
    uint64_t pending_avoid_generation = 0;
    uint64_t revision = 1;
    uint64_t id = 1;

    bool one_shot() const { return settings.playback_mode == int(PlaybackMode::OneShotBurst); }
    void trigger();
    void drew_burst(uint64_t generation);
    void set_settings(const ParticleSettings &authored, bool showing);
    void place(const ParticleAreaRegion &area, const SubjectAvoidBoxes &subjects, float plane, bool replay = false);
    void tick(double seconds, bool waiting_for_art);
    void set_subject_plane(float plane);
    void adopt_emitter_state(const ParticleEmitter &source);
};
}
