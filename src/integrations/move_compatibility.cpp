#include "compositor/compositor_lifecycle.hpp"
#include "compositor/compositor_graphics.hpp"
#include "plugin_registration.hpp"
#include "move_bridge.hpp"
#include "move_layout.hpp"
#include "move_capture.hpp"
#include "effects/leaf_canopy.hpp"
#include "compositor/compositor.hpp"
#include "compositor/shader_preparation.hpp"
#include <unordered_set>
#include <util/platform.h>

namespace glowbox {
namespace {
using namespace move;
constexpr const char *bridge_id = "glowbox_move_bridge";
thread_local bool replaying = false;
void handoff_history(Bridge *b, obs_source_t *transition) {
    if (!b->ready || b->completed == b->pair_start)
        return;
    auto *outgoing = obs_transition_get_source(transition, OBS_TRANSITION_SOURCE_A);
    auto *incoming = obs_transition_get_source(transition, OBS_TRANSITION_SOURCE_B);
    // An interruption commits the old destination as the next Move's outgoing scene.
    // Its new destination must not receive the old pair's particle or contact history.
    const bool replaced = b->from != outgoing || b->to != incoming;
    auto *active = outgoing && (replaced || obs_transition_get_time(transition) <= 0)
        ? obs_source_get_ref(outgoing) : obs_transition_get_active_source(transition);
    obs_source_release(outgoing);
    obs_source_release(incoming);
    const int endpoint = active == b->to ? 1 : active == b->from ? 0 : -1;
    obs_source_release(active);
    if (endpoint < 0)
        return;
    const bool single = b->identical || (b->animated && b->one_mode);
    auto *rendered = b->endpoints[single ? 0 : endpoint].treatment_filter;
    auto *owner = b->endpoints[endpoint].endpoint_compositor_ref;
    if (rendered && owner) {
        auto *from = static_cast<Compositor *>(obs_obj_get_data(rendered));
        auto *to = static_cast<Compositor *>(obs_obj_get_data(owner));
        if (copy_color_match_history(from, to) && copy_source_color(from, to))
            to->processed = false;
    }
    if (b->atmosphere_morph.active) {
        auto *target = endpoint == 1 ? b->atmosphere_morph.source_b : b->atmosphere_morph.source_a;
        const auto &motion = endpoint == 1
            ? b->atmosphere_morph.target_motion : b->atmosphere_morph.motion;
        const auto &target_area = endpoint == 1
            ? b->atmosphere_morph.end_settings.area : b->atmosphere_morph.start_settings.area;
        handoff_atmosphere_motion(target, motion, b->atmosphere_morph.time,
                                  b->atmosphere_morph.motion_speed, &target_area);
    }
}
void clear(Bridge *b) {
    if (b->attempted && b->from && b->to)
        blog(LOG_DEBUG, "[Glowbox] Move pair %s -> %s: %llu composited frames", obs_source_get_name(b->from),
             obs_source_get_name(b->to), (unsigned long long)(b->completed - b->pair_start));
    b->warned = false;
    b->animated = false;
    b->interpolate = false;
    b->animation = {};
    release_captures(b);
    b->primed = false;
    for (auto &endpoint : b->endpoints) {
        if (endpoint.treatment_filter) {
            if (auto *f = static_cast<Compositor *>(obs_obj_get_data(endpoint.treatment_filter)))
                f->atmosphere_morph = nullptr;
        }
        obs_source_release(endpoint.treatment_filter);
        if (endpoint.treatment_scene)
            obs_scene_release(endpoint.treatment_scene);
        obs_source_release(endpoint.endpoint_compositor_ref);
        gs_texrender_destroy(endpoint.output_target);
        endpoint = {};
    }
    obs_source_release(b->atmosphere_morph.source_a);
    obs_source_release(b->atmosphere_morph.source_b);
    b->atmosphere_morph = {};
    obs_source_release(b->from);
    obs_source_release(b->to);
    b->from = b->to = nullptr;
    b->ready = b->attempted = false;
}
struct Filters {
    obs_source_t *glow = nullptr;
    bool other = false;
};
void find_filter(obs_source_t *, obs_source_t *filter, void *data) {
    if (!obs_source_enabled(filter))
        return;
    if ((obs_source_get_output_flags(filter) & OBS_SOURCE_VIDEO) == 0)
        return;
    auto *f = static_cast<Filters *>(data);
    const char *id = obs_source_get_unversioned_id(filter);
    if (!strcmp(id, tag_id))
        return;
    if (!strcmp(id, "glowbox_compositor_filter") && !f->glow)
        f->glow = obs_source_get_ref(filter);
    else
        f->other = true;
}
struct EndpointRoles {
    const std::vector<Item> *items;
    obs_data_t *roles;
    int side;
};
bool copy_endpoint_role(obs_scene_t *, obs_sceneitem_t *item, void *data) {
    const auto &context = *static_cast<EndpointRoles *>(data);
    for (const auto &entry : *context.items)
        if (entry.source == obs_sceneitem_get_source(item)) {
            const int policy = entry.item[context.side] ? context.side : 1 - context.side;
            const bool subject = entry.subject[policy];
            obs_data_set_bool(context.roles, subject_setting_key(item).c_str(), subject);
            break;
        }
    return true;
}
void follow_move_light(TransitionEndpoint &endpoint, float progress, uint32_t canvas_w, uint32_t canvas_h) {
    auto *f = endpoint.treatment_filter
                  ? static_cast<Compositor *>(obs_obj_get_data(endpoint.treatment_filter))
                  : nullptr;
    if (!f)
        return;
    f->shadow_pivot = {
        endpoint.shadow_pivot[0].x + (endpoint.shadow_pivot[1].x - endpoint.shadow_pivot[0].x) * progress,
        endpoint.shadow_pivot[0].y + (endpoint.shadow_pivot[1].y - endpoint.shadow_pivot[0].y) * progress};
    f->rim_follow_ready = false;
    if (!f->rim_follow_source || (f->rim_type != 0 && f->rim_type != 2))
        return;
    const auto &a = endpoint.rim_geometry[0], &b = endpoint.rim_geometry[1];
    if (a.valid && b.valid) {
        vec2 light{a.light.x + (b.light.x - a.light.x) * progress,
                   a.light.y + (b.light.y - a.light.y) * progress};
        vec2 subject{a.subject.x + (b.subject.x - a.subject.x) * progress,
                     a.subject.y + (b.subject.y - a.subject.y) * progress};
        const float width = f->width ? float(f->width) : float(canvas_w);
        const float height = f->height ? float(f->height) : float(canvas_h);
        if (f->rim_follow_light == 2) {
            const auto emitter = spotlight_emitter_position(f, width / std::max(height, 1.f));
            light = {emitter.x * width, emitter.y * height};
        }
        if (scene_view_active(f->view)) {
            const float subject_distance = subject_plane_distance(f->subject_depth);
            const float light_weight =
                a.light_subject_weight +
                (b.light_subject_weight - a.light_subject_weight) * std::clamp(progress, 0.f, 1.f);
            light = scene_project_point(f->view, 1.f + (subject_distance - 1.f) * light_weight, height,
                                        light);
            subject = scene_project_point(f->view, subject_distance, height, subject);
        }
        f->rim_follow_ready = rim_angle_between(light, subject, f->rim_follow_angle);
    } else {
        float from = f->rim_angle, to = f->rim_angle;
        if (a.valid)
            rim_angle_between(a.light, a.subject, from);
        if (b.valid)
            rim_angle_between(b.light, b.subject, to);
        f->rim_follow_angle =
            std::remainder(from + std::remainder(to - from, 360.f) * std::clamp(progress, 0.f, 1.f), 360.f);
        f->rim_follow_ready = true;
    }
}
void move_spatial_light(TransitionEndpoint &endpoint, float progress) {
    auto *f = endpoint.treatment_filter
                  ? static_cast<Compositor *>(obs_obj_get_data(endpoint.treatment_filter))
                  : nullptr;
    if (!f)
        return;
    f->reactive_geometry_override = true;
    const auto &a = endpoint.spatial_geometry[0], &b = endpoint.spatial_geometry[1];
    auto g = a.valid ? a : b;
    if (a.valid && b.valid) {
        for (int i = 0; i < 2; ++i) {
            g.origin.ptr[i] = a.origin.ptr[i] + (b.origin.ptr[i] - a.origin.ptr[i]) * progress;
            g.axis_x.ptr[i] = a.axis_x.ptr[i] + (b.axis_x.ptr[i] - a.axis_x.ptr[i]) * progress;
            g.axis_y.ptr[i] = a.axis_y.ptr[i] + (b.axis_y.ptr[i] - a.axis_y.ptr[i]) * progress;
        }
        for (int i = 0; i < 4; ++i)
            g.crop.ptr[i] = a.crop.ptr[i] + (b.crop.ptr[i] - a.crop.ptr[i]) * progress;
        g.receiver_extent =
            a.receiver_extent + (b.receiver_extent - a.receiver_extent) * std::clamp(progress, 0.f, 1.f);
        g.depth = std::max(
            {.06f, .12f * std::max(std::hypot(g.axis_x.x, g.axis_x.y), std::hypot(g.axis_y.x, g.axis_y.y)),
             .25f * g.receiver_extent});
    } else
        g.amount = a.valid ? 1 - std::clamp(progress, 0.f, 1.f) : std::clamp(progress, 0.f, 1.f);
    g.subject_plane_weight = a.subject_plane_weight + (b.subject_plane_weight - a.subject_plane_weight) *
                                                          std::clamp(progress, 0.f, 1.f);
    project_reactive_geometry(f, g);
    f->reactive_geometry = g;
}
bool prepare(Bridge *b, obs_source_t *a, obs_source_t *z) {
    b->attempted = true;
    b->pair_start = b->completed;
    auto *move_settings = obs_source_get_settings(obs_filter_get_parent(b->source));
    b->easing = (int)obs_data_get_int(move_settings, "easing_match");
    b->easing_curve = (int)obs_data_get_int(move_settings, "easing_function_match");
    bool direct_children = true;
    for (const char *key : {"transition_match", "transition_in", "transition_out"}) {
        const char *name = obs_data_get_string(move_settings, key);
        direct_children = direct_children && (!*name || !strcmp(name, "None"));
    }
    obs_data_release(move_settings);
    b->from = obs_source_get_ref(a);
    b->to = obs_source_get_ref(z);
    auto *sa = obs_scene_from_source(a), *sz = obs_scene_from_source(z);
    if (!sa || !sz)
        return false;
    Filters filters[2];
    obs_source_enum_filters(a, find_filter, &filters[0]);
    obs_source_enum_filters(z, find_filter, &filters[1]);
    auto release_filters = [&]() {
        for (auto &f : filters)
            obs_source_release(f.glow);
    };
    if ((!filters[0].glow && !filters[1].glow) || filters[0].other || filters[1].other) {
        release_filters();
        return false;
    }
    obs_data_t *configs[2] = {filters[0].glow ? obs_source_get_settings(filters[0].glow) : nullptr,
                              filters[1].glow ? obs_source_get_settings(filters[1].glow) : nullptr};
    const auto camera_requested = [](obs_data_t *config) {
        return config && (scene_view_coordinate(obs_data_get_double(config, "camera_x")) != 0 ||
                          scene_view_coordinate(obs_data_get_double(config, "camera_y")) != 0);
    };
    const bool camera_active = camera_requested(configs[0]) || camera_requested(configs[1]);
    Layout layout;
    const bool valid_layout = collect_layout(layout, sa, sz, configs, camera_active);
    const auto &items = layout.items;
    b->replay_placements = camera_active && layout.camera_intermediate;
    b->has_group_inputs = layout.has_groups;
    if ((camera_active && !direct_children) || !valid_layout) {
        if (camera_active) {
            if (layout.override_child_transition)
                blog(LOG_INFO, "[Glowbox] Camera parallax is unavailable for Move source override child "
                               "transitions; using ordinary Move rendering");
            else
                blog(LOG_INFO, "[Glowbox] Camera parallax is unavailable for this Move pair: unsupported "
                               "filtering, nested scene, child transition, blending or conflicting source "
                               "roles; using ordinary Move rendering");
            b->warned = true;
        } else
            blog(LOG_WARNING, "[Glowbox] Move: unsupported blending or conflicting subject "
                              "roles for repeated source");
        for (auto *config : configs)
            obs_data_release(config);
        release_filters();
        return false;
    }
    b->identical = equal_settings(configs[0], configs[1]);
    b->animated = equal_settings(configs[0], configs[1], true);
    // Old diffusion/glow settings have no single screen mode to interpolate.
    for (auto *config : configs)
        if (config && !obs_data_has_user_value(config, "screen_mode") &&
            (obs_data_has_user_value(config, "diffusion") || obs_data_has_user_value(config, "glow")))
            b->animated = false;
    for (const auto &entry : items) {
        bool roles[2]{};
        for (int n = 0; n < 2; ++n) {
            int policy = entry.item[n] ? n : 1 - n;
            roles[n] = entry.subject[policy];
        }
        b->identical = b->identical && roles[0] == roles[1];
        b->animated = b->animated && roles[0] == roles[1];
    }
    bool ok = true;
    bool has_light[2]{};
    for (int n = 0; n < 2 && ok; ++n) {
        auto &endpoint = b->endpoints[n];
        endpoint.output_target = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
        if (!endpoint.output_target) {
            ok = false;
            break;
        }
        if (!configs[n])
            continue;
        endpoint.treatment_scene = obs_scene_create_private("Glowbox transition treatment");
        auto *config = obs_data_create();
        obs_data_apply(config, configs[n]);
        for (const auto *ordered : layout.order[n]) {
            const auto &entry = *ordered;
            auto *original = entry.item[n] ? entry.item[n] : entry.item[1 - n];
            auto *copy = obs_scene_add(endpoint.treatment_scene, entry.source);
            obs_sceneitem_set_visible(copy, (entry.item[0] && obs_sceneitem_visible(entry.item[0])) ||
                                                (entry.item[1] && obs_sceneitem_visible(entry.item[1])));
            obs_transform_info transform{};
            obs_sceneitem_get_info2(original, &transform);
            obs_sceneitem_set_info2(copy, &transform);
            obs_sceneitem_crop crop{};
            obs_sceneitem_get_crop(original, &crop);
            obs_sceneitem_set_crop(copy, &crop);
            obs_sceneitem_set_scale_filter(copy, obs_sceneitem_get_scale_filter(original));
            obs_sceneitem_set_blending_mode(copy, obs_sceneitem_get_blending_mode(original));
            obs_sceneitem_set_blending_method(copy, obs_sceneitem_get_blending_method(original));
            const int policy = entry.item[n] ? n : 1 - n;
            bool subject = entry.subject[policy];
            obs_data_set_bool(config, subject_setting_key(copy).c_str(), subject);
        }
        endpoint.endpoint_compositor_ref = obs_source_get_ref(filters[n].glow);
        auto *owner = endpoint.endpoint_compositor_ref
                          ? static_cast<Compositor *>(obs_obj_get_data(endpoint.endpoint_compositor_ref))
                          : nullptr;
        endpoint.treatment_filter = create_transition_treatment(config, owner);
        obs_data_release(config);
        if (!endpoint.treatment_filter) {
            ok = false;
            break;
        }
        obs_source_filter_add(obs_scene_get_source(endpoint.treatment_scene), endpoint.treatment_filter);
        auto *state = static_cast<Compositor *>(obs_obj_get_data(endpoint.treatment_filter));
        has_light[n] = resolve_scene_light(state, n ? sz : sa);
        if (has_light[n]) {
            b->identical = false;
        }
    }
    // When only one scene has a light, fade its strength to zero in the other scene.
    if (ok && has_light[0] != has_light[1]) {
        const int absent = has_light[0] ? 1 : 0;
        if (b->endpoints[absent].treatment_filter) {
            auto *state = static_cast<Compositor *>(obs_obj_get_data(b->endpoints[absent].treatment_filter));
            resolve_scene_light(state, absent ? sa : sz);
            state->lighting.spotlight_amount = 0;
            state->lighting.rays_amount = 0;
            state->lighting.lightwash_intensity = 0;
        }
    }
    // Pair topmost or custom-linked Atmosphere sources so 3D particle state and settings morph cleanly.
    if (ok && b->endpoints[0].treatment_filter && b->endpoints[1].treatment_filter) {
        auto match = find_matched_atmosphere_pair(sa, sz);
        ParticleSettings start_settings, end_settings;
        const auto treatment_plane = [&](int idx) -> float {
            auto *tf = b->endpoints[idx].treatment_filter;
            if (!tf) return -1.f;
            auto *comp = static_cast<Compositor *>(obs_obj_get_data(tf));
            return comp ? spotlight_plane_scale(comp) : -1.f;
        };
        bool morph = match.a && match.b &&
                     snapshot_atmosphere_source(match.a, start_settings, b->atmosphere_morph.motion,
                                                b->atmosphere_morph.time,
                                                b->atmosphere_morph.motion_speed, treatment_plane(0)) &&
                     snapshot_atmosphere_settings(match.b, end_settings, treatment_plane(1));
        if (morph) {
            start_settings.area = start_settings.area_mode == int(ParticleAreaMode::SpawnArea)
                ? match.area_a : ParticleAreaRegion{};
            end_settings.area = end_settings.area_mode == int(ParticleAreaMode::SpawnArea)
                ? match.area_b : ParticleAreaRegion{};
            const auto winding = [](const ParticleAreaRegion &area) {
                return area.axis_u.x * area.axis_v.y - area.axis_u.y * area.axis_v.x;
            };
            // Let Move fade each live emitter through bursts and flips. A shared simulation
            // would restart finished bursts or respawn particles inside the collapsed box.
            morph = start_settings.playback_mode == int(PlaybackMode::Continuous) &&
                    end_settings.playback_mode == int(PlaybackMode::Continuous) &&
                    !(start_settings.area.active && end_settings.area.active &&
                      winding(start_settings.area) * winding(end_settings.area) < 0.f);
        }
        if (morph && (match.a != match.b || !equal_particle_settings(start_settings, end_settings))) {
            b->atmosphere_morph.active = true;
            b->atmosphere_morph.source_a = match.a;
            b->atmosphere_morph.source_b = match.b;
            b->atmosphere_morph.start_settings = start_settings;
            b->atmosphere_morph.end_settings = end_settings;
            auto target = end_settings;
            target.seed = start_settings.seed;
            b->atmosphere_morph.target_motion.begin_morph_target(b->atmosphere_morph.motion, target);
            b->atmosphere_morph.last_ns = 0;
            b->atmosphere_morph.overrides[0].target_source = match.a;
            b->atmosphere_morph.overrides[1].target_source = match.b;
            b->atmosphere_morph.overrides[0].paired_source = match.b;
            b->atmosphere_morph.overrides[1].paired_source = match.a;
            static_cast<Compositor *>(obs_obj_get_data(b->endpoints[0].treatment_filter))
                ->atmosphere_morph = &b->atmosphere_morph.overrides[0];
            static_cast<Compositor *>(obs_obj_get_data(b->endpoints[1].treatment_filter))
                ->atmosphere_morph = &b->atmosphere_morph.overrides[1];
            b->identical = false;
        } else {
            b->atmosphere_morph.motion = {};
            obs_source_release(match.a);
            obs_source_release(match.b);
        }
    }
    // Different light or effect modes need separate renders, with both lights following the same path.
    if (ok && b->endpoints[0].treatment_filter && b->endpoints[1].treatment_filter && !b->identical) {
        b->interpolate = true;
        auto *from = static_cast<Compositor *>(obs_obj_get_data(b->endpoints[0].treatment_filter));
        auto *to = static_cast<Compositor *>(obs_obj_get_data(b->endpoints[1].treatment_filter));
        b->animation = animation_between(from, to);
        b->animated = b->animated && from->lighting.light_type == to->lighting.light_type &&
                      from->lighting.light_pattern == to->lighting.light_pattern &&
                      from->lighting.lightwash_type == to->lighting.lightwash_type &&
                      (from->lighting.light_pattern != 1 || same_canopy(from, to));
        b->animated = b->animated && from->rim_enabled == to->rim_enabled &&
                      (!from->rim_enabled || b->animation.interpolate_rim);
        const bool from_shadow = from->shadow_amount > 0;
        const bool to_shadow = to->shadow_amount > 0;
        b->animated = b->animated && from_shadow == to_shadow &&
                      (!from_shadow || b->animation.interpolate_shadow);
        b->one_mode = from->screen_mode == to->screen_mode && !b->atmosphere_morph.active;
    }
    if (ok)
        for (int n = 0; n < 2; ++n)
            if (b->endpoints[n].treatment_filter) {
                auto &endpoint = b->endpoints[n];
                auto *f = static_cast<Compositor *>(obs_obj_get_data(endpoint.treatment_filter));
                const bool shadows = (configs[0] && obs_data_get_bool(configs[0], "shadow_enabled")) ||
                                     (configs[1] && obs_data_get_bool(configs[1], "shadow_enabled"));
                if (!f->rim_follow_source && !reactive_requested(f) && !shadows)
                    continue;
                for (int endpoint_index = 0; endpoint_index < 2; ++endpoint_index) {
                    auto *scene = endpoint_index ? sz : sa;
                    auto *roles = obs_data_create();
                    EndpointRoles context{&items, roles, n};
                    obs_scene_enum_items(scene, copy_endpoint_role, &context);
                    if (shadows) {
                        endpoint.shadow_pivot[endpoint_index] = subject_centre(f, scene, roles);
                        endpoint.shadow_pivot[endpoint_index].x /=
                            std::max(1.f, (float)obs_source_get_width(obs_scene_get_source(scene)));
                        endpoint.shadow_pivot[endpoint_index].y /=
                            std::max(1.f, (float)obs_source_get_height(obs_scene_get_source(scene)));
                    }
                    endpoint.rim_geometry[endpoint_index] = rim_light_geometry(f, scene, roles);
                    endpoint.spatial_geometry[endpoint_index] = reactive_geometry(f, scene, roles, true);
                    obs_data_release(roles);
                }
            }
    for (auto *config : configs)
        obs_data_release(config);
    release_filters();
    if (!ok)
        return false;
    for (const auto &entry : items)
        if (!attach_capture(b, entry.source))
            return false;
    return true;
}
void bridge_render(void *data, gs_effect_t *) {
    auto *b = static_cast<Bridge *>(data);
    auto *parent = obs_filter_get_parent(b->source);
    if (replaying || !parent || strcmp(obs_source_get_unversioned_id(parent), "move_transition")) {
        obs_source_skip_video_filter(b->source);
        return;
    }
    const float t = obs_transition_get_time(parent);
    auto *a = obs_transition_get_source(parent, OBS_TRANSITION_SOURCE_A);
    auto *z = obs_transition_get_source(parent, OBS_TRANSITION_SOURCE_B);
    if (!a || !z || t <= 0 || t >= 1) {
        if (b->attempted) {
            handoff_history(b, parent);
            clear(b);
        }
        // Move skips scene filters at rest. Keep direct endpoint rendering only for settled scenes.
        obs_source_t *settled = (t <= 0) ? a : (t >= 1 ? (z ? z : a) : nullptr);
        if (settled && obs_scene_from_source(settled))
            obs_transition_video_render_direct(
                parent, (t >= 1 && z) ? OBS_TRANSITION_SOURCE_B : OBS_TRANSITION_SOURCE_A);
        else
            obs_source_skip_video_filter(b->source);
        obs_source_release(a);
        obs_source_release(z);
        return;
    }
    if (b->from != a || b->to != z) {
        handoff_history(b, parent);
        clear(b);
    }
    if (!b->attempted) {
        // Retry until both scenes have their shaders, including the hidden scene.
        Filters endpoints[2];
        obs_source_enum_filters(a, find_filter, &endpoints[0]);
        obs_source_enum_filters(z, find_filter, &endpoints[1]);
        bool effects_ready = true;
        bool attachment_failed = shader_preparation_state() == ShaderPreparation::Failed;
        for (auto &endpoint : endpoints) {
            if (endpoint.glow) {
                auto *state = static_cast<Compositor *>(obs_obj_get_data(endpoint.glow));
                if (!state)
                    effects_ready = false;
                else {
                    if (!ensure_support_effect(state))
                        effects_ready = false;
                    if (state->support_failed)
                        attachment_failed = true;
                }
                obs_source_release(endpoint.glow);
            }
        }
        if (!effects_ready) {
            if (attachment_failed) {
                b->attempted = true;
                b->ready = false;
            } else {
                obs_transition_video_render_direct(parent, OBS_TRANSITION_SOURCE_A);
                draw_shader_preparation(obs_source_get_base_width(parent), obs_source_get_base_height(parent),
                                        false);
                obs_source_release(a);
                obs_source_release(z);
                return;
            }
        } else {
            b->ready = prepare(b, a, z);
        }
    }
    obs_source_release(a);
    obs_source_release(z);
    if (!b->ready) {
        if (!b->warned) {
            blog(LOG_INFO, "[Glowbox] Move compatibility: no supported pair of scene compositors; using "
                           "ordinary Move rendering");
            b->warned = true;
        }
        obs_source_skip_video_filter(b->source);
        return;
    }
    const uint32_t w = obs_source_get_base_width(parent), h = obs_source_get_base_height(parent);
    const bool srgb = gs_framebuffer_srgb_enabled();
    gs_enable_framebuffer_srgb(false);
    gs_blend_state_push();
    gs_blend_function(GS_BLEND_ONE, GS_BLEND_ZERO);
    replaying = true;
    const bool initialized = prime_captures(b, parent, w, h);
    const float progress = move_eased(t, b->easing, b->easing_curve);
    if (b->atmosphere_morph.active) {
        const uint64_t now_ns = os_gettime_ns();
        const double wall_dt = b->atmosphere_morph.last_ns
            ? std::clamp(double(now_ns - b->atmosphere_morph.last_ns) * 1e-9, 0.0, 0.05)
            : 0.0;
        b->atmosphere_morph.last_ns = now_ns;
        ParticleSettings appearances[2];
        build_morph_appearances(b->atmosphere_morph.start_settings,
                                b->atmosphere_morph.end_settings,
                                progress, appearances);
        const float speed = appearances[0].speed;
        const double elapsed = wall_dt * double(speed);
        b->atmosphere_morph.time += elapsed;
        if (speed > 0) b->atmosphere_morph.motion_speed = speed;
        b->atmosphere_morph.motion.update_morph(b->atmosphere_morph.target_motion,
            appearances[0], appearances[1], progress, elapsed, b->atmosphere_morph.motion_speed);
        ++b->atmosphere_morph.revision;
        for (int n = 0; n < 2; ++n) {
            const auto &endpoint = n ? b->atmosphere_morph.end_settings : b->atmosphere_morph.start_settings;
            auto &ov = b->atmosphere_morph.overrides[n];
            ov.settings = appearances[n];
            ov.settings.volume = endpoint.volume;
            ov.settings.seed = endpoint.seed;
            ov.settings.show_depth_guide = false;
            const auto &motion = n == 1
                ? b->atmosphere_morph.target_motion : b->atmosphere_morph.motion;
            ov.particles = motion.particles();
            ov.splashes = motion.splashes();
            ov.time = b->atmosphere_morph.time;
            ov.motion_speed = b->atmosphere_morph.motion_speed;
            ov.motion_generation = motion.generation();
            ov.motion_revision = b->atmosphere_morph.revision;
            if (b->endpoints[n].treatment_filter) {
                static_cast<Compositor *>(obs_obj_get_data(b->endpoints[n].treatment_filter))
                    ->atmosphere_morph = &ov;
            }
        }
    }
    const bool single = b->identical || (b->animated && b->one_mode);
    if (b->interpolate && !b->identical) {
        animate(static_cast<Compositor *>(obs_obj_get_data(b->endpoints[0].treatment_filter)), b->animation,
                progress);
        if (!single)
            animate(static_cast<Compositor *>(obs_obj_get_data(b->endpoints[1].treatment_filter)),
                    b->animation, progress);
    }
    move_spatial_light(b->endpoints[0], progress);
    if (!single)
        move_spatial_light(b->endpoints[1], progress);
    follow_move_light(b->endpoints[0], progress, w, h);
    if (!single)
        follow_move_light(b->endpoints[1], progress, w, h);
    bool ok = initialized && w && h && render_transition_endpoint(b, b->endpoints[0], parent, w, h) &&
              (single || render_transition_endpoint(b, b->endpoints[1], parent, w, h));
    if (ok) {
        auto *filter = b->endpoints[0].treatment_filter ? b->endpoints[0].treatment_filter
                                                        : b->endpoints[1].treatment_filter;
        auto *f = static_cast<Compositor *>(obs_obj_get_data(filter));
        gs_effect_set_texture(shader_parameter(f, "transition_a"),
                              gs_texrender_get_texture(b->endpoints[0].output_target));
        gs_effect_set_texture(shader_parameter(f, "transition_b"),
                              gs_texrender_get_texture(b->endpoints[single ? 0 : 1].output_target));
        gs_effect_set_float(shader_parameter(f, "transition_mix"), std::clamp(progress, 0.f, 1.f));
        while (gs_effect_loop(f->effect, "TransitionBlend"))
            gs_draw_sprite(nullptr, 0, w, h);
        ++b->completed;
    }
    replaying = false;
    gs_blend_state_pop();
    gs_enable_framebuffer_srgb(srgb);
    if (!ok) {
        if (!b->warned) {
            blog(LOG_WARNING,
                 "[Glowbox] Move replay could not preserve the scene masks; using ordinary Move rendering");
            b->warned = true;
        }
        obs_source_skip_video_filter(b->source);
    }
}
void bridge_tick(void *data, float) {
    auto *b = static_cast<Bridge *>(data);
    auto *parent = obs_filter_get_parent(b->source);
    if (b->attempted &&
        (!parent || (obs_transition_get_time(parent) <= 0 || obs_transition_get_time(parent) >= 1))) {
        obs_enter_graphics();
        if (parent)
            handoff_history(b, parent);
        clear(b);
        obs_leave_graphics();
    }
}
const char *bridge_name(void *) {
    return "Glowbox Move compatibility (automatic)";
}
void *bridge_create(obs_data_t *, obs_source_t *source) {
    auto *b = new Bridge;
    b->source = source;
    return b;
}
void bridge_destroy(void *data) {
    auto *b = static_cast<Bridge *>(data);
    obs_enter_graphics();
    clear(b);
    obs_leave_graphics();
    delete b;
}

void find_bridge(obs_source_t *, obs_source_t *filter, void *data) {
    if (!strcmp(obs_source_get_unversioned_id(filter), bridge_id))
        static_cast<std::vector<obs_source_t *> *>(data)->push_back(obs_source_get_ref(filter));
}
struct SavedHelpers {
    bool bridge_seen = false;
    std::vector<obs_source_t *> remove;
};
void collect_saved_helpers(obs_source_t *, obs_source_t *filter, void *data) {
    auto *helpers = static_cast<SavedHelpers *>(data);
    const char *id = obs_source_get_unversioned_id(filter);
    if (!strcmp(id, tag_id)) {
        if (!capture_owned(filter))
            helpers->remove.push_back(obs_source_get_ref(filter));
    }
    if (!strcmp(id, bridge_id)) {
        if (helpers->bridge_seen)
            helpers->remove.push_back(obs_source_get_ref(filter));
        helpers->bridge_seen = true;
    }
}
void source_loaded(void *, calldata_t *params) {
    auto *source = static_cast<obs_source_t *>(calldata_ptr(params, "source"));
    if (!source)
        return;
    SavedHelpers helpers;
    obs_source_enum_filters(source, collect_saved_helpers, &helpers);
    for (auto *filter : helpers.remove) {
        obs_source_filter_remove(source, filter);
        obs_source_release(filter);
    }
}
struct Discovery {
    std::vector<obs_source_t *> moves, scenes, stale;
};
bool gather(void *data, obs_source_t *source) {
    auto *d = static_cast<Discovery *>(data);
    // Scene transitions are also private in OBS, so collect every Move transition
    // and every scene or group now, then exclude item Show/Hide transitions outside the source lock.
    if (!strcmp(obs_source_get_unversioned_id(source), "move_transition"))
        if (auto *ref = obs_source_get_ref(source))
            d->moves.push_back(ref);
    if (obs_scene_from_source(source) || obs_group_from_source(source))
        if (auto *ref = obs_source_get_ref(source))
            d->scenes.push_back(ref);
    if (!strcmp(obs_source_get_unversioned_id(source), tag_id)) {
        if (obs_obj_get_data(source) && !capture_owned(source))
            if (auto *ref = obs_source_get_ref(source))
                d->stale.push_back(ref);
    }
    return true;
}
bool collect_item_transitions(obs_scene_t *, obs_sceneitem_t *item, void *data) {
    auto *transitions = static_cast<std::unordered_set<obs_source_t *> *>(data);
    if (auto *show = obs_sceneitem_get_transition(item, true))
        transitions->insert(show);
    if (auto *hide = obs_sceneitem_get_transition(item, false))
        transitions->insert(hide);
    return true;
}
void discover(void *, float seconds) {
    static float elapsed = 1;
    elapsed += seconds;
    if (elapsed < .1f)
        return;
    elapsed = 0;
    sync_move_bridges();
}
} // namespace
void sync_move_bridges() {
    Discovery discovery;
    obs_enum_all_sources(gather, &discovery);
    std::unordered_set<obs_source_t *> item_transitions;
    for (auto *scene_source : discovery.scenes) {
        obs_scene_t *scene = obs_scene_from_source(scene_source);
        if (!scene)
            scene = obs_group_from_source(scene_source);
        if (scene)
            obs_scene_enum_items(scene, collect_item_transitions, &item_transitions);
        obs_source_release(scene_source);
    }
    for (auto *filter : discovery.stale) {
        auto *parent = obs_filter_get_parent(filter);
        if (parent)
            obs_source_filter_remove(parent, filter);
        obs_source_release(filter);
    }
    for (auto *source : discovery.moves) {
        std::vector<obs_source_t *> helpers;
        obs_source_enum_filters(source, find_bridge, &helpers);
        if (item_transitions.count(source)) {
            for (auto *filter : helpers) {
                obs_source_filter_remove(source, filter);
                obs_source_release(filter);
            }
        } else {
            if (helpers.empty()) {
                auto *filter = obs_source_create_private(bridge_id, "Glowbox Move compatibility", nullptr);
                if (filter) {
                    obs_source_filter_add(source, filter);
                    obs_source_release(filter);
                }
            }
            for (size_t i = 0; i < helpers.size(); ++i) {
                if (i)
                    obs_source_filter_remove(source, helpers[i]);
                obs_source_release(helpers[i]);
            }
        }
        obs_source_release(source);
    }
}
void start_move_integration() {
    move::register_capture();
    obs_source_info bridge{};
    bridge.id = bridge_id;
    bridge.type = OBS_SOURCE_TYPE_FILTER;
    bridge.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_CAP_DISABLED | OBS_SOURCE_CAP_DONT_SHOW_PROPERTIES;
    bridge.get_name = bridge_name;
    bridge.create = bridge_create;
    bridge.destroy = bridge_destroy;
    bridge.video_render = bridge_render;
    bridge.video_tick = bridge_tick;
    obs_register_source(&bridge);
    signal_handler_connect(obs_get_signal_handler(), "source_load", source_loaded, nullptr);
    obs_add_tick_callback(discover, nullptr);
}
void stop_move_integration() {
    obs_remove_tick_callback(discover, nullptr);
    signal_handler_disconnect(obs_get_signal_handler(), "source_load", source_loaded, nullptr);
}
} // namespace glowbox
