#include "effects/atmosphere_internal.hpp"
#include "effects/particle_setup.hpp"
#include <atomic>

namespace glowbox {
using namespace atmosphere_detail;

void notify_source_properties_on_ui(void *param) {
    auto *weak = static_cast<obs_weak_source_t *>(param);
    if (auto *live = obs_weak_source_get_source(weak)) {
        obs_source_update_properties(live);
        obs_source_release(live);
    }
    obs_weak_source_release(weak);
}

namespace {
std::atomic<unsigned> source_count{0};

void trigger_source_burst(ParticleSource *source) {
    if (!source) return;
    std::lock_guard<std::mutex> lock(source->mutex);
    source->each_emitter([](ParticleEmitter &emitter) { emitter.trigger(); });
}

void sync_custom_image_warning(ParticleSource *particles, bool custom_image) {
    if (!particles)
        return;
    const std::string err = custom_image ? particles->images.error() : std::string();
    const auto atlas = custom_image ? particles->images.snapshot() : nullptr;
    const unsigned skipped = custom_image && atlas ? atlas->skipped_count : 0;
    const std::string skipped_path = custom_image && atlas ? atlas->first_skipped_path : std::string();
    const auto &s = particles->authored;
    const std::string &selected_path = s.custom_image_source == 1 ? s.custom_image_folder : s.custom_image_path;
    std::string signature;
    if (!err.empty())
        signature = err + "|" + selected_path;
    else if (skipped > 0)
        signature = "skipped:" + std::to_string(skipped) + "|" + skipped_path;
    if (signature == particles->image_warning_signature)
        return;
    particles->image_warning_signature = signature;
    if (signature.empty())
        return;
    const char *src_name = particles->source ? obs_source_get_name(particles->source) : nullptr;
    if (!err.empty()) {
        blog(LOG_WARNING, "[Glowbox] Atmosphere '%s' custom artwork failed ('%s'): %s",
             src_name && *src_name ? src_name : "unknown",
             selected_path.empty() ? "none" : selected_path.c_str(), err.c_str());
    } else if (skipped > 0) {
        blog(LOG_WARNING, "[Glowbox] Atmosphere '%s' skipped %u unreadable custom image(s) (first: '%s')",
             src_name && *src_name ? src_name : "unknown", skipped,
             skipped_path.empty() ? "unknown" : skipped_path.c_str());
    }
}

void update_particles(void *data, obs_data_t *settings) {
    auto *source = static_cast<ParticleSource *>(data);
    std::lock_guard<std::mutex> lock(source->mutex);
    sync_particle_mode_bank(settings);
    const auto authored = read_particle_settings(settings);
    source->authored = authored;
    source->each_emitter([&](ParticleEmitter &emitter) { emitter.set_settings(authored, source->showing); });
    const bool custom_image = uses_custom_artwork(authored);
    source->images.select(custom_image, authored.custom_image_source,
                          authored.custom_image_path, authored.custom_image_folder,
                          authored.symbol_style && is_symbol_shape(authored.shape));
    sync_custom_image_warning(source, custom_image);
}

void tick_particles(void *data, float seconds) {
    auto *particles = static_cast<ParticleSource *>(data);
    const float raw_seconds = std::isfinite(seconds) && seconds > 0.f ? seconds : 0.f;
    const float sim_seconds = std::min(raw_seconds, 0.1f);
    bool poll_due = false;
    {
        std::lock_guard<std::mutex> lock(particles->mutex);
        const auto &s = particles->primary->settings;
        const bool custom_image = uses_custom_artwork(s);
        sync_custom_image_warning(particles, custom_image);
        if (custom_image) {
            particles->custom_atlas_poll_timer += raw_seconds;
            if (particles->custom_atlas_poll_timer >= 1.5) {
                particles->custom_atlas_poll_timer = 0;
                poll_due = true;
            }
        } else {
            particles->custom_atlas_poll_timer = 0;
        }
        const auto atlas = custom_image && particles->primary->one_shot() ? particles->images.snapshot() : nullptr;
        const bool waiting_for_art = custom_image && (!atlas || !atlas->valid());
        particles->each_emitter([&](ParticleEmitter &emitter) { emitter.tick(sim_seconds, waiting_for_art); });
    }
    if (poll_due) particles->images.poll();
}

void load_particles(void *data, obs_data_t *settings) {
    obs_data_erase(settings, "show_depth_guide");
    update_particles(data, settings);
}

void burst_hotkey_callback(void *data, obs_hotkey_id, obs_hotkey_t *, bool pressed) {
    if (pressed) trigger_source_burst(static_cast<ParticleSource *>(data));
}

void *create_particles(obs_data_t *settings, obs_source_t *source) {
    auto *particles = new ParticleSource(source);
    if (settings) obs_data_erase(settings, "show_depth_guide");
    update_particles(particles, settings);
    particles->burst_hotkey = obs_hotkey_register_source(
        source, "glowbox_trigger_burst", "Trigger Glowbox Atmosphere Burst",
        burst_hotkey_callback, particles);
    source_count.fetch_add(1, std::memory_order_relaxed);
    return particles;
}

void destroy_particles(void *data) {
    source_count.fetch_sub(1, std::memory_order_relaxed);
    auto *particles = static_cast<ParticleSource *>(data);
    if (particles->burst_hotkey != OBS_INVALID_HOTKEY_ID)
        obs_hotkey_unregister(particles->burst_hotkey);
    delete particles;
}

struct AtmosphereSearch {
    AtmosphereFeatures found;
    bool lit;
    SourcePolicy parent_policy = {};
};

bool find_atmosphere(obs_scene_t *, obs_sceneitem_t *item, void *data) {
    if (!item_is_visible_or_hiding(item)) return true;
    auto &search = *static_cast<AtmosphereSearch *>(data);
    auto *source = obs_sceneitem_get_source(item);
    if (is_atmosphere(source)) {
        auto *particles = static_cast<ParticleSource *>(obs_obj_get_data(source));
        if (particles) {
            std::lock_guard<std::mutex> lock(particles->mutex);
            const auto policy = particle_source_policy(source, search.parent_policy);
            const auto &settings = particles->primary->settings;
            bool burst_ok = !particles->primary->one_shot();
            if (!burst_ok) particles->each_emitter([&](ParticleEmitter &e) { burst_ok |= !e.motion.is_burst_idle(); });
            const auto atlas = particles->images.snapshot();
            const bool custom_image_ok = settings.fleck ||
                                         !uses_custom_artwork(settings) ||
                                         (atlas && atlas->valid());
            const bool active = burst_ok && custom_image_ok &&
                settings.count > 0 && settings.opacity > 0 &&
                particles_visible(settings, policy, search.lit);
            search.found.active |= active;
            search.found.matching |= active && policy.match_override > 0;
            search.found.reactive |= active && policy.reactive_override > 0;
        }
    } else if (obs_sceneitem_is_group(item)) {
        AtmosphereSearch nested{search.found, search.lit, particle_source_policy(source, search.parent_policy)};
        obs_scene_enum_items(obs_sceneitem_group_get_scene(item), find_atmosphere, &nested);
        search.found = nested.found;
    }
    return true;
}

struct AtmosphereCandidate {
    obs_source_t *source; // borrowed during scene enumeration
    int morph_mode;
    std::string link_name;
    obs_sceneitem_t *item;
    int64_t item_id;
    std::vector<int64_t> group_path;
    ParticleAreaRegion area;
    bool continuous;
};

void gather_atmosphere_candidates(obs_scene_t *scene, std::vector<AtmosphereCandidate> &out,
                                  uint32_t scene_width, uint32_t scene_height,
                                  const matrix4 *parent_transform = nullptr,
                                  int64_t root_id = 0, const std::vector<int64_t> &path = {}) {
    if (!scene) return;
    matrix4 parent;
    if (parent_transform) parent = *parent_transform;
    else matrix4_identity(&parent);
    struct Context {
        std::vector<AtmosphereCandidate> &candidates;
        uint32_t scene_width, scene_height;
        const matrix4 &parent;
        int64_t root_id;
        const std::vector<int64_t> &path;
    } context{out, scene_width, scene_height, parent, root_id, path};
    obs_scene_enum_items(scene, [](obs_scene_t *, obs_sceneitem_t *item, void *data) {
        if (!item_is_visible_or_hiding(item)) return true;
        auto &context = *static_cast<Context *>(data);
        auto path = context.path;
        if (context.root_id) path.push_back(obs_sceneitem_get_id(item));
        const int64_t item_id = context.root_id ? context.root_id : obs_sceneitem_get_id(item);
        obs_sceneitem_crop crop{};
        const matrix4 placed = compose_item_transform(item, context.parent, crop);
        auto *source = obs_sceneitem_get_source(item);
        if (is_atmosphere(source)) {
            if (obs_obj_get_data(source)) {
                auto *raw = obs_source_get_settings(source);
                const int morph_mode = raw
                    ? int(std::clamp(obs_data_get_int(raw, "move_morph_mode"), 0LL, 2LL)) : 0;
                std::string link_name = raw ? obs_data_get_string(raw, "move_link_name") : "";
                bool continuous = true;
                if (raw) {
                    sync_particle_mode_bank(raw);
                    continuous = read_particle_settings(raw).playback_mode == int(PlaybackMode::Continuous);
                }
                obs_data_release(raw);
                const ParticleAreaRegion area = compute_particle_area_region(
                    placed, crop, context.scene_width, context.scene_height);
                context.candidates.push_back(
                    {source, morph_mode, std::move(link_name), item, item_id, path, area, continuous});
            }
        } else if (obs_sceneitem_is_group(item)) {
            gather_atmosphere_candidates(obs_sceneitem_group_get_scene(item), context.candidates,
                                         context.scene_width, context.scene_height, &placed, item_id, path);
        }
        return true;
    }, &context);
}

void resolve_scene_extent(obs_scene_t *sa, obs_scene_t *sz, uint32_t &width, uint32_t &height) {
    width = 0;
    height = 0;
    auto check_scene = [&](obs_scene_t *s) {
        auto *src = s ? obs_scene_get_source(s) : nullptr;
        if (!src) return;
        if (!width) width = obs_source_get_width(src);
        if (!height) height = obs_source_get_height(src);
    };
    check_scene(sa);
    check_scene(sz);
    if (!width || !height) {
        obs_video_info ovi{};
        if (obs_get_video_info(&ovi)) {
            if (!width) width = ovi.base_width;
            if (!height) height = ovi.base_height;
        }
    }
    if (!width) width = 1920;
    if (!height) height = 1080;
}

std::shared_ptr<ParticleEmitter> emitter_for_move(ParticleSource &particles, obs_source_t *source,
                                                  const Compositor *owner) {
    if (owner && owner->atmosphere && source) {
        const char *uuid = obs_source_get_uuid(source);
        if (uuid && *uuid) {
            for (const auto &binding : owner->atmosphere->emitters) {
                if (binding.emitter && binding.source_uuid == uuid)
                    return binding.emitter;
            }
        }
    }
    return particles.motion_for_move();
}

template <typename Read>
bool read_atmosphere_source(obs_source_t *source, float subject_plane, const Compositor *owner, Read read) {
    if (!is_atmosphere(source)) return false;
    auto *particles = static_cast<ParticleSource *>(obs_obj_get_data(source));
    if (!particles) return false;
    auto *raw = obs_source_get_settings(source);
    std::lock_guard<std::mutex> lock(particles->mutex);
    auto emitter = emitter_for_move(*particles, source, owner);
    if (!emitter) {
        obs_data_release(raw);
        return false;
    }
    if (raw) {
        // OBS can defer its update callback until the next video tick.
        sync_particle_mode_bank(raw);
        const auto authored = read_particle_settings(raw);
        if (!equal_particle_settings(authored, particles->authored))
            particles->each_emitter([&](ParticleEmitter &e) { e.set_settings(authored, particles->showing); });
        particles->authored = authored;
        obs_data_release(raw);
    }
    if (subject_plane > 0.f) emitter->set_subject_plane(subject_plane);
    read(*emitter);
    return true;
}
} // namespace

void register_atmosphere_source() {
    set_atmosphere_ui_hooks(
        [](obs_source_t *source) {
            if (is_atmosphere(source))
                trigger_source_burst(static_cast<ParticleSource *>(obs_obj_get_data(source)));
        },
        [](obs_source_t *source) -> std::string {
            if (!is_atmosphere(source)) return {};
            auto *particles = static_cast<ParticleSource *>(obs_obj_get_data(source));
            if (!particles) return {};
            return particles->images.error();
        });
    obs_source_info info = {};
    info.id = atmosphere_source_id;
    info.type = OBS_SOURCE_TYPE_INPUT;
    info.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_CUSTOM_DRAW;
    info.get_name = [](void *) { return "Glowbox Atmosphere"; };
    info.create = create_particles;
    info.destroy = destroy_particles;
    info.load = load_particles;
    info.update = update_particles;
    info.show = [](void *data) {
        auto *particles = static_cast<ParticleSource *>(data);
        if (!particles) return;
        std::lock_guard<std::mutex> lock(particles->mutex);
        particles->showing = true;
        particles->each_emitter([](ParticleEmitter &emitter) { emitter.trigger(); });
    };
    info.hide = [](void *data) {
        auto *particles = static_cast<ParticleSource *>(data);
        if (!particles) return;
        std::lock_guard<std::mutex> lock(particles->mutex);
        particles->showing = false;
        particles->each_emitter([](ParticleEmitter &emitter) {
            if (emitter.one_shot()) {
                emitter.motion.set_burst_idle();
                ++emitter.revision;
            }
        });
    };
    info.get_defaults = particle_defaults;
    info.get_properties = [](void *data) {
        auto *source = data ? static_cast<ParticleSource *>(data)->source : nullptr;
        auto *properties = particle_properties(source);
        add_particle_scene_setup(properties, source);
        return properties;
    };
    info.get_width = [](void *) { return 1920u; };
    info.get_height = [](void *) { return 1080u; };
    info.video_tick = tick_particles;
    // Placement is collected during scene capture, lit particles are drawn after surface lighting.
    info.video_render = [](void *, gs_effect_t *) {};
    obs_register_source(&info);
}

AtmosphereFeatures atmosphere_features(obs_scene_t *scene, const LightingValues &light) {
    if (!scene || !source_count.load(std::memory_order_relaxed)) return {};
    AtmosphereSearch search{{}, atmosphere_light_active(light)};
    obs_scene_enum_items(scene, find_atmosphere, &search);
    return search.found;
}

AtmosphereMatch find_matched_atmosphere_pair(obs_scene_t *sa, obs_scene_t *sz) {
    if (!sa || !sz || !source_count.load(std::memory_order_relaxed)) return {};
    uint32_t sw = 0, sh = 0;
    resolve_scene_extent(sa, sz, sw, sh);
    std::vector<AtmosphereCandidate> a_list, b_list;
    gather_atmosphere_candidates(sa, a_list, sw, sh);
    gather_atmosphere_candidates(sz, b_list, sw, sh);
    if (a_list.empty() || b_list.empty()) return {};

    // Overrides are keyed by source. Another placement of either source would inherit the same motion.
    const auto pair = [&](const AtmosphereCandidate &a, const AtmosphereCandidate &b) -> AtmosphereMatch {
        const auto participates = [&](const AtmosphereCandidate &item) {
            return item.source == a.source || item.source == b.source;
        };
        if (std::count_if(a_list.begin(), a_list.end(), participates) != 1 ||
            std::count_if(b_list.begin(), b_list.end(), participates) != 1) return {};
        return {obs_source_get_ref(a.source), obs_source_get_ref(b.source), a.area, b.area};
    };

    // First look top-down for any explicit Custom Link Name pair.
    for (auto it_a = a_list.rbegin(); it_a != a_list.rend(); ++it_a) {
        if (it_a->morph_mode != int(MoveMorphMode::CustomLinkName) || it_a->link_name.empty())
            continue;
        const auto matches_link = [&](const AtmosphereCandidate &cand) {
            return cand.morph_mode == int(MoveMorphMode::CustomLinkName) && cand.link_name == it_a->link_name;
        };
        const auto count_a = std::count_if(a_list.begin(), a_list.end(), matches_link);
        const auto count_b = std::count_if(b_list.begin(), b_list.end(), matches_link);
        if (count_a != 1 || count_b != 1)
            continue;
        const auto it_b = std::find_if(b_list.begin(), b_list.end(), matches_link);
        if (it_b != b_list.end()) {
            if (auto matched = pair(*it_a, *it_b); matched.a && matched.b)
                return matched;
        }
    }

    // Otherwise auto-pair the topmost Continuous Atmosphere in each scene unless opted out.
    const auto find_top_continuous_auto = [](const std::vector<AtmosphereCandidate> &list) -> const AtmosphereCandidate * {
        for (auto it = list.rbegin(); it != list.rend(); ++it) {
            if (it->morph_mode == int(MoveMorphMode::AutoMorph) && it->continuous)
                return &*it;
        }
        return nullptr;
    };
    if (const auto *top_a = find_top_continuous_auto(a_list)) {
        if (const auto *top_b = find_top_continuous_auto(b_list))
            return pair(*top_a, *top_b);
    }
    return {};
}

bool snapshot_atmosphere_source(obs_source_t *source, ParticleSettings &settings, ParticleMotion &motion,
                                double &time, float &motion_speed, float subject_plane,
                                const Compositor *owner) {
    return read_atmosphere_source(source, subject_plane, owner, [&](const ParticleEmitter &particles) {
        settings = particles.settings;
        motion = particles.motion;
        time = particles.time;
        motion_speed = particles.motion_speed;
    });
}

bool snapshot_atmosphere_settings(obs_source_t *source, ParticleSettings &settings, float subject_plane) {
    if (!is_atmosphere(source)) return false;
    auto *particles = static_cast<ParticleSource *>(obs_obj_get_data(source));
    if (!particles) return false;
    auto *raw = obs_source_get_settings(source);
    std::lock_guard<std::mutex> lock(particles->mutex);
    if (raw) {
        sync_particle_mode_bank(raw);
        const auto authored = read_particle_settings(raw);
        if (!equal_particle_settings(authored, particles->authored))
            particles->each_emitter([&](ParticleEmitter &e) { e.set_settings(authored, particles->showing); });
        particles->authored = authored;
        obs_data_release(raw);
    }
    settings = particles->authored;
    if (subject_plane > 0.f && follows_subject(settings.depth_placement))
        place_particle_depth(settings, subject_plane);
    return true;
}

uint64_t handoff_atmosphere_motion(obs_source_t *target, const ParticleMotion &morphed, double time,
                                   float motion_speed, const ParticleAreaRegion *target_area,
                                   const Compositor *owner) {
    if (!is_atmosphere(target)) return 0;
    auto *particles = static_cast<ParticleSource *>(obs_obj_get_data(target));
    if (!particles) return 0;
    std::lock_guard<std::mutex> lock(particles->mutex);
    auto selected = emitter_for_move(*particles, target, owner);
    if (!selected) return 0;
    auto &emitter = *selected;
    emitter.time = time;
    if (motion_speed > 0) emitter.motion_speed = motion_speed;
    if (target_area) {
        emitter.settings.area = *target_area;
        emitter.placed = true;
    }
    emitter.motion.adopt_state(morphed, emitter.settings);
    ++emitter.revision;
    return emitter.motion.generation();
}

static void gather_scene_atmosphere_unique(obs_scene_t *scene, std::vector<obs_source_t *> &out) {
    if (!scene) return;
    obs_scene_enum_items(scene, [](obs_scene_t *, obs_sceneitem_t *item, void *data) {
        if (!item_is_visible_or_hiding(item)) return true;
        auto *list = static_cast<std::vector<obs_source_t *> *>(data);
        auto *source = obs_sceneitem_get_source(item);
        if (is_atmosphere(source)) {
            if (std::find(list->begin(), list->end(), source) == list->end()) {
                if (auto *ref = obs_source_get_ref(source))
                    list->push_back(ref);
            }
        } else if (obs_sceneitem_is_group(item)) {
            gather_scene_atmosphere_unique(obs_sceneitem_group_get_scene(item), *list);
        }
        return true;
    }, &out);
}

std::vector<obs_source_t *> collect_scene_atmosphere_sources(obs_scene_t *scene) {
    std::vector<obs_source_t *> out;
    if (!scene || !source_count.load(std::memory_order_relaxed))
        return out;
    gather_scene_atmosphere_unique(scene, out);
    return out;
}

std::shared_ptr<ParticleEmitter> clone_live_atmosphere_emitter(obs_source_t *source, float subject_plane,
                                                               const Compositor *owner) {
    if (!is_atmosphere(source)) return nullptr;
    auto *particles = static_cast<ParticleSource *>(obs_obj_get_data(source));
    if (!particles) return nullptr;
    auto *raw = obs_source_get_settings(source);
    std::lock_guard<std::mutex> lock(particles->mutex);
    auto live = emitter_for_move(*particles, source, owner);
    if (!live) live = particles->primary;
    if (!live) {
        obs_data_release(raw);
        return nullptr;
    }
    if (raw) {
        sync_particle_mode_bank(raw);
        const auto authored = read_particle_settings(raw);
        if (!equal_particle_settings(authored, particles->authored))
            particles->each_emitter([&](ParticleEmitter &e) { e.set_settings(authored, particles->showing); });
        particles->authored = authored;
        obs_data_release(raw);
    }
    auto cloned = std::make_shared<ParticleEmitter>();
    cloned->adopt_emitter_state(*live);
    if (subject_plane > 0.f)
        cloned->set_subject_plane(subject_plane);
    return cloned;
}

void tick_detached_atmosphere_emitter(obs_source_t *source, ParticleEmitter &emitter, double wall_dt) {
    if (!is_atmosphere(source)) return;
    auto *particles = static_cast<ParticleSource *>(obs_obj_get_data(source));
    if (!particles) return;
    const double sim_dt = std::clamp(wall_dt, 0.0, 0.1);
    std::lock_guard<std::mutex> lock(particles->mutex);
    if (!equal_particle_settings(particles->authored, emitter.settings))
        emitter.set_settings(particles->authored, particles->showing);
    const auto &s = emitter.settings;
    const bool custom_image = uses_custom_artwork(s);
    const auto atlas = custom_image && emitter.one_shot() ? particles->images.snapshot() : nullptr;
    const bool waiting_for_art = custom_image && (!atlas || !atlas->valid());
    emitter.tick(sim_dt, waiting_for_art);
}

void apply_detached_atmosphere_handoff(obs_source_t *source, const ParticleEmitter &detached,
                                       const Compositor *owner) {
    if (!is_atmosphere(source)) return;
    auto *particles = static_cast<ParticleSource *>(obs_obj_get_data(source));
    if (!particles) return;
    std::lock_guard<std::mutex> lock(particles->mutex);
    auto target = emitter_for_move(*particles, source, owner);
    if (!target) target = particles->primary;
    if (!target) return;
    target->adopt_emitter_state(detached);
}
} // namespace glowbox
