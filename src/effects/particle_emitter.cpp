#include "effects/particle_emitter.hpp"

namespace glowbox {
void ParticleSubjectSpace::set(const matrix4 &draw, uint32_t width, uint32_t height) {
    matrix4 scale;
    matrix4_identity(&scale);
    matrix4_scale3f(&scale, &scale, 1920.f / width, 1080.f / height, 1.f);
    matrix4_mul(&local_to_scene, &draw, &scale);
    valid = matrix4_inv(&scene_to_local, &local_to_scene);
    transformed = true;
}

SubjectAvoidBoxes ParticleSubjectSpace::to_local(const SubjectAvoidBoxes &scene) const {
    if (!transformed || !scene.count) return scene;
    SubjectAvoidBoxes local = scene;
    local.count = 0;
    if (!valid) return local;
    for (unsigned i = 0; i < scene.count; ++i) {
        const auto &bounds = scene.boxes[i];
        vec4 box{INFINITY, INFINITY, -INFINITY, -INFINITY};
        for (float x : {bounds.x, bounds.z}) {
            for (float y : {bounds.y, bounds.w}) {
                vec3 p;
                vec3_set(&p, x, y, 0.f);
                vec3_transform(&p, &p, &scene_to_local);
                box.x = std::min(box.x, p.x);
                box.y = std::min(box.y, p.y);
                box.z = std::max(box.z, p.x);
                box.w = std::max(box.w, p.y);
            }
        }
        local.boxes[local.count++] = box;
    }
    return local;
}

SubjectMotionField ParticleSubjectSpace::to_local(const SubjectMotionField &scene) const {
    if (!transformed || !scene.valid) return scene;
    SubjectMotionField local;
    if (!valid) return local;
    local.valid = true;
    local.subject_plane = scene.subject_plane;
    for (unsigned y = 0; y < subject_motion_grid_height; ++y) {
        for (unsigned x = 0; x < subject_motion_grid_width; ++x) {
            vec3 point;
            vec3_set(&point, (x + .5f) * 1920.f / subject_motion_grid_width,
                     (y + .5f) * 1080.f / subject_motion_grid_height, 0.f);
            vec3_transform(&point, &point, &local_to_scene);
            const vec2 speed = sample_subject_motion(scene, {point.x, point.y});
            local.velocity[y * subject_motion_grid_width + x] = {
                speed.x * scene_to_local.x.x + speed.y * scene_to_local.y.x,
                speed.x * scene_to_local.x.y + speed.y * scene_to_local.y.y};
        }
    }
    return local;
}

SubjectContactSpace ParticleSubjectSpace::contact_space(const SubjectAlphaField *field) const {
    return {field, local_to_scene, crop, transformed, valid};
}

void ParticleEmitter::set_subject_plane(float plane) {
    subject_plane = plane;
    place_particle_depth(settings, plane);
}

void ParticleEmitter::trigger() {
    if (one_shot()) {
        motion.trigger_burst(settings, motion_speed);
        burst_start = BurstStart::WaitingForDraw;
        ++revision;
    }
}

void ParticleEmitter::drew_burst(uint64_t generation) {
    if (burst_start == BurstStart::WaitingForDraw && motion.generation() == generation)
        burst_start = BurstStart::FirstTick;
}

void ParticleEmitter::set_settings(const ParticleSettings &authored, bool showing) {
    const bool was_one_shot = one_shot();
    const auto area = settings.area;
    const auto subjects = settings.subject_boxes;
    settings = authored;
    if (settings.area_mode == int(ParticleAreaMode::SpawnArea)) settings.area = area;
    settings.subject_boxes = subjects;
    set_subject_plane(subject_plane);
    if (settings.speed > 0.f) motion_speed = settings.speed;
    if (settings.subject_knock <= 0.f) subject_motion.valid = false;
    if (!settings.uses_subject_bounce() && !(settings.shape == 4 && settings.rain_splashes > 0.f))
        subject_alpha.reset();
    const auto generation = motion.generation();
    if (!was_one_shot && one_shot()) {
        if (showing) trigger();
        else motion.set_burst_idle();
    } else {
        motion.update(settings, 0., motion_speed);
    }
    if (settings.avoid_subject > 0.f && !settings.uses_subject_bounce() &&
        !subjects.count && generation != motion.generation())
        pending_avoid_generation = motion.generation();
    ++revision;
}

void ParticleEmitter::place(const ParticleAreaRegion &area, const SubjectAvoidBoxes &subjects, float plane, bool replay) {
    const auto desired = settings.area_mode == int(ParticleAreaMode::SpawnArea) ? area : ParticleAreaRegion{};
    const bool area_changed = !equal_area_region(settings.area, desired);
    const bool changed = area_changed || (follows_subject(settings.depth_placement) && subject_plane != plane);
    if (replay && placed && !one_shot() && area_changed && settings.area.active && desired.active)
        motion.move_replay_area(settings, desired);
    const bool first_subject = subjects.count && !settings.subject_boxes.count &&
                               (time == 0. || pending_avoid_generation == motion.generation());
    const bool initial_area = !placed && desired.active;
    settings.area = desired;
    settings.subject_boxes = subjects;
    set_subject_plane(plane);
    const bool initial_avoid = settings.avoid_subject > 0.f && !settings.uses_subject_bounce() &&
                               subjects.count && (!placed || first_subject);
    if (initial_area || initial_avoid) {
        if (!one_shot()) motion.reset_area(settings, motion_speed);
        else if (!placed && !motion.is_burst_idle()) trigger();
        else motion.update(settings, 0., motion_speed);
        ++revision;
    } else if (changed) {
        motion.update(settings, 0., motion_speed);
        ++revision;
    }
    placed = true;
    if (subjects.count) pending_avoid_generation = 0;
}

void ParticleEmitter::tick(double seconds, bool waiting_for_art) {
    if (one_shot()) {
        if (motion.is_burst_idle() || waiting_for_art || burst_start == BurstStart::WaitingForDraw) return;
        if (burst_start == BurstStart::FirstTick) {
            // This interval includes the first draw, which can be a long shader warmup.
            burst_start = BurstStart::Running;
            return;
        }
    }
    const double elapsed = seconds * settings.speed;
    if (elapsed > 0.) {
        time += elapsed;
        const auto contacts = subject_space.contact_space(subject_alpha.get());
        motion.update(settings, elapsed, motion_speed, .65f,
                      subject_motion.valid ? &subject_motion : nullptr,
                      subject_alpha ? &contacts : nullptr);
        ++revision;
    }
    // A captured swipe belongs to the next video tick, including at 15 fps.
    subject_motion.valid = false;
}

void ParticleEmitter::adopt_emitter_state(const ParticleEmitter &source) {
    settings = source.settings;
    time = source.time;
    motion_speed = source.motion_speed > 0.f ? source.motion_speed : motion_speed;
    subject_plane = source.subject_plane;
    placed = source.placed;
    burst_start = source.burst_start;
    pending_avoid_generation = source.pending_avoid_generation;
    subject_space = source.subject_space;
    motion = source.motion;
    ++revision;
}
}
