#include "effects/particle_motion_internal.hpp"

namespace glowbox {
using namespace motion_detail;

namespace {
enum class ParticleLifecycle { Ordinary, Burn, Blink, Float, DirectionalBurst };

ParticleLifecycle particle_lifecycle(const ParticleSettings &s) {
    if (s.has_burn_lifetime()) return ParticleLifecycle::Burn;
    if (uses_blink_lifecycle(s)) return ParticleLifecycle::Blink;
    if (s.playback_mode != int(PlaybackMode::OneShotBurst) && is_custom_float_lifecycle(s))
        return ParticleLifecycle::Float;
    if (s.playback_mode == int(PlaybackMode::OneShotBurst) && is_directional_mode(s)) {
        const vec2 flow = directional_flow(s);
        if (std::hypot(flow.x, flow.y) > 1e-3f) return ParticleLifecycle::DirectionalBurst;
    }
    return ParticleLifecycle::Ordinary;
}

bool uses_fractional_phase(ParticleLifecycle lifecycle) {
    return lifecycle == ParticleLifecycle::Blink || lifecycle == ParticleLifecycle::Float;
}

float wrap_axis(float position, float visible_size, float current_margin, float next_margin,
                bool &wrapped) {
    const float lower = -current_margin;
    const float upper = visible_size + current_margin;
    if (position >= lower && position < upper) return position;

    const double span = double(visible_size) + 2.0 * double(next_margin);
    const double offset = position >= upper ? double(position - upper)
                                             : double(position + current_margin);
    double wrapped_offset = std::fmod(offset, span);
    if (wrapped_offset < 0) wrapped_offset += span;
    wrapped = true;
    return float(-double(next_margin) + wrapped_offset);
}

double blink_period(const ParticleState &particle, const ParticleSettings &settings) {
    const float cadence = std::clamp(settings.blink_rhythm, min_blink_rate, 3.f);
    return (3.4 + 4.4 * double(particle.grain)) / double(cadence);
}

double float_period(const ParticleState &particle) {
    return 3.8 + 3.6 * double(particle.grain);
}

double appearance_lifetime(const ParticleState &particle) {
    return 2.6 + 3.4 * double(particle.grain);
}

void advance_fractional_phase(ParticleState &particle, double elapsed_seconds,
                              double period, float visible_end) {
    if (elapsed_seconds <= 0) return;
    const double phase_step = elapsed_seconds / period;
    const double next_phase = double(particle.phase) + phase_step;
    double cycle_pos = std::fmod(next_phase, 1.0);
    if (cycle_pos < 0) cycle_pos += 1.0;
    particle.phase = float(cycle_pos);
    if (next_phase >= 1.0) {
        particle.relocated = false;
        reset_particle_knock(particle);
        reset_particle_contact(particle);
        particle.appearance_age = std::min(1.f, particle.phase / visible_end);
    } else {
        particle.appearance_age = std::min(1.f, particle.appearance_age + float(phase_step / visible_end));
    }
}

void relocate_hidden_phase(unsigned id, ParticleState &particle, const ParticleSettings &settings,
                           double elapsed_seconds, bool is_new, bool area_member,
                           bool defer_relocation, float relocate_at, float visible_end) {
    if (elapsed_seconds > 0 && particle.phase >= relocate_at && !particle.relocated &&
        !is_new && !defer_relocation) {
        ++particle.cycle;
        particle.appearance_age = 0.f;
        particle.relocated = true;
        reset_particle_knock(particle);
        reset_particle_contact(particle);
        const float next_depth = hash(float(id + 331) + float(particle.cycle) * 17.9f, settings.seed);
        particle.depth_sample = next_depth;
        particle.plane = base_particle_plane(settings, next_depth);
        particle.position = bias_ambient_spawn(id, particle.cycle, particle.plane, settings, area_member, false);
        particle.velocity.x *= .25f;
        particle.velocity.y *= .25f;
    } else if (particle.phase < visible_end) {
        particle.relocated = false;
    }
}

void update_phased_lifecycle(unsigned id, ParticleState &particle, const ParticleSettings &settings,
                             double elapsed_seconds, bool is_new, bool area_member,
                             float near_plane, float far_plane, bool defer_relocation,
                             bool blink_mode) {
    const double period = blink_mode ? blink_period(particle, settings) : float_period(particle);
    const float swell_end = blink_mode ? .16f : .18f;
    const float fade_start = blink_mode ? .44f : .68f;
    const float visible_end = blink_mode ? blink_visible_end : float_visible_end;
    const float relocate_at = blink_mode ? .84f : .90f;

    if (!is_new)
        advance_fractional_phase(particle, elapsed_seconds, period, visible_end);

    const float swell = smoothstep(0.f, swell_end, particle.phase);
    const float fade_out = 1.f - smoothstep(fade_start, visible_end, particle.phase);
    const float active = particle.phase < visible_end ? swell * fade_out : 0.f;
    particle.opacity = active;
    if (blink_mode) {
        particle.energy = active;
        particle.tint_mix = particle.phase >= .42f ? smoothstep(.42f, .70f, particle.phase) : 0.f;
        particle.rise_tumble_progress = particle.tint_mix;
    } else {
        const float pulse_wave = .5f + .5f * std::cos(particle.phase * float(tau) * 2.f);
        particle.energy = active * lerp(1.f, .35f + .65f * pulse_wave, settings.pulse);
        particle.tint_mix = 0.f;
        particle.rise_tumble_progress = 0.f;
    }

    relocate_hidden_phase(id, particle, settings, elapsed_seconds, is_new, area_member,
                          defer_relocation, relocate_at, visible_end);
    particle.plane = std::clamp(particle.plane, near_plane, far_plane);
}

void update_burn_appearance(ParticleState &particle, const ParticleSettings &settings) {
    particle.appearance_age = particle.life;
    const float heat_left = age_envelope(particle.life, settings.heat, settings.fade_age());
    const float flicker = .86f + .14f * std::sin(particle.phase);
    if (settings.heat_updraft) {
        particle.energy = heat_left * flicker;
    } else {
        particle.energy = glow_pulse(particle.phase, settings.pulse);
    }
    particle.tint_mix = std::clamp(1.f - heat_left, 0.f, 1.f);
    // Remember the previous frame's tumble progression independently of its visible fade.
    const float lift = settings.rise_lift();
    const float lift_end_age = particle_cooling_end_age(lift);
    particle.rise_tumble_progress = lift == settings.heat && lift_end_age == settings.fade_age()
        ? particle.tint_mix
        : std::clamp(1.f - age_envelope(particle.life, lift, lift_end_age), 0.f, 1.f);
    particle.opacity = smoothstep(0.f, .08f, particle.life) *
                       (1.f - smoothstep(.82f, 1.f, particle.life));
}

void update_burn_lifecycle(unsigned id, ParticleState &particle, const ParticleSettings &settings,
                           double elapsed_seconds, bool is_new, bool area_member,
                           float required_margin, bool defer_relocation) {
    const double lifetime = appearance_lifetime(particle);
    if (elapsed_seconds > 0 && !is_new) {
        const double next_life = double(particle.life) + elapsed_seconds / lifetime;
        if (next_life >= 1.0 && !defer_relocation) {
            // Replace cooled material while invisible, never reheat a visible cinder on the same path.
            ++particle.cycle;
            particle.appearance_age = 0.f;
            reset_particle_knock(particle);
            reset_particle_contact(particle);
            particle.depth_sample = hash(float(id + 203) + float(particle.cycle) * 13.7f, settings.seed);
            particle.plane = base_particle_plane(settings, particle.depth_sample);
            particle.life = 0;
            const vec2 flow = particle_entry_flow(settings);
            const bool has_flow = is_directional_mode(settings) && std::hypot(flow.x, flow.y) > 1e-3f;
            if (has_flow) {
                place_directional_birth(id, particle, settings, flow, required_margin, .5f);
            } else {
                particle.position = bias_ambient_spawn(id, particle.cycle, particle.plane, settings, area_member, false);
                particle.birth_progress = 1.f;
                particle.birth_duration = .15f;
            }
        } else {
            // Move renews the hidden appearance after both lifecycles have advanced.
            particle.life = float(std::min(next_life, 1.0));
        }
        const float phase_rate = settings.heat_updraft ? 2.4f + 2.f * (1.f - particle.grain) : .6f + particle.grain;
        particle.phase = float(std::remainder(double(particle.phase) + double(phase_rate) * elapsed_seconds, tau));
    }

    update_burn_appearance(particle, settings);
}

// Spread wrapped particles out so they do not march back in this weird looking uniform line.
float break_up_the_conga_line(unsigned id, uint64_t cycle, const ParticleSettings &settings) {
    const vec2 flow = directional_flow(settings);
    const float flow_speed = std::hypot(flow.x, flow.y);
    const float transit = std::clamp(canvas_height / std::max(flow_speed, 120.f), .45f, 2.6f);
    return hash(float(id + 2311) + float(cycle) * 61.7f, settings.seed) * transit;
}

bool wait_your_turn_offscreen(ParticleState &particle, double &elapsed_seconds, bool is_new) {
    if (particle.respawn_delay <= 0.f) return false;
    if (elapsed_seconds <= 0.0 || is_new) {
        particle.opacity = 0.f;
        particle.energy = 0.f;
        return true;
    }
    const float dt = float(elapsed_seconds);
    if (dt < particle.respawn_delay) {
        particle.respawn_delay -= dt;
        particle.opacity = 0.f;
        particle.energy = 0.f;
        return true;
    }
    elapsed_seconds = double(dt - particle.respawn_delay);
    particle.respawn_delay = 0.f;
    return false;
}

void respawn_in_area(unsigned id, ParticleState &particle, const ParticleSettings &settings,
                     float required_margin, bool immediate_visible = false) {
    ++particle.cycle;
    particle.appearance_age = 0.f;
    particle.respawn_delay = 0.f;
    reset_particle_knock(particle);
    reset_particle_contact(particle);
    particle.depth_sample = hash(float(id + 203) + float(particle.cycle) * 13.7f, settings.seed);
    particle.plane = base_particle_plane(settings, particle.depth_sample);
    particle.relocated = false;
    const vec2 flow = particle_entry_flow(settings);
    const bool directional = is_directional_mode(settings) && std::hypot(flow.x, flow.y) > 1e-3f;
    if (!immediate_visible && directional) {
        place_directional_birth(id, particle, settings, flow, required_margin, .5f);
        particle.life = settings.has_burn_lifetime() ? 0.f : 1.f;
        particle.opacity = particle.life * particle.birth_progress;
        return;
    }

    particle.position = bias_ambient_spawn(id, particle.cycle, particle.plane, settings, true, false);
    particle.margin = required_margin;
    particle.velocity.x *= .35f;
    particle.velocity.y *= .35f;
    particle.birth_duration = .15f;
    if (!immediate_visible) {
        particle.life = 0.f;
        particle.opacity = 0.f;
        particle.birth_progress = 0.f;
        return;
    }
    particle.birth_progress = 1.f;
    if (settings.has_burn_lifetime()) {
        particle.life = hash(float(id + 613) + float(particle.cycle) * 7.3f, settings.seed);
        update_burn_appearance(particle, settings);
    } else if (!uses_blink_lifecycle(settings) && !is_custom_float_lifecycle(settings)) {
        particle.life = 1.f;
        particle.opacity = 1.f;
    } else {
        particle.life = 0.f;
        particle.opacity = 0.f;
    }
}
} // namespace

FrameMotionContext ParticleMotion::build_frame_context(const ParticleSettings &settings) const {
    float near_plane = .45f;
    float far_plane = 1.f;
    plane_bounds(settings, near_plane, far_plane);
    return make_motion_context(settings, elapsed_time_, gust_phase_, flutter_phase_,
                               near_plane, far_plane);
}

void ParticleMotion::reset_simulation_state(const ParticleSettings &settings) {
    seed_ = settings.seed;
    particles_.clear();
    splashes_.clear();
    elapsed_time_ = 0;
    gust_phase_ = 0;
    flutter_phase_ = 0;
    initialized_ = true;
    ++generation_;
}

void ParticleMotion::update(const ParticleSettings &settings, double elapsed_particle_seconds,
                            float motion_speed, float pixel_radius,
                            const SubjectMotionField *subject_motion,
                            const SubjectContactSpace *subject_contacts) {
    advance(settings, elapsed_particle_seconds, motion_speed, pixel_radius, std::nullopt,
            subject_motion, subject_contacts);
}

void ParticleMotion::advance(const ParticleSettings &settings, double elapsed_particle_seconds,
                             float motion_speed, float pixel_radius, std::optional<size_t> matched_count,
                             const SubjectMotionField *subject_motion,
                             const SubjectContactSpace *subject_contacts) {
    const double elapsed = std::isfinite(elapsed_particle_seconds)
                               ? std::max(0.0, elapsed_particle_seconds)
                               : 0.0;
    const bool one_shot = settings.playback_mode == int(PlaybackMode::OneShotBurst);
    // An in-flight burst keeps its particles and schedule when the seed changes.
    if (!initialized_ || (!one_shot && seed_ != settings.seed)) {
        last_settings_ = settings;
        last_motion_speed_ = motion_speed;
        has_settings_ = true;
        cover_pixel_radius(pixel_radius);
        reset(settings, motion_speed);
        return;
    }

    // Switching back to Continuous wakes an expired one-shot source seamlessly.
    if (!one_shot) {
        burst_active_ = false;
        burst_idle_ = false;
    } else if (burst_idle_) {
        last_settings_ = settings;
        last_motion_speed_ = motion_speed;
        return;
    }

    const auto previous_lifecycle = particle_lifecycle(last_settings_);
    const auto next_lifecycle = particle_lifecycle(settings);
    if (previous_lifecycle != next_lifecycle) {
        for (size_t id = 0; id < particles_.size(); ++id) {
            auto &p = particles_[id];
            if (previous_lifecycle == ParticleLifecycle::Burn) p.appearance_age = p.life;
            if (uses_fractional_phase(previous_lifecycle) != uses_fractional_phase(next_lifecycle))
                p.phase = uses_fractional_phase(next_lifecycle) ? p.start.y : float(std::remainder(double(id) * 2.4, tau));
            p.life = next_lifecycle == ParticleLifecycle::Burn
                ? hash(float(id + 613) + float(p.cycle) * 7.3f, settings.seed) : 1.f;
            // A live burst can finish its new fade even when its old motion had no age limit.
            if (one_shot && p.burst_spawned && !p.burst_expired) {
                p.life = std::min(p.appearance_age, .65f);
                if (next_lifecycle == ParticleLifecycle::Blink) p.phase = std::min(p.appearance_age, .44f);
            }
            p.relocated = false;
        }
    }
    // Density and depth edits keep surviving particle identities and their live splash contacts.
    if (plane_mapping_changed(last_settings_, settings)) {
        remap_planes(last_settings_, settings);
    }
    last_settings_ = settings;
    last_motion_speed_ = motion_speed;
    has_settings_ = true;
    cover_pixel_radius(pixel_radius);

    const size_t previous_count = particles_.size();
    const size_t count = std::min<size_t>(settings.count, max_particles);
    if (particles_.size() > count) particles_.resize(count);
    while (particles_.size() < count) {
        // Move fades incoming-only particles into an established field. A live density edit creates births.
        append_particle(settings, unsigned(particles_.size()), matched_count.has_value());
        if (matched_count) continue;
        auto &added = particles_.back();
        added.appearance_age = 0.f;
        if (settings.has_burn_lifetime()) added.life = 0.f;
        if (one_shot) {
            added.burst_spawned = true;
            added.burst_expired = true;
            added.opacity = 0.f;
            added.energy = 0.f;
        } else {
            added.birth_progress = 0.f;
        }
    }

    const float swirl = std::max(.25f, settings.swirl_size);
    const double gust_frequency = .7 / double(swirl);
    gust_phase_ = std::remainder(gust_phase_ + gust_frequency * elapsed, tau);
    flutter_phase_ = std::remainder(flutter_phase_ + .8 * elapsed, tau);
    elapsed_time_ += elapsed;

    const bool track_rain = settings.shape == 4 && settings.rain_splashes > 0.f;
    const bool track_bounce = settings.uses_subject_bounce();
    if (!track_rain) {
        splashes_.clear();
    } else if (elapsed > 0.0 && !splashes_.empty()) {
        for (auto &splash : splashes_) splash.age += float(elapsed);
        splashes_.erase(std::remove_if(splashes_.begin(), splashes_.end(),
            [](const RainSplash &s) { return s.age >= .3f || s.strength == 0.f; }),
            splashes_.end());
    }

    const FrameMotionContext ctx = build_frame_context(settings);

    if (one_shot) {
        burst_elapsed_ += elapsed;
        bool any_not_expired = !splashes_.empty();
        for (size_t i = 0; i < particles_.size(); ++i) {
            auto &p = particles_[i];
            if (p.burst_expired) {
                p.opacity = 0.f;
                p.energy = 0.f;
                continue;
            }
            if (!p.burst_spawned) {
                if (burst_elapsed_ < double(p.burst_delay)) {
                    p.opacity = 0.f;
                    p.energy = 0.f;
                    any_not_expired = true;
                    continue;
                }
                const float required_margin = safe_margin(settings, p, motion_speed, maximum_pixel_radius_);
                spawn_burst_particle(unsigned(i), p, settings, required_margin, ctx);
                const double initial_step = std::min(elapsed, std::max(0.0, burst_elapsed_ - double(p.burst_delay)));
                update_particle(unsigned(i), p, settings, ctx, initial_step,
                                motion_speed, false, true, subject_motion, subject_contacts);
                if (!p.burst_expired) any_not_expired = true;
                continue;
            }
            update_particle(unsigned(i), p, settings, ctx, elapsed,
                            motion_speed, false, true, subject_motion, subject_contacts);
            if (!p.burst_expired) any_not_expired = true;
        }
        if (any_not_expired) {
            burst_last_live_time_ = burst_elapsed_;
        } else if (burst_elapsed_ >= double(settings.burst_duration)) {
            const bool bounce_fall_off = track_bounce && settings.bounce_end == int(BounceEnd::FallOffScreen);
            const double contact_tail = track_bounce ? (bounce_fall_off ? 2.85 : 1.20)
                                                     : (track_rain ? .32 : 0.0);
            if (burst_elapsed_ >= burst_last_live_time_ + contact_tail)
                set_burst_idle();
        }
        return;
    }

    for (size_t i = 0; i < particles_.size(); ++i) {
        const bool is_new = i >= previous_count;
        const double step_elapsed = is_new ? 0.0 : elapsed;
        update_particle(unsigned(i), particles_[i], settings, ctx, step_elapsed,
                        motion_speed, is_new, i < matched_count.value_or(0),
                        subject_motion, subject_contacts);
    }
}

void ParticleMotion::cover_pixel_radius(float radius) {
    if (!std::isfinite(radius)) return;
    const float covered_radius = std::clamp(radius, .65f, 650.f);
    if (covered_radius <= maximum_pixel_radius_) return;
    maximum_pixel_radius_ = covered_radius;
    if (!has_settings_) return;

    for (ParticleState &particle : particles_) {
        particle.margin = std::max(particle.margin,
                                   safe_margin(last_settings_, particle, last_motion_speed_,
                                               maximum_pixel_radius_));
    }
}

void ParticleMotion::reset(const ParticleSettings &settings, float motion_speed) {
    reset_simulation_state(settings);

    const size_t count = std::min<size_t>(settings.count, max_particles);
    particles_.reserve(count);
    for (size_t i = 0; i < count; ++i) append_particle(settings, unsigned(i));
    if (settings.playback_mode == int(PlaybackMode::OneShotBurst)) {
        set_burst_idle();
        return;
    }
    burst_active_ = false;
    burst_idle_ = false;
    burst_elapsed_ = 0;
    burst_last_live_time_ = 0;
    const FrameMotionContext ctx = build_frame_context(settings);
    for (size_t i = 0; i < count; ++i)
        update_particle(unsigned(i), particles_[i], settings, ctx, 0, motion_speed, true);
}

void ParticleMotion::reset_area(const ParticleSettings &settings, float motion_speed) {
    last_settings_ = settings;
    last_motion_speed_ = motion_speed;
    has_settings_ = true;
    reset(settings, motion_speed);
}

void ParticleMotion::move_replay_area(const ParticleSettings &previous, const ParticleAreaRegion &area) {
    const auto &from = previous.area;
    const float det = from.axis_u.x * from.axis_v.y - from.axis_u.y * from.axis_v.x;
    for (unsigned id = 0; id < particles_.size(); ++id) {
        auto &p = particles_[id];
        if (!particle_uses_area(p, previous)) continue;
        vec2 uv;
        if (std::abs(det) > 1e-3f) {
            const float dx = p.position.x - from.origin.x, dy = p.position.y - from.origin.y;
            uv.x = (dx * from.axis_v.y - dy * from.axis_v.x) / det;
            uv.y = (from.axis_u.x * dy - from.axis_u.y * dx) / det;
        } else {
            // A mirror can flatten the box exactly. Restore each dot's seeded coordinates.
            uv = area_spawn_coordinates(id, p.cycle, previous.seed);
        }
        p.position = area_point(area, uv.x, uv.y);
        if (!p.bounced) {
            // Start a fresh contact check so a layout shift cannot register a false hit.
            p.contact_initialized = false;
            p.contact_suppressed = false;
            p.rain_suppressed = 0.f;
        }
    }
}

void ParticleMotion::set_burst_idle() {
    burst_active_ = false;
    burst_idle_ = true;
    splashes_.clear();
    for (auto &p : particles_) {
        p.burst_spawned = true;
        p.burst_expired = true;
        p.respawn_delay = 0.f;
        p.opacity = 0.f;
        p.energy = 0.f;
        reset_particle_knock(p);
        reset_particle_contact(p);
    }
}

void ParticleMotion::trigger_burst(const ParticleSettings &settings, float motion_speed) {
    last_settings_ = settings;
    last_motion_speed_ = motion_speed;
    has_settings_ = true;
    cover_pixel_radius(maximum_pixel_radius_);
    reset_simulation_state(settings);

    const size_t count = std::min<size_t>(settings.count, max_particles);
    if (count == 0) {
        burst_active_ = false;
        burst_idle_ = true;
        burst_elapsed_ = 0;
        burst_last_live_time_ = 0;
        return;
    }

    burst_active_ = true;
    burst_idle_ = false;
    burst_elapsed_ = 0;
    burst_last_live_time_ = 0;

    particles_.reserve(count);
    const FrameMotionContext ctx = build_frame_context(settings);
    const float duration = std::clamp(settings.burst_duration, .5f, 10.f);
    for (size_t i = 0; i < count; ++i) {
        append_particle(settings, unsigned(i));
        auto &p = particles_.back();
        const float stagger = i == 0 ? 0.f
            : hash(float(i + 409) + float(generation_) * 13.7f, settings.seed);
        p.burst_delay = stagger * duration;
        p.burst_spawned = false;
        p.burst_expired = false;
        p.opacity = 0.f;
        p.energy = 0.f;
        if (p.burst_delay <= 0.f) {
            const float required_margin = safe_margin(settings, p, motion_speed, maximum_pixel_radius_);
            spawn_burst_particle(unsigned(i), p, settings, required_margin, ctx);
            update_particle(unsigned(i), p, settings, ctx, 0.0, motion_speed, false, true);
        }
    }
}

void ParticleMotion::spawn_burst_particle(unsigned id, ParticleState &particle,
                                          const ParticleSettings &settings, float required_margin,
                                          const FrameMotionContext &ctx) {
    particle.burst_spawned = true;
    particle.burst_expired = false;
    particle.relocated = false;
    particle.respawn_delay = 0.f;
    reset_particle_knock(particle);
    reset_particle_contact(particle);
    ++particle.cycle;
    particle.appearance_age = 0.f;
    particle.depth_sample = hash(float(id + 203) + float(particle.cycle) * 13.7f, settings.seed);
    particle.plane = base_particle_plane(settings, particle.depth_sample);

    const bool area_member = particle_uses_area(particle, settings);
    const vec2 flow = ctx.entry_flow;
    const bool directional = ctx.has_directional_flow;
    particle.phase = ctx.blink ? 0.f : float(std::remainder(double(id) * 2.4, tau));
    if (directional) {
        place_directional_birth(id, particle, settings, flow, required_margin, .35f);
        particle.life = settings.has_burn_lifetime() ? 0.f : 1.f;
        particle.opacity = 1.f;
    } else {
        particle.position = bias_ambient_spawn(id, particle.cycle, particle.plane, settings, area_member, false);
        particle.margin = required_margin;
        particle.life = 0.f;
        particle.birth_progress = 1.f;
        particle.birth_duration = .15f;
        particle.opacity = 0.f;
    }

    float relax_rate = 5.f;
    compute_target_velocity(settings, particle, ctx, particle.velocity, relax_rate);
}

void ParticleMotion::append_particle(const ParticleSettings &settings, unsigned id, bool prefill) {
    ParticleState particle;
    particle.start = {hash(float(id + 1), settings.seed), hash(float(id + 832), settings.seed)};
    particle.grain = hash(float(id + 492), settings.seed);
    particle.depth_sample = hash(float(id + 203), settings.seed);
    // Area membership belongs to the particle, including after a Move to a differently seeded source.
    particle.area_sample = hash(float(id + 907), settings.seed);
    particle.plane = base_particle_plane(settings, particle.depth_sample);
    particle.spin_angle = particle.start.x * float(tau);
    // Legacy flecks on blinking shapes use the underlying shape's phase for their first flicker.
    const bool blink_phase = uses_blink_lifecycle(settings) && (!settings.heat_updraft || settings.fleck);
    const bool float_phase = !settings.has_burn_lifetime() && is_custom_float_lifecycle(settings);
    particle.phase = (blink_phase || float_phase)
        ? (prefill ? particle.start.y : 0.f)
        : float(std::remainder(double(id) * 2.4, tau));
    // A prefilled field starts with a mix of ages. Later births start at zero.
    if (settings.has_burn_lifetime()) {
        particle.appearance_age = prefill ? hash(float(id + 613), settings.seed) : 0.f;
        particle.life = particle.appearance_age;
    } else {
        if (blink_phase) particle.appearance_age = std::min(1.f, particle.phase / blink_visible_end);
        else if (float_phase) particle.appearance_age = std::min(1.f, particle.phase / float_visible_end);
        else if (prefill) particle.appearance_age = hash(float(id + 613), settings.seed);
        particle.life = 1.f;
    }
    particle.relocated = false;
    particle.birth_duration = .15f;
    particle.margin = safe_margin(settings, particle, last_motion_speed_, maximum_pixel_radius_);
    const bool use_area = particle_uses_area(particle, settings);
    vec2 flow{};
    if (!prefill && is_directional_mode(settings)) flow = particle_entry_flow(settings);
    if (flow.x * flow.x + flow.y * flow.y > 1e-6f) {
        place_directional_birth(id, particle, settings, flow, particle.margin, .5f);
    } else if (use_area) {
        particle.position = is_directional_mode(settings)
            ? directional_initial_area_spawn(id, particle.plane, settings)
            : bias_ambient_spawn(id, 0, particle.plane, settings, true, true);
    } else {
        particle.position = is_directional_mode(settings)
            ? respect_personal_space(
                  id, 0, particle.plane, settings,
                  {particle.start.x * canvas_width, particle.start.y * canvas_height},
                  [&](unsigned attempt) {
                      return vec2{
                          hash(float(id + 1400 + attempt * 71), settings.seed) * canvas_width,
                          hash(float(id + 2900 + attempt * 97), settings.seed) * canvas_height,
                      };
                  })
            : bias_ambient_spawn(id, 0, particle.plane, settings, false, true);
    }
    particles_.push_back(particle);
}

void ParticleMotion::remap_planes(const ParticleSettings &previous, const ParticleSettings &current) {
    float old_near = .45f, old_far = 1.f;
    float new_near = .45f, new_far = 1.f;
    plane_bounds(previous, old_near, old_far);
    plane_bounds(current, new_near, new_far);
    const float old_span = old_far - old_near;

    for (ParticleState &particle : particles_) {
        if (particle.bounced) continue;
        if (old_span > .0001f) {
            const float normalized = std::clamp((particle.plane - old_near) / old_span, 0.f, 1.f);
            particle.plane = lerp(new_near, new_far, normalized);
        } else {
            particle.plane = base_particle_plane(current, particle.depth_sample);
        }
    }
}

void ParticleMotion::update_burst_particle(unsigned id, ParticleState &particle,
                                           const ParticleSettings &settings, const FrameMotionContext &ctx,
                                           double elapsed_seconds, float required_margin,
                                           bool is_new, bool area_member) {
    const double step = is_new ? 0.0 : elapsed_seconds;
    if (settings.has_burn_lifetime()) {
        const double lifetime = appearance_lifetime(particle);
        const double next_life = double(particle.life) + step / lifetime;
        update_burn_lifecycle(id, particle, settings, step, is_new, area_member, required_margin, true);
        if (next_life >= 1.0) particle.burst_expired = true;
    } else if (ctx.blink) {
        const double next_phase = double(particle.phase) + step / blink_period(particle, settings);
        update_phased_lifecycle(id, particle, settings, step, is_new, area_member,
                                ctx.near_plane, ctx.far_plane, true, true);
        if (next_phase >= blink_visible_end) particle.burst_expired = true;
    } else if (ctx.has_directional_flow) {
        if (step > 0) particle.life = std::min(1.f, particle.life + float(step) * 2.5f);
        particle.appearance_age = std::min(1.f, particle.appearance_age + float(step / appearance_lifetime(particle)));
        particle.opacity = smoothstep(0.f, .12f, particle.life);
        particle.energy = particle.opacity;
        particle.tint_mix = 0.f;
        particle.rise_tumble_progress = 0.f;
        if (burst_elapsed_ - double(particle.burst_delay) > 20.0) particle.burst_expired = true;
    } else {
        const double lifetime = 2.4 + 1.6 * double(particle.grain);
        const double next_life = double(particle.life) + step / lifetime;
        particle.life = float(std::min(next_life, 1.0));
        particle.appearance_age = particle.life;
        const float fade = smoothstep(0.f, .18f, particle.life) *
                           (1.f - smoothstep(.65f, 1.f, particle.life));
        particle.opacity = fade;
        particle.energy = fade;
        particle.tint_mix = 0.f;
        particle.rise_tumble_progress = 0.f;
        if (next_life >= 1.0) particle.burst_expired = true;
    }
    if (!settings.has_burn_lifetime() && !ctx.blink && settings.pulse > 0.f) {
        const float age = float(burst_elapsed_ - particle.burst_delay);
        particle.energy *= glow_pulse(particle.phase + (.6f + particle.grain) * age, settings.pulse);
    }
    const float active_margin = std::max(particle.margin, required_margin);
    if (area_member) {
        const float outside_dist = area_outside_distance(particle.position, settings);
        const float fade_range = area_fade_range(settings);
        particle.opacity *= 1.f - smoothstep(0.f, fade_range, outside_dist);
        float min_x = 0.f, min_y = 0.f, max_x = canvas_width, max_y = canvas_height;
        area_bounds_enclosing_canvas(settings.area, active_margin, min_x, min_y, max_x, max_y);
        const bool out_of_canvas = particle.position.x < min_x || particle.position.x >= max_x ||
                                   particle.position.y < min_y || particle.position.y >= max_y;
        if (outside_dist >= fade_range || out_of_canvas) particle.burst_expired = true;
        else if (particle.position.x >= 0.f && particle.position.x < canvas_width &&
                 particle.position.y >= 0.f && particle.position.y < canvas_height)
            particle.margin = required_margin;
        else particle.margin = active_margin;
    } else {
        const bool out_of_canvas = particle.position.x < -active_margin ||
                                   particle.position.x >= canvas_width + active_margin ||
                                   particle.position.y < -active_margin ||
                                   particle.position.y >= canvas_height + active_margin;
        if (ctx.has_directional_flow && out_of_canvas) particle.burst_expired = true;
        else if (particle.position.x >= 0.f && particle.position.x < canvas_width &&
                 particle.position.y >= 0.f && particle.position.y < canvas_height)
            particle.margin = required_margin;
        else particle.margin = active_margin;
    }
    particle.birth_progress = std::min(1.f, particle.birth_progress +
                                       float(elapsed_seconds) / std::max(.05f, particle.birth_duration));
    particle.opacity *= smoothstep(0.f, 1.f, particle.birth_progress);
    if (particle.burst_expired) {
        particle.opacity = 0.f;
        particle.energy = 0.f;
        reset_particle_knock(particle);
        reset_particle_contact(particle);
    }
}

void ParticleMotion::update_continuous_particle(unsigned id, ParticleState &particle,
                                                const ParticleSettings &settings, const FrameMotionContext &ctx,
                                                double elapsed_seconds, float required_margin,
                                                bool is_new, bool defer_relocation,
                                                bool area_member, uint64_t previous_cycle) {
    if (settings.has_burn_lifetime()) {
        update_burn_lifecycle(id, particle, settings, is_new ? 0.0 : elapsed_seconds, is_new,
                              area_member, required_margin, defer_relocation);
    } else if (ctx.blink || ctx.custom_float) {
        update_phased_lifecycle(id, particle, settings, is_new ? 0.0 : elapsed_seconds, is_new,
                                area_member, ctx.near_plane, ctx.far_plane, defer_relocation, ctx.blink);
    } else {
        if (elapsed_seconds > 0 && !is_new) {
            particle.life = std::min(1.f, particle.life + float(elapsed_seconds) * 1.6f);
            particle.appearance_age = std::min(1.f, particle.appearance_age +
                float(elapsed_seconds / appearance_lifetime(particle)));
            particle.phase = float(std::remainder(
                double(particle.phase) + double(.6f + particle.grain) * elapsed_seconds, tau));
        }
        particle.energy = glow_pulse(particle.phase, settings.pulse);
        particle.opacity = smoothstep(0.f, .12f, particle.life);
        particle.tint_mix = 0.f;
        particle.rise_tumble_progress = 0.f;
    }

    if (defer_relocation) {
        particle.birth_progress = std::min(1.f, particle.birth_progress +
                                           float(elapsed_seconds) / std::max(.05f, particle.birth_duration));
        return;
    }
    const bool relocated_in_lifecycle = particle.cycle != previous_cycle;
    const float active_margin = std::max(particle.margin, required_margin);
    if (area_member) {
        const float outside_dist = area_outside_distance(particle.position, settings);
        const float fade_range = area_fade_range(settings);
        particle.opacity *= 1.f - smoothstep(0.f, fade_range, outside_dist);
        float min_x = 0.f, min_y = 0.f, max_x = canvas_width, max_y = canvas_height;
        area_bounds_enclosing_canvas(settings.area, active_margin, min_x, min_y, max_x, max_y);
        const bool out_of_canvas = particle.position.x < min_x ||
                                   particle.position.x >= max_x ||
                                   particle.position.y < min_y ||
                                   particle.position.y >= max_y;
        if (!relocated_in_lifecycle && (outside_dist >= fade_range || out_of_canvas)) {
            const bool immediate_visible = !is_new && elapsed_seconds <= 0.0 && settings.speed <= 0.f;
            respawn_in_area(id, particle, settings, required_margin, immediate_visible);
        } else if (!relocated_in_lifecycle && particle.position.x >= 0.f && particle.position.x < canvas_width &&
                   particle.position.y >= 0.f && particle.position.y < canvas_height) {
            particle.margin = required_margin;
        } else if (!relocated_in_lifecycle) {
            particle.margin = active_margin;
        }
    } else if (!relocated_in_lifecycle) {
        bool wrapped_x = false;
        bool wrapped_y = false;
        particle.position.x = wrap_axis(particle.position.x, canvas_width, active_margin,
                                        required_margin, wrapped_x);
        particle.position.y = wrap_axis(particle.position.y, canvas_height, active_margin,
                                        required_margin, wrapped_y);
        if (wrapped_x || wrapped_y) {
            ++particle.cycle;
            particle.appearance_age = 0.f;
            const bool was_knocked = particle.knocked;
            reset_particle_knock(particle);
            reset_particle_contact(particle);
            particle.margin = required_margin;
            if (settings.has_burn_lifetime()) {
                if (uses_updraft_origin(settings))
                    place_directional_birth(id, particle, settings, ctx.entry_flow, required_margin, .5f);
                particle.life = 0.f;
                particle.opacity = 0.f;
            } else if (was_knocked) {
                if (ctx.has_directional_flow) {
                    place_directional_birth(id, particle, settings, ctx.entry_flow, required_margin, 0.f);
                    particle.respawn_delay = break_up_the_conga_line(id, particle.cycle, settings);
                    particle.opacity = 0.f;
                    particle.energy = 0.f;
                } else {
                    const float seed_n = float(id) + float(particle.cycle) * 197.f;
                    if (wrapped_y && !wrapped_x)
                        particle.position.x = hash(seed_n + 431.f, settings.seed) * canvas_width;
                    if (wrapped_x && !wrapped_y)
                        particle.position.y = hash(seed_n + 863.f, settings.seed) * canvas_height;
                }
            } else if (ctx.has_directional_flow) {
                const float seed_n = float(id) + float(particle.cycle) * 197.f;
                if (wrapped_y && !wrapped_x)
                    particle.position.x = hash(seed_n + 431.f, settings.seed) * canvas_width;
                if (wrapped_x && !wrapped_y)
                    particle.position.y = hash(seed_n + 863.f, settings.seed) * canvas_height;
            }
        } else if (particle.position.x >= 0.f && particle.position.x < canvas_width &&
                   particle.position.y >= 0.f && particle.position.y < canvas_height) {
            particle.margin = required_margin;
        } else {
            particle.margin = active_margin;
        }
    }

    particle.birth_progress = std::min(1.f, particle.birth_progress +
                                       float(elapsed_seconds) / std::max(.05f, particle.birth_duration));
    particle.opacity *= smoothstep(0.f, 1.f, particle.birth_progress);
}

void ParticleMotion::update_particle(unsigned id, ParticleState &particle,
                                     const ParticleSettings &settings, const FrameMotionContext &ctx,
                                     double elapsed_seconds, float motion_speed, bool is_new,
                                     bool defer_relocation,
                                     const SubjectMotionField *subject_motion,
                                     const SubjectContactSpace *subject_contacts) {
    if (wait_your_turn_offscreen(particle, elapsed_seconds, is_new)) return;

    if (particle.bounced) {
        if (!settings.uses_subject_bounce()) {
            reset_particle_contact(particle);
        } else {
            const float step_dt = float(elapsed_seconds);
            particle.bounce_age += step_dt;
            const bool fall_off = settings.bounce_end == int(BounceEnd::FallOffScreen);
            const float max_age = fall_off ? 5.0f : 1.15f;
            const float age = particle.bounce_age;
            if (fall_off) particle.velocity.x *= std::exp(-.65f * step_dt);
            particle.velocity.y += 760.f * step_dt;
            particle.position.x += particle.velocity.x * step_dt;
            particle.position.y += particle.velocity.y * step_dt;
            apply_subject_motion_knock(particle, settings, subject_motion, step_dt);
            particle.bounce_spin_angle += particle.bounce_spin_speed * step_dt;
            const float fade = fall_off ? 1.f : (1.f - smoothstep(1.15f * .65f, 1.15f, age));
            particle.opacity = particle.bounce_base_opacity * fade;
            const vec4 crop = subject_contacts ? subject_contacts->crop
                                               : vec4{0.f, 0.f, canvas_width, canvas_height};
            const bool out_of_bounds = fall_off &&
                (particle.position.x < crop.x - 200.f || particle.position.x > crop.z + 200.f ||
                 particle.position.y > crop.w + 200.f);
            if (age >= max_age || out_of_bounds) {
                if (settings.playback_mode == int(PlaybackMode::OneShotBurst)) {
                    reset_particle_contact(particle);
                    particle.burst_expired = true;
                    particle.opacity = 0.f;
                    particle.energy = 0.f;
                } else if (!defer_relocation) {
                    const bool area_member = particle_uses_area(particle, settings);
                    const float required_margin = safe_margin(settings, particle, motion_speed,
                                                              maximum_pixel_radius_);
                    if (area_member) {
                        respawn_in_area(id, particle, settings, required_margin, false);
                    } else {
                        ++particle.cycle;
                        particle.appearance_age = 0.f;
                        reset_particle_knock(particle);
                        reset_particle_contact(particle);
                        particle.depth_sample = hash(float(id + 203) + float(particle.cycle) * 13.7f,
                                                     settings.seed);
                        particle.plane = base_particle_plane(settings, particle.depth_sample);
                        if (ctx.has_directional_flow) {
                            place_directional_birth(id, particle, settings, ctx.entry_flow,
                                                    required_margin, .5f);
                            particle.respawn_delay = break_up_the_conga_line(id, particle.cycle, settings);
                        } else {
                            particle.position = bias_ambient_spawn(id, particle.cycle, particle.plane,
                                                                     settings, false, false);
                            particle.birth_progress = 0.f;
                            particle.birth_duration = .15f;
                        }
                        particle.life = settings.has_burn_lifetime() ? 0.f : 1.f;
                        particle.opacity = 0.f;
                        float relax_rate = 5.f;
                        compute_target_velocity(settings, particle, ctx, particle.velocity, relax_rate);
                    }
                }
            }
            return;
        }
    }

    const vec2 previous_position = particle.position;
    const uint64_t initial_cycle = particle.cycle;
    particle.plane = std::clamp(particle.plane, ctx.near_plane, ctx.far_plane);
    // Ordinary motion keeps its depth, live depth edits and Move own changes between births.

    const float required_margin = safe_margin(settings, particle, motion_speed, maximum_pixel_radius_);

    vec2 target_xy{};
    float relax_rate = 5.f;
    compute_target_velocity(settings, particle, ctx, target_xy, relax_rate);

    if (is_new) {
        particle.velocity = target_xy;
        reset_particle_knock(particle);
    } else if (elapsed_seconds > 0) {
        const float dt = float(elapsed_seconds);
        const float blend = 1.f - std::exp(-relax_rate * dt);
        particle.velocity.x = lerp(particle.velocity.x, target_xy.x, blend);
        particle.velocity.y = lerp(particle.velocity.y, target_xy.y, blend);

        particle.position.x += particle.velocity.x * dt;
        particle.position.y += particle.velocity.y * dt;
        apply_subject_motion_knock(particle, settings, subject_motion, dt);
    } else if (settings.subject_knock <= 0.f) {
        reset_particle_knock(particle);
    }

    float spin_rate = 0;
    if (uses_heat_updraft_motion(settings)) {
        spin_rate = lerp(.6f, 2.6f, particle.grain) * (.4f + .6f * particle.rise_tumble_progress);
    } else if (uses_custom_motion_style(settings)) {
        spin_rate = settings.custom_motion_style == int(CustomMotionStyle::FallDrift)
            ? (.65f + 1.15f * particle.grain)
            : (.35f + .65f * particle.grain);
    } else if (uses_petal_motion(settings)) {
        spin_rate = (.18f + 1.02f * petal_random(petal_seed(particle) ^ 0x38a6ed71U)) /
                    std::sqrt(ctx.swirl);
    } else if (settings.motion_artwork() == int(ParticleShape::Grain)) {
        spin_rate = settings.turbulence * (.3f + particle.grain * .7f);
    } else if (uses_weather_motion(settings, ParticleShape::Snow)) {
        spin_rate = .7f + particle.grain * 1.8f;
    }
    if (elapsed_seconds > 0 && spin_rate > 0) {
        const double period = uses_petal_motion(settings) ? petal_clock_period : material_spin_period;
        particle.spin_angle = float(std::remainder(
            double(particle.spin_angle) + double(spin_rate) * elapsed_seconds, period));
    }

    const bool area_member = particle_uses_area(particle, settings);
    if (settings.playback_mode == int(PlaybackMode::OneShotBurst)) {
        update_burst_particle(id, particle, settings, ctx, elapsed_seconds, required_margin, is_new, area_member);
    } else {
        update_continuous_particle(id, particle, settings, ctx, elapsed_seconds,
                                   required_margin, is_new, defer_relocation, area_member, initial_cycle);
    }

    const bool want_bounce = settings.uses_subject_bounce();
    const bool want_rain = settings.shape == 4 && settings.rain_splashes > 0.f;
    if (!want_rain) particle.rain_suppressed = 0.f;
    if (!want_bounce && !want_rain) {
        particle.contact_initialized = false;
        particle.contact_suppressed = false;
        return;
    }
    if (is_new || particle.burst_expired || !subject_contacts || !subject_contacts->field ||
        !subject_contacts->field->valid) {
        if (want_rain && particle.rain_suppressed > 0.f)
            particle.opacity *= 1.f - particle.rain_suppressed;
        return;
    }

    const float subject_plane = subject_contacts->field->subject_plane;
    const float strength = want_bounce ? bounce_contact_depth(particle.plane, subject_plane)
                                       : rain_contact_depth(particle.plane, subject_plane);
    if (strength <= 0.f || (want_bounce && strength < .25f)) {
        particle.contact_initialized = false;
        particle.contact_suppressed = false;
        particle.rain_suppressed = 0.f;
        return;
    }
    const float hit_threshold = want_bounce ? .12f : .02f;
    if (!particle.contact_initialized || particle.cycle != initial_cycle) {
        particle.contact_initialized = true;
        const float a0 = sample_subject_alpha(*subject_contacts, particle.position);
        if (want_bounce) particle.contact_suppressed = (a0 > hit_threshold);
        else particle.rain_suppressed = std::clamp(a0 * strength, 0.f, 1.f);
    } else if (!particle.contact_suppressed && particle.rain_suppressed == 0.f &&
               elapsed_seconds > 0.0 && particle.opacity > 0.f) {
        const vec2 travel = {particle.position.x - previous_position.x,
                             particle.position.y - previous_position.y};
        const float distance = std::sqrt(travel.x * travel.x + travel.y * travel.y);
        const int steps = std::clamp(int(std::ceil(distance / 4.f)), 1, 32);
        float low = 0.f;
        for (int s = 1; s <= steps; ++s) {
            float high = float(s) / float(steps);
            const vec2 pt = {lerp(previous_position.x, particle.position.x, high),
                             lerp(previous_position.y, particle.position.y, high)};
            float alpha = sample_subject_alpha(*subject_contacts, pt);
            if (alpha <= hit_threshold) {
                low = high;
                continue;
            }
            for (int refine = 0; refine < 4; ++refine) {
                const float mid = (low + high) * .5f;
                const vec2 mpt = {lerp(previous_position.x, particle.position.x, mid),
                                  lerp(previous_position.y, particle.position.y, mid)};
                if (sample_subject_alpha(*subject_contacts, mpt) > hit_threshold) high = mid;
                else low = mid;
            }
            const vec2 contact = {lerp(previous_position.x, particle.position.x, high),
                                  lerp(previous_position.y, particle.position.y, high)};
            const vec2 dir = distance > .001f ? vec2{travel.x / distance, travel.y / distance}
                                              : vec2{0.f, 1.f};
            alpha = sample_subject_alpha(*subject_contacts, contact);
            const float coverage = std::max(alpha,
                sample_subject_alpha(*subject_contacts, {contact.x + dir.x * 6.f, contact.y + dir.y * 6.f}));
            const vec2 total_vel = {particle.velocity.x + particle.knock_velocity.x,
                                    particle.velocity.y + particle.knock_velocity.y};
            if (want_bounce) {
                if (particle.knock_velocity.x * particle.knock_velocity.x +
                    particle.knock_velocity.y * particle.knock_velocity.y > 140.f * 140.f) break;
                vec2 surf_normal = sample_subject_normal(*subject_contacts, contact);
                const bool side_hit = std::abs(surf_normal.x) >= .65f ||
                                      std::abs(total_vel.x) > std::abs(total_vel.y) * 1.25f;
                if (!side_hit && (total_vel.x * surf_normal.x + total_vel.y * surf_normal.y) > -15.f) {
                    surf_normal.y -= .75f;
                    const float nsq = surf_normal.x * surf_normal.x + surf_normal.y * surf_normal.y;
                    if (nsq > 1e-8f) {
                        const float inv = 1.f / std::sqrt(nsq);
                        surf_normal = {surf_normal.x * inv, surf_normal.y * inv};
                    }
                }
                const float bounce = std::clamp(settings.subject_bounce, 0.f, 1.f);
                const vec2 tangent = {-surf_normal.y, surf_normal.x};
                const float vn = std::min(total_vel.x * surf_normal.x + total_vel.y * surf_normal.y, 0.f);
                const float refl_factor = 1.f + lerp(.45f, .95f, bounce);
                const vec2 reflected = {total_vel.x - refl_factor * vn * surf_normal.x,
                                        total_vel.y - refl_factor * vn * surf_normal.y};
                const float scatter = (hash(float(id) + 2713.f + float(particle.cycle) * 37.3f, settings.seed) - .5f) *
                                      180.f * bounce;
                const float pop_speed = lerp(120.f, 320.f, bounce);
                const float side_up_scale = lerp(1.f, .25f, smoothstep(.50f, .85f, std::abs(surf_normal.x)));
                const float carry = lerp(.35f, .75f, bounce);
                const vec2 bvel = {
                    std::clamp(reflected.x * carry + surf_normal.x * pop_speed + tangent.x * scatter, -340.f, 340.f),
                    std::clamp(reflected.y * carry + surf_normal.y * pop_speed + tangent.y * scatter -
                               lerp(60.f, 140.f, bounce) * side_up_scale, -420.f, 140.f),
                };
                const float spin_sign = bvel.x >= 0.f ? 1.f : -1.f;
                const float spin_speed = spin_sign * lerp(3.5f, 11.5f, bounce) *
                                         (.7f + .6f * hash(float(id) + 2903.f + float(particle.cycle) * 53.1f,
                                                           settings.seed));
                const float b_age = float(elapsed_seconds) * (1.f - high);
                const bool fall_off = settings.bounce_end == int(BounceEnd::FallOffScreen);
                particle.bounced = true;
                particle.contact_suppressed = true;
                particle.bounce_age = b_age;
                particle.bounce_spin_speed = spin_speed;
                particle.bounce_spin_angle = spin_speed * b_age;
                particle.bounce_base_opacity = std::clamp(particle.opacity, 0.f, 1.f);
                particle.plane = std::clamp(subject_plane - .025f, .45f, 1.f);
                reset_particle_knock(particle);
                const float ox = fall_off ? bvel.x * (1.f - std::exp(-.65f * b_age)) / .65f : bvel.x * b_age;
                const float oy = bvel.y * b_age + 380.f * b_age * b_age;
                particle.position = {contact.x + ox, contact.y + oy};
                particle.velocity = {fall_off ? bvel.x * std::exp(-.65f * b_age) : bvel.x, bvel.y + 760.f * b_age};
                const float fade = fall_off ? 1.f : (1.f - smoothstep(1.15f * .65f, 1.15f, b_age));
                particle.opacity = particle.bounce_base_opacity * fade;
            } else {
                vec2 impact_origin = contact;
                const float spread = std::clamp(
                    (hash(float(id) + float(particle.cycle) * 131.f + 1709.f, settings.seed) - .2f) / .8f,
                    0.f, 1.f);
                const float inset_width = settings.impact_width * spread;
                for (int inset = 1; inset <= 16; ++inset) {
                    if (float(inset - 1) * 2.f >= inset_width) break;
                    const float step_dist = std::min(float(inset) * 2.f, inset_width);
                    const vec2 cand = {contact.x + dir.x * step_dist, contact.y + dir.y * step_dist};
                    if (sample_subject_alpha(*subject_contacts, cand) <= .02f) break;
                    impact_origin = cand;
                }
                float hit_strength = std::clamp(strength * coverage * particle.opacity, 0.f, 1.f);
                if (impact_origin.x != contact.x || impact_origin.y != contact.y) hit_strength = -hit_strength;
                RainSplash splash;
                splash.origin = impact_origin;
                splash.normal = sample_subject_normal(*subject_contacts, contact);
                splash.velocity = total_vel;
                splash.age = float(elapsed_seconds) * (1.f - high);
                splash.strength = hit_strength;
                splash.id = float(id);
                splash.grain = particle.grain;
                splash.tint_mix = particle.tint_mix;
                splash.heat = settings.cool_glow || settings.cool_to_ash || settings.fleck
                    ? particle_heat(particle, settings) : 1.f;
                if (splashes_.size() >= max_rain_splashes) splashes_.erase(splashes_.begin());
                splashes_.push_back(splash);
                particle.rain_suppressed = std::clamp(strength * coverage, 0.f, 1.f);
            }
            break;
        }
    }
    if (want_rain && particle.rain_suppressed > 0.f)
        particle.opacity *= 1.f - particle.rain_suppressed;
}

void ParticleMotion::adopt_state(const ParticleMotion &source, const ParticleSettings &target_settings) {
    if (!source.initialized_) return;
    particles_ = source.particles_;
    splashes_ = source.splashes_;
    elapsed_time_ = source.elapsed_time_;
    gust_phase_ = source.gust_phase_;
    flutter_phase_ = source.flutter_phase_;
    last_motion_speed_ = source.last_motion_speed_;
    maximum_pixel_radius_ = std::max(maximum_pixel_radius_, source.maximum_pixel_radius_);
    seed_ = target_settings.seed;
    last_settings_ = target_settings;
    has_settings_ = true;
    initialized_ = true;
    burst_active_ = false;
    burst_idle_ = false;
    ++generation_;
    update(target_settings, 0.0, last_motion_speed_, maximum_pixel_radius_);
}

void ParticleMotion::begin_morph_target(const ParticleMotion &source, const ParticleSettings &settings) {
    // The first target advance translates these clocks just like an ordinary live edit.
    *this = source;
    seed_ = settings.seed;
    burst_active_ = false;
    burst_idle_ = false;
}

void ParticleMotion::update_morph(ParticleMotion &target, const ParticleSettings &from,
                                  const ParticleSettings &to, float progress,
                                  double elapsed_seconds, float motion_speed) {
    const float mix = std::clamp(progress, 0.f, 1.f);
    const double elapsed = std::isfinite(elapsed_seconds) ? std::max(0.0, elapsed_seconds) : 0.0;

    // Both lifecycles advance from shared geometry. Blend their motion, not their particle identities.
    const size_t matched_count = std::min({from.count, to.count, max_particles});
    advance(from, elapsed, motion_speed, maximum_pixel_radius_, matched_count);
    target.advance(to, elapsed, motion_speed, maximum_pixel_radius_, matched_count);
    for (size_t id = 0; id < matched_count; ++id) {
        auto &a = particles_[id];
        auto &b = target.particles_[id];
        a.position = {lerp(a.position.x, b.position.x, mix), lerp(a.position.y, b.position.y, mix)};
        a.velocity = {lerp(a.velocity.x, b.velocity.x, mix), lerp(a.velocity.y, b.velocity.y, mix)};
        a.plane = lerp(a.plane, b.plane, mix);
        a.cycle = std::max(a.cycle, b.cycle);

        const float margin = std::max(safe_margin(from, a, motion_speed, maximum_pixel_radius_),
                                      safe_margin(to, b, motion_speed, maximum_pixel_radius_));
        const float current_margin = std::max({a.margin, b.margin, margin});
        bool wrapped = false;
        const bool area_a = particle_uses_area(a, from);
        const bool area_b = particle_uses_area(b, to);
        const float fade_a = area_a ? 1.f - smoothstep(0.f, area_fade_range(from),
                                                       area_outside_distance(a.position, from)) : 1.f;
        const float fade_b = area_b ? 1.f - smoothstep(0.f, area_fade_range(to),
                                                       area_outside_distance(a.position, to)) : 1.f;
        a.opacity *= fade_a;
        b.opacity *= fade_b;
        if (area_a || area_b) {
            float min_x = 0.f, min_y = 0.f, max_x = canvas_width, max_y = canvas_height;
            if (area_a) include_area_bounds(from.area, min_x, min_y, max_x, max_y);
            if (area_b) include_area_bounds(to.area, min_x, min_y, max_x, max_y);
            min_x -= current_margin;
            min_y -= current_margin;
            max_x += current_margin;
            max_y += current_margin;
            const bool off_canvas = a.position.x < min_x || a.position.x >= max_x ||
                                    a.position.y < min_y || a.position.y >= max_y;
            const bool both_outside = (fade_a == 0 || mix == 1) && (fade_b == 0 || mix == 0);
            if (both_outside || off_canvas) {
                const bool immediate = elapsed <= 0.0 && from.speed <= 0.f && to.speed <= 0.f;
                respawn_in_area(unsigned(id), a, area_b && mix > 0 ? to : from, margin, immediate);
                if (immediate) {
                    b.life = a.life;
                    b.opacity = a.opacity;
                    b.energy = a.energy;
                    b.tint_mix = a.tint_mix;
                    b.rise_tumble_progress = a.rise_tumble_progress;
                    b.relocated = false;
                    a.birth_progress = b.birth_progress = 1.f;
                    b.birth_duration = a.birth_duration;
                } else {
                    b.life = 0;
                    b.opacity = 0;
                    b.relocated = false;
                    b.birth_progress = a.birth_progress;
                    b.birth_duration = a.birth_duration;
                }
                wrapped = true;
            } else {
                a.margin = margin;
            }
        } else {
            a.position.x = wrap_axis(a.position.x, canvas_width, current_margin, margin, wrapped);
            a.position.y = wrap_axis(a.position.y, canvas_height, current_margin, margin, wrapped);
            if (wrapped) {
                ++a.cycle;
                reset_particle_knock(a);
                reset_particle_knock(b);
                reset_particle_contact(a);
                reset_particle_contact(b);
                if (from.has_burn_lifetime()) { a.life = 0; a.opacity = 0; }
                if (to.has_burn_lifetime()) { b.life = 0; b.opacity = 0; }
            }
            a.margin = wrapped ? margin : current_margin;
        }
        if (wrapped) a.appearance_age = b.appearance_age = 0.f;
        // A cooled Ember can be born again while the other appearance keeps following its path.
        // Its opacity is zero here, so renewing heat cannot flash or relocate the visible endpoint.
        if (elapsed > 0) {
            if (from.has_burn_lifetime() && a.life >= 1.f) { a.life = 0; a.opacity = 0; a.appearance_age = 0.f; }
            if (to.has_burn_lifetime() && b.life >= 1.f) { b.life = 0; b.opacity = 0; b.appearance_age = 0.f; }
        }
        a.opacity *= smoothstep(0.f, 1.f, a.birth_progress);
        b.opacity *= smoothstep(0.f, 1.f, b.birth_progress);
        b.position = a.position;
        b.velocity = a.velocity;
        b.plane = a.plane;
        b.depth_sample = a.depth_sample;
        b.area_sample = a.area_sample;
        b.margin = a.margin;
        b.birth_duration = a.birth_duration;
        b.cycle = a.cycle;
        b.bounced = a.bounced;
        b.bounce_spin_angle = a.bounce_spin_angle;
    }
}

} // namespace glowbox
