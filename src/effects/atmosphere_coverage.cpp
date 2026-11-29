#include "effects/atmosphere_internal.hpp"

namespace glowbox {
using namespace atmosphere_detail;

namespace {
thread_local Compositor *capturing = nullptr;

std::vector<vec2> clip_to_group(const std::vector<vec2> &input, const matrix4 &transform,
                                const obs_sceneitem_crop &crop, uint32_t width, uint32_t height) {
    const float right = float(width) - crop.right, bottom = float(height) - crop.bottom;
    if (right <= crop.left || bottom <= crop.top) return {};
    vec2 corners[] = {{float(crop.left), float(crop.top)}, {right, float(crop.top)},
                      {right, bottom}, {float(crop.left), bottom}};
    for (auto &corner : corners) {
        vec3 point;
        vec3_set(&point, corner.x, corner.y, 0);
        vec3_transform(&point, &point, &transform);
        corner = {point.x, point.y};
    }
    const float winding = transform.x.x * transform.y.y - transform.x.y * transform.y.x >= 0 ? 1.f : -1.f;
    auto result = input;
    for (int side = 0; side < 4 && !result.empty(); ++side) {
        const auto a = corners[side], b = corners[(side + 1) % 4];
        const auto distance = [&](vec2 p) { return winding * ((b.x - a.x) * (p.y - a.y) - (b.y - a.y) * (p.x - a.x)); };
        auto polygon = std::move(result);
        result.clear();
        auto previous = polygon.back();
        float previous_distance = distance(previous);
        for (const auto point : polygon) {
            const float current_distance = distance(point);
            if ((current_distance >= 0) != (previous_distance >= 0)) {
                const float t = previous_distance / (previous_distance - current_distance);
                result.push_back({previous.x + (point.x - previous.x) * t, previous.y + (point.y - previous.y) * t});
            }
            if (current_distance >= 0) result.push_back(point);
            previous = point;
            previous_distance = current_distance;
        }
    }
    return result;
}

void collect_particles(Compositor *f, obs_source_t *source, const matrix4 &transform,
                       const obs_sceneitem_crop &crop, float opacity, int64_t item_id,
                       const std::vector<int64_t> &path,
                       const std::vector<vec2> &clip, const SourcePolicy &parent_policy = {}) {
    if (clip.empty()) return;
    if (is_atmosphere(source)) {
        if (!f->width || !f->height) return;
        if (int(crop.left) + int(crop.right) >= 1920 || int(crop.top) + int(crop.bottom) >= 1080) return;
        auto *capture_source = source;
        const auto *morph = f->atmosphere_morph;
        const bool linked = morph && (source == morph->target_source || source == morph->paired_source);
        if (linked) {
            // Move may switch which matched source it draws at halfway. Both represent the same live particles.
            source = morph->target_source;
            const auto &placements = f->atmosphere->placements;
            if (std::any_of(placements.begin(), placements.end(), [source, capture_source](const auto &entry) {
                    return entry.source == source && entry.capture_source != capture_source;
                })) return;
        }
        auto *particles = static_cast<ParticleSource *>(obs_obj_get_data(source));
        if (!particles) return;
        ParticlePlacement placement;
        placement.source_ref = std::shared_ptr<obs_source_t>(obs_source_get_ref(source), obs_source_release);
        placement.source = placement.source_ref.get();
        if (!placement.source) return;
        placement.capture_source = capture_source;
        const bool morphed = f->atmosphere_morph && f->atmosphere_morph->target_source == source;
        if (morphed) {
            placement.settings = f->atmosphere_morph->settings;
            placement.time = f->atmosphere_morph->time;
            placement.motion_speed = f->atmosphere_morph->motion_speed;
            placement.particles = f->atmosphere_morph->particles;
            placement.splashes = f->atmosphere_morph->splashes;
            placement.motion_generation = f->atmosphere_morph->motion_generation;
            placement.motion_revision = f->atmosphere_morph->motion_revision;
            placement.custom_atlas = particles->images.snapshot();
        } else {
            const ParticleAreaRegion live_area = compute_particle_area_region(transform, crop, f->width, f->height);
            const SubjectAvoidBoxes live_subjects = collect_subject_boxes(f);
            const float live_plane = spotlight_plane_scale(f);
            std::lock_guard<std::mutex> lock(particles->mutex);
            placement.emitter = f->atmosphere->emitter_for(*particles, item_id, path);
            auto &emitter = *placement.emitter;
            emitter.scene_placement = !f->scene_capture_callback;
            const bool spawn_mode = emitter.settings.area_mode == int(ParticleAreaMode::SpawnArea);
            const matrix4 draw_transform = spawn_mode ? full_canvas_transform(f->width, f->height) : transform;
            if (spawn_mode) emitter.subject_space.transformed = false;
            else emitter.subject_space.set(draw_transform, f->width, f->height);
            emitter.subject_space.crop = spawn_mode
                ? vec4{0.f, 0.f, 1920.f, 1080.f}
                : vec4{float(crop.left), float(crop.top), float(1920 - crop.right), float(1080 - crop.bottom)};
            emitter.place(live_area, emitter.subject_space.to_local(live_subjects), live_plane,
                          f->scene_capture_callback != nullptr);
            if (emitter.one_shot() && emitter.motion.is_burst_idle()) return;
            const float scale = std::max(.001f, std::min(std::hypot(draw_transform.x.x, draw_transform.x.y),
                                                          std::hypot(draw_transform.y.x, draw_transform.y.y)));
            emitter.motion.cover_pixel_radius(.65f / scale);
            placement.settings = emitter.settings;
            placement.time = emitter.time;
            placement.motion_speed = emitter.motion_speed;
            placement.particles = emitter.motion.particles();
            placement.splashes = emitter.motion.splashes();
            placement.motion_generation = emitter.motion.generation();
            placement.motion_revision = emitter.revision;
            placement.awaiting_burst_draw = emitter.one_shot() &&
                emitter.burst_start == ParticleEmitter::BurstStart::WaitingForDraw;
            placement.custom_atlas = particles->images.snapshot();
        }
        placement.source_uuid = obs_source_get_uuid(source);
        placement.item_id = item_id;
        placement.policy = particle_source_policy(source, parent_policy);
        placement.color_match = placement.policy.match_override >= 0 ? placement.policy.match_override : f->color_match_strength;
        const std::string reactive_id = snapshot_reactive_source_id(f);
        placement.reactive_override = source_matches_reference(source, reactive_id.c_str()) ? 0.f : placement.policy.reactive_override;
        if (!placement.settings.count || placement.settings.opacity <= 0) return;
        if (uses_custom_artwork(placement.settings) &&
            (!placement.custom_atlas || !placement.custom_atlas->valid()))
            return;
        const bool spawn_area_mode = placement.settings.area_mode == int(ParticleAreaMode::SpawnArea);
        placement.layer_order = f->atmosphere->layers.size() - 1;
        placement.group_path = path;
        placement.clip = clip;
        placement.transform = spawn_area_mode ? full_canvas_transform(f->width, f->height) : transform;
        placement.opacity = opacity;
        placement.crop = spawn_area_mode
            ? vec4{0.f, 0.f, 1920.f, 1080.f}
            : vec4{float(crop.left), float(crop.top), float(1920 - crop.right), float(1080 - crop.bottom)};
        f->atmosphere->placements.push_back(std::move(placement));
        return;
    }
    auto *group = obs_group_from_source(source);
    if (!group) return;
    const auto group_clip = clip_to_group(clip, transform, crop, obs_source_get_width(source), obs_source_get_height(source));
    struct Children {
        Compositor *filter;
        matrix4 parent;
        float opacity;
        int64_t item_id;
        const std::vector<int64_t> &path;
        const std::vector<vec2> &clip;
        SourcePolicy policy;
    } children{f, transform, opacity, item_id, path, group_clip, particle_source_policy(source, parent_policy)};
    obs_scene_enum_items(group, [](obs_scene_t *, obs_sceneitem_t *item, void *data) {
        auto &children = *static_cast<Children *>(data);
        const bool visible = obs_sceneitem_visible(item);
        auto *transition = playing_item_transition(item);
        const float opacity = transition ? transition_opacity(transition) : visible ? 1.f : 0.f;
        if (opacity <= 0) return true;
        obs_sceneitem_crop child_crop{};
        const matrix4 placed = compose_item_transform(item, children.parent, child_crop);
        auto path = children.path;
        path.push_back(obs_sceneitem_get_id(item));
        collect_particles(children.filter, obs_sceneitem_get_source(item), placed, child_crop,
                          children.opacity * opacity, children.item_id, path,
                          children.clip, children.policy);
        return true;
    }, &children);
}

bool has_covering_source(obs_source_t *source) {
    if (is_atmosphere(source)) return false;
    auto *group = obs_group_from_source(source);
    if (!group) return true;
    bool found = false;
    obs_scene_enum_items(group, [](obs_scene_t *, obs_sceneitem_t *item, void *data) {
        if (item_is_visible_or_hiding(item))
            *static_cast<bool *>(data) |= has_covering_source(obs_sceneitem_get_source(item));
        return !*static_cast<bool *>(data);
    }, &found);
    return found;
}

void collect_layer_particles(Compositor *f, const LayerView *view) {
    auto *a = f->atmosphere;
    if (has_covering_source(view->original)) a->covering_layers.push_back(a->layers.size());
    a->layers.push_back(view);
    matrix4 transform;
    gs_matrix_get(&transform);
    obs_sceneitem_crop crop{};
    int64_t item_id = 0;
    for (const auto &item : f->items) {
        if (item.view != view) continue;
        item_id = item.id;
        obs_sceneitem_force_update_transform(item.item);
        matrix4 draw;
        obs_sceneitem_get_draw_transform(item.item, &draw);
        crop = visible_item_crop(item.item, draw);
        if (!f->scene_capture_callback) {
            // A cropped item needs its scene-space placement matrix.
            matrix4 origin;
            matrix4_identity(&origin);
            matrix4_translate3f(&origin, &origin, view->offset_x - crop.left, view->offset_y - crop.top, 0);
            matrix4_mul(&transform, &origin, &draw);
        }
        break;
    }
    const std::vector<vec2> clip = {{0, 0}, {float(f->width), 0},
        {float(f->width), float(f->height)}, {0, float(f->height)}};
    collect_particles(f, view->original, transform, crop, transition_opacity(view->transition),
                      item_id, {}, clip);
}

bool sync_coverage_scene(Compositor *f, obs_scene_t *&scene) {
    std::vector<obs_sceneitem_t *> items;
    if (scene) obs_scene_enum_items(scene, [](obs_scene_t *, obs_sceneitem_t *item, void *data) {
        static_cast<std::vector<obs_sceneitem_t *> *>(data)->push_back(item);
        return true;
    }, &items);
    bool rebuild = items.size() != f->items.size();
    for (size_t i = 0; !rebuild && i < items.size(); ++i)
        rebuild = obs_sceneitem_get_source(items[i]) != f->items[i].wrapper;
    if (rebuild || !scene) {
        obs_scene_release(scene);
        scene = obs_scene_duplicate(f->mirror, "Glowbox atmosphere coverage", OBS_SCENE_DUP_PRIVATE_REFS);
        return scene != nullptr;
    }
    for (size_t i = 0; i < items.size(); ++i) {
        auto *original = f->items[i].item;
        copy_sceneitem_visual_state(items[i], original, obs_sceneitem_visible(original));
    }
    return true;
}

void block_outside_group(const ParticlePlacement &placement, uint32_t width, uint32_t height) {
    if (placement.group_path.empty()) return;
    // Red and green occlude the material. Blue marks centers outside the group for cast light.
    const vec4 blocked = {1, 1, 1, 1};
    if (placement.clip.size() < 3) {
        gs_clear(GS_CLEAR_COLOR, &blocked, 0, 0);
        return;
    }
    auto *solid = obs_get_base_effect(OBS_EFFECT_SOLID);
    gs_effect_set_vec4(gs_effect_get_param_by_name(solid, "color"), &blocked);
    gs_blend_state_push();
    gs_blend_function(GS_BLEND_ONE, GS_BLEND_ZERO);
    const float reach = 4.f * (width + height);
    while (gs_effect_loop(solid, "Solid")) {
        for (size_t i = 0; i < placement.clip.size(); ++i) {
            const auto a = placement.clip[i], b = placement.clip[(i + 1) % placement.clip.size()];
            const float length = std::hypot(b.x - a.x, b.y - a.y);
            if (length < .001f) continue;
            const vec2 along = {(b.x - a.x) * reach / length, (b.y - a.y) * reach / length};
            const vec2 first = {a.x - along.x, a.y - along.y}, last = {b.x + along.x, b.y + along.y};
            const vec2 outer_first = {first.x + along.y, first.y - along.x};
            const vec2 outer_last = {last.x + along.y, last.y - along.x};
            gs_render_start(false);
            for (auto point : {first, last, outer_first, outer_first, last, outer_last})
                gs_vertex2f(point.x, point.y);
            gs_render_stop(GS_TRIS);
        }
    }
    gs_blend_state_pop();
}
} // namespace

GroupSubset::~GroupSubset() { clear(); }

void GroupSubset::clear() {
    obs_scene_release(scene);
    scene = nullptr;
    for (auto &child : children) obs_source_release(child.wrapper);
    children.clear();
}

bool GroupSubset::sync(Compositor *f, obs_source_t *source, const std::vector<int64_t> &path, size_t depth) {
    auto *group = obs_group_from_source(source);
    if (!group || depth >= path.size()) return false;
    std::vector<obs_sceneitem_t *> items;
    obs_scene_enum_items(group, [](obs_scene_t *, obs_sceneitem_t *item, void *data) {
        obs_sceneitem_addref(item);
        static_cast<std::vector<obs_sceneitem_t *> *>(data)->push_back(item);
        return true;
    }, &items);
    bool rebuild = !scene || items.size() != children.size();
    for (size_t i = 0; !rebuild && i < items.size(); ++i)
        rebuild = children[i].id != obs_sceneitem_get_id(items[i]) ||
                  children[i].view->original != obs_sceneitem_get_source(items[i]);
    if (rebuild) {
        clear();
        scene = obs_scene_duplicate(group, "Glowbox group coverage", OBS_SCENE_DUP_PRIVATE_REFS);
        // Replay hooks belong to the live Move capture, never copy them into a mask scene.
        std::vector<obs_source_t *> hooks;
        if (scene) obs_source_enum_filters(obs_scene_get_source(scene), [](obs_source_t *, obs_source_t *filter, void *data) {
            if (!std::strcmp(obs_source_get_unversioned_id(filter), "glowbox_move_capture"))
                static_cast<std::vector<obs_source_t *> *>(data)->push_back(obs_source_get_ref(filter));
        }, &hooks);
        for (auto *hook : hooks) {
            obs_source_filter_remove(obs_scene_get_source(scene), hook);
            obs_source_release(hook);
        }
        std::vector<obs_sceneitem_t *> copies;
        if (scene) obs_scene_enum_items(scene, [](obs_scene_t *, obs_sceneitem_t *item, void *data) {
            obs_sceneitem_addref(item);
            static_cast<std::vector<obs_sceneitem_t *> *>(data)->push_back(item);
            return true;
        }, &copies);
        for (auto *item : copies) {
            obs_sceneitem_remove(item);
            obs_sceneitem_release(item);
        }
        for (auto *item : items) {
            if (!scene) break;
            LayerView *view = nullptr;
            auto *wrapper = create_layer_source(obs_sceneitem_get_source(item), f->effect, &view);
            auto *placed = (wrapper && view && view->effect) ? obs_scene_add(scene, wrapper) : nullptr;
            if (!placed) {
                obs_source_release(wrapper);
                break;
            }
            children.push_back({obs_sceneitem_get_id(item), wrapper, view, placed, nullptr});
        }
    }
    bool ok = scene && children.size() == items.size();
    bool above = false, found = false;
    for (size_t i = 0; ok && i < items.size(); ++i) {
        auto *original = items[i];
        auto &child = children[i];
        const bool boundary = child.id == path[depth];
        const bool nested = boundary && depth + 1 < path.size();
        const bool visible = obs_sceneitem_visible(original);
        auto *transition = playing_item_transition(original);
        const float opacity = transition ? transition_opacity(transition) : visible ? 1.f : 0.f;
        child.view->owner = f;
        child.view->skip = !(above || nested) || opacity <= 0;
        obs_source_release(child.view->coverage_input);
        child.view->coverage_input = nullptr;
        obs_source_release(child.view->transition);
        child.view->transition = nullptr;
        if (nested) {
            if (!child.nested) child.nested = std::make_unique<GroupSubset>();
            ok = child.nested->sync(f, child.view->original, path, depth + 1);
            if (ok) child.view->coverage_input = obs_source_get_ref(obs_scene_get_source(child.nested->scene));
        } else {
            child.nested.reset();
            if (transition && opacity > 0 && opacity < 1) child.view->transition = obs_source_get_ref(transition);
        }
        copy_sceneitem_visual_state(child.item, original, visible || opacity > 0);
        obs_sceneitem_force_update_transform(child.item);
        child.view->offset_x = child.view->offset_y = 0;
        if (obs_sceneitem_is_group(original)) {
            matrix4 expected, actual;
            obs_sceneitem_get_draw_transform(original, &expected);
            obs_sceneitem_get_draw_transform(child.item, &actual);
            const float dx = expected.t.x - actual.t.x, dy = expected.t.y - actual.t.y;
            const float determinant = actual.x.x * actual.y.y - actual.y.x * actual.x.y;
            if (std::abs(determinant) > .000001f) {
                child.view->offset_x = (dx * actual.y.y - dy * actual.y.x) / determinant;
                child.view->offset_y = (dy * actual.x.x - dx * actual.x.y) / determinant;
            }
        }
        above |= boundary;
        found |= boundary;
    }
    for (auto *item : items) obs_sceneitem_release(item);
    return ok && found;
}

bool subject_item_sim_bounds(const Compositor *f, const MirrorItem &item, float subject_plane,
                             float &left, float &top, float &right, float &bottom) {
    if (!item.view || !item.view->is_treated_subject || !item.mask_item ||
        !obs_sceneitem_visible(item.mask_item))
        return false;
    const float sx = 1920.f / float(f->width);
    const float sy = 1080.f / float(f->height);
    matrix4 box;
    obs_sceneitem_get_box_transform(item.mask_item, &box);
    left = 1920.f;
    right = 0.f;
    top = 1080.f;
    bottom = 0.f;
    for (float u : {0.f, 1.f}) {
        for (float v : {0.f, 1.f}) {
            vec3 pt;
            vec3_set(&pt, u, v, 0.f);
            vec3_transform(&pt, &pt, &box);
            if (scene_view_active(f->view)) {
                const auto projected = scene_project_point(
                    f->view, subject_plane, float(f->height), {pt.x, pt.y});
                pt.x = projected.x;
                pt.y = projected.y;
            }
            const float sim_x = pt.x * sx;
            const float sim_y = pt.y * sy;
            left = std::min(left, sim_x);
            right = std::max(right, sim_x);
            top = std::min(top, sim_y);
            bottom = std::max(bottom, sim_y);
        }
    }
    left = std::clamp(left, 0.f, 1920.f);
    right = std::clamp(right, 0.f, 1920.f);
    top = std::clamp(top, 0.f, 1080.f);
    bottom = std::clamp(bottom, 0.f, 1080.f);
    return (right - left) > 2.f && (bottom - top) > 2.f;
}

bool has_full_canvas_subject_item(const Compositor *f) {
    if (!f || !f->layered || !f->width || !f->height) return false;
    const float plane = spotlight_plane_scale(f);
    for (const auto &item : f->items) {
        float left = 0.f, top = 0.f, right = 0.f, bottom = 0.f;
        if (!subject_item_sim_bounds(f, item, plane, left, top, right, bottom)) continue;
        if ((right - left) * (bottom - top) >= .75f * (1920.f * 1080.f)) return true;
    }
    return false;
}

SubjectAvoidBoxes collect_subject_boxes(const Compositor *f) {
    SubjectAvoidBoxes out{};
    if (!f || !f->layered || !f->width || !f->height) return out;
    out.subject_plane = spotlight_plane_scale(f);
    bool skipped_full_canvas = false;
    for (const auto &item : f->items) {
        if (out.count >= max_subject_boxes) break;
        float left = 0.f, top = 0.f, right = 0.f, bottom = 0.f;
        if (!subject_item_sim_bounds(f, item, out.subject_plane, left, top, right, bottom)) continue;
        const float w = right - left;
        const float h = bottom - top;
        if (w * h >= .75f * (1920.f * 1080.f)) {
            skipped_full_canvas = true;
            continue;
        }
        const float inset_left = left + w * .10f;
        const float inset_right = right - w * .10f;
        const float inset_top = top + h * .10f;
        const float inset_bottom = bottom - h * .05f;
        if (inset_right > inset_left && inset_bottom > inset_top)
            out.boxes[out.count++] = {inset_left, inset_top, inset_right, inset_bottom};
    }
    if (skipped_full_canvas && f->atmosphere && f->atmosphere->avoid_alpha_valid &&
        out.count < max_subject_boxes) {
        out.boxes[out.count++] = f->atmosphere->avoid_alpha_box;
    }
    return out;
}

AtmosphereCapture::AtmosphereCapture(Compositor *f, bool enabled) : previous(capturing) {
    if (enabled && !f->atmosphere) f->atmosphere = new Atmosphere;
    capturing = enabled && f->scene_capture_callback ? f : nullptr;
    if (enabled && !f->scene_capture_callback) {
        // OBS can reuse a cropped item's texture without calling its render callback.
        for (const auto &item : f->items)
            if (!item.view->skip && obs_sceneitem_visible(item.item))
                collect_layer_particles(f, item.view);
    }
}

AtmosphereCapture::~AtmosphereCapture() {
    capturing = previous;
}

void collect_atmosphere_layer(const LayerView *view) {
    if (capturing && capturing == view->owner && !capturing->sampling_reference &&
        !capturing->scene_capture_discovering)
        collect_layer_particles(capturing, view);
}

vec2 atmosphere_coverage_weights(const LayerView *view) {
    if (view->owner->scene_capture_discovering) return {0.f, 0.f};
    auto *a = view->owner->atmosphere;
    a->current_layer = a->coverage_order++;
    if (!view->owner->scene_capture_callback) {
        // Cached OBS textures can skip a layer's callback, use its recorded placement.
        a->current_layer = std::find(a->layers.begin(), a->layers.end(), view) - a->layers.begin();
    }
    const bool above = a->current_layer > a->coverage_layer;
    const bool protected_source = view->protection != SourceProtection::None;
    return {above || protected_source ? 1.f : 0.f,
            above || protected_source || view->is_treated_subject ? 1.f : 0.f};
}

gs_texture_t *atmosphere_group_coverage(LayerView *view) {
    auto *f = view->owner;
    auto *a = f->atmosphere;
    const auto *placement = a->covered_placement;
    if (!placement || placement->group_path.empty() || a->current_layer != placement->layer_order) return nullptr;
    auto &coverage = *a->active_coverage;
    if (!coverage.group) coverage.group = std::make_unique<GroupSubset>();
    if (!coverage.group->sync(f, view->original, placement->group_path, 0)) {
        view->mask_capture_failed = true;
        return nullptr;
    }
    auto *&target = coverage.group_target;
    const auto w = obs_source_get_width(view->original), h = obs_source_get_height(view->original);
    if (!w || !h || !begin_clear_target(target, GS_RGBA, w, h, w, h)) {
        view->mask_capture_failed = true;
        return nullptr;
    }
    gs_blend_state_push();
    gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
    obs_source_video_render(obs_scene_get_source(coverage.group->scene));
    gs_blend_state_pop();
    gs_texrender_end(target);
    return gs_texrender_get_texture(target);
}

bool prepare_coverage(Compositor *f) {
    auto *a = f->atmosphere;
    size_t used = 0;
    std::vector<std::pair<size_t, gs_texture_t *>> captured;
    for (auto &placement : a->placements) {
        const auto above = std::upper_bound(a->covering_layers.begin(), a->covering_layers.end(), placement.layer_order);
        if (above == a->covering_layers.end() && placement.group_path.empty()) continue;
        const auto previous = std::find_if(captured.begin(), captured.end(),
            [&](const auto &entry) { return placement.group_path.empty() && above != a->covering_layers.end() && entry.first == *above; });
        if (previous != captured.end()) {
            placement.coverage = previous->second;
            continue;
        }
        if (used == a->coverage.size()) a->coverage.push_back({});
        auto &coverage = a->coverage[used++];
        auto *&target = coverage.target;
        if (!sync_coverage_scene(f, coverage.scene) ||
            !begin_clear_target(target, GS_RGBA16F, f->width, f->height, f->width, f->height))
            return false;
        a->coverage_layer = placement.layer_order;
        a->coverage_order = 0;
        a->active_coverage = &coverage;
        a->covered_placement = &placement;
        draw_mask_scene(f, coverage.scene, LayerCaptureMode::AtmosphereCoverage);
        a->active_coverage = nullptr;
        a->covered_placement = nullptr;
        block_outside_group(placement, f->width, f->height);
        gs_texrender_end(target);
        if (f->scene_capture_failed || std::any_of(f->items.begin(), f->items.end(),
            [](const MirrorItem &item) { return item.view->mask_capture_failed; })) return false;
        placement.coverage = gs_texrender_get_texture(target);
        if (placement.group_path.empty()) captured.push_back({*above, placement.coverage});
    }
    while (a->coverage.size() > used) {
        destroy_coverage(a->coverage.back());
        a->coverage.pop_back();
    }
    return true;
}
} // namespace glowbox
