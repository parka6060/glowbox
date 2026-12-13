#include "compositor/compositor.hpp"
#include "compositor/source_participation.hpp"
#include "scene/capture_bounds.hpp"

namespace glowbox {
static bool source_contains_atmosphere(obs_source_t *source) {
    if (!source)
        return false;
    if (strcmp(obs_source_get_unversioned_id(source), "glowbox_atmosphere") == 0)
        return true;
    auto *group = obs_group_from_source(source);
    if (!group)
        return false;
    bool found = false;
    obs_scene_enum_items(group, [](obs_scene_t *, obs_sceneitem_t *child, void *data) {
        if (!sceneitem_visible_or_hiding(child))
            return true;
        if (source_contains_atmosphere(obs_sceneitem_get_source(child)))
            *static_cast<bool *>(data) = true;
        return !*static_cast<bool *>(data);
    }, &found);
    return found;
}
obs_sceneitem_crop visible_item_crop(obs_sceneitem_t *item, const matrix4 &draw) {
    obs_sceneitem_crop crop{};
    obs_sceneitem_get_crop(item, &crop);
    const auto type = obs_sceneitem_get_bounds_type(item);
    if (!obs_sceneitem_get_bounds_crop(item) || (type != OBS_BOUNDS_SCALE_OUTER &&
        type != OBS_BOUNDS_SCALE_TO_WIDTH && type != OBS_BOUNDS_SCALE_TO_HEIGHT)) return crop;

    // OBS includes scaling in the draw matrix, but exposes only the manual source crop.
    vec2 bounds, scale;
    obs_sceneitem_get_bounds(item, &bounds);
    obs_sceneitem_get_scale(item, &scale);
    auto *source = obs_sceneitem_get_source(item);
    const float sx = std::hypot(draw.x.x, draw.x.y), sy = std::hypot(draw.y.x, draw.y.y);
    const float overflow_x = (float(obs_source_get_width(source)) - crop.left - crop.right) * sx - bounds.x;
    const float overflow_y = (float(obs_source_get_height(source)) - crop.top - crop.bottom) * sy - bounds.y;
    const bool horizontal = overflow_x > .1f;
    if (!horizontal && overflow_y <= .1f) return crop;
    const float units = horizontal ? sx : sy;
    if (units <= 0.f) return crop;
    const float excess = (horizontal ? overflow_x : overflow_y) / units;
    const auto align = obs_sceneitem_get_bounds_alignment(item);
    const auto near_edge = horizontal ? OBS_ALIGN_LEFT : OBS_ALIGN_TOP;
    const auto far_edge = horizontal ? OBS_ALIGN_RIGHT : OBS_ALIGN_BOTTOM;
    float first = (align & near_edge) ? 0.f : (align & far_edge) ? excess : excess * .5f;
    float last = excess - first;
    if ((horizontal ? scale.x : scale.y) < 0.f) std::swap(first, last);
    (horizontal ? crop.left : crop.top) += int(std::round(first));
    (horizontal ? crop.right : crop.bottom) += int(std::round(last));
    return crop;
}

void draw_mask_scene(Compositor *filter, obs_scene_t *scene, LayerCaptureMode mode) {
    const bool subject = mode == LayerCaptureMode::SubjectCoverage;
    for (auto &item : filter->items) {
        if (subject)
            item.view->mask = true;
        else
            item.view->capture_mode = mode;
        item.view->mask_capture_failed = false;
    }
    filter->rendering_layers = true;
    draw_compositor_scene(filter, scene);
    filter->rendering_layers = false;
    for (auto &item : filter->items) {
        if (subject)
            item.view->mask = false;
        else
            item.view->capture_mode = LayerCaptureMode::None;
    }
}

void draw_compositor_scene(Compositor *f, obs_scene_t *scene) {
    if (f->scene_capture_callback) {
        std::vector<SceneCaptureLayer> layers;
        for (const auto &entry : f->items) {
            auto *item = scene == f->background_mirror ? entry.background_item
                       : scene == f->mask_mirror ? entry.mask_item
                       : scene == f->protected_mirror ? entry.protected_item
                       : scene == f->protection_mask_mirror ? entry.protection_mask_item
                       : scene == f->lighting_mask_mirror ? entry.lighting_mask_item
                       : scene == f->post_protected_mirror ? entry.post_protected_item
                                                             : entry.item;
            layers.push_back({entry.view->original, entry.wrapper, item && obs_sceneitem_visible(item)});
        }
        f->scene_capture_is_base_pass = scene == f->mirror;
        if (!f->scene_capture_callback(f->scene_capture_context, layers.data(), layers.size()))
            f->scene_capture_failed = true;
        return;
    }
    obs_source_video_render(obs_scene_get_source(scene));
}

void clear_mirror(Compositor *f) {
    if (f->mirror)
        obs_scene_release(f->mirror);
    if (f->background_mirror)
        obs_scene_release(f->background_mirror);
    if (f->mask_mirror)
        obs_scene_release(f->mask_mirror);
    if (f->protected_mirror)
        obs_scene_release(f->protected_mirror);
    if (f->protection_mask_mirror)
        obs_scene_release(f->protection_mask_mirror);
    if (f->lighting_mask_mirror) obs_scene_release(f->lighting_mask_mirror);
    if (f->post_protected_mirror) obs_scene_release(f->post_protected_mirror);
    f->post_protected_mirror = nullptr;
    f->lighting_mask_mirror=nullptr;
    f->protected_mirror = nullptr;
    f->protection_mask_mirror = nullptr;
    f->background_mirror = nullptr;
    f->mask_mirror = nullptr;
    f->mirror = nullptr;
    f->has_post_protected = false;
    f->has_blended_items = false;
    for (auto &item : f->items)
        obs_source_release(item.wrapper);
    f->items.clear();
}
static std::mutex subject_settings_mutex;
std::string subject_setting_key(obs_sceneitem_t *item) {
    std::lock_guard<std::mutex> lock(subject_settings_mutex);
    auto *data = obs_sceneitem_get_private_settings(item);
    std::string key = obs_data_get_string(data, "glowbox_subject_key");
    obs_data_release(data);
    return key.empty() ? "subject_" + std::to_string(obs_sceneitem_get_id(item)) : key;
}
// Studio Mode copies item private settings, but renumbers scene-item IDs.
// Keep selection identity on the item and migrate the old numeric keys once.
void prepare_subject_settings(Compositor *f, obs_scene_t *scene) {
    // OBS can retain a failed source handle without a compositor instance.
    if (!f || !scene)
        return;
    std::lock_guard<std::mutex> subject_lock(subject_settings_mutex);
    struct Context {
        Compositor *filter;
        obs_data_t *settings = nullptr;
        obs_data_t *layer_settings;
        obs_data_t *migrated_layers = nullptr;
    } context{f, nullptr, retain_layer_settings(f)};
    if (!context.layer_settings)
        return;
    obs_scene_enum_items(scene, [](obs_scene_t *owner, obs_sceneitem_t *item, void *opaque) {
        auto &context = *static_cast<Context *>(opaque);
        auto *data = obs_sceneitem_get_private_settings(item);
        const std::string legacy = "subject_" + std::to_string(obs_sceneitem_get_id(item));
        if (!*obs_data_get_string(data, "glowbox_subject_key")) {
            const std::string key = "subject_item_" + std::string(obs_source_get_uuid(obs_scene_get_source(owner))) + "_" + std::to_string(obs_sceneitem_get_id(item));
            obs_data_set_string(data, "glowbox_subject_key", key.c_str());
        }
        const std::string key = obs_data_get_string(data, "glowbox_subject_key");
        obs_data_t *layers = context.migrated_layers ? context.migrated_layers : context.layer_settings;
        if (obs_data_has_user_value(layers, legacy.c_str())) {
            if (!context.settings)
                context.settings = obs_source_get_settings(context.filter->source);
            if (context.settings && obs_data_has_user_value(context.settings, legacy.c_str())) {
                obs_data_set_bool(context.settings, key.c_str(), obs_data_get_bool(context.settings, legacy.c_str()));
                obs_data_unset_user_value(context.settings, legacy.c_str());
            }
            if (!context.migrated_layers) {
                context.migrated_layers = obs_data_create();
                obs_data_apply(context.migrated_layers, context.layer_settings);
                layers = context.migrated_layers;
            }
            obs_data_set_bool(layers, key.c_str(), obs_data_get_bool(layers, legacy.c_str()));
            obs_data_unset_user_value(layers, legacy.c_str());
        }
        obs_data_release(data);
        return true;
    }, &context);
    if (context.migrated_layers) {
        obs_data_t *previous = nullptr;
        {
            std::lock_guard<std::mutex> lock(f->settings_mutex);
            previous = f->layer_settings;
            f->layer_settings = context.migrated_layers;
        }
        if (previous)
            obs_data_release(previous);
    }
    obs_data_release(context.layer_settings);
    obs_data_release(context.settings);
}
static bool collect_item(obs_scene_t *, obs_sceneitem_t *item, void *data) {
    if (obs_source_removed(obs_sceneitem_get_source(item)))
        return true;
    obs_sceneitem_addref(item);
    ((std::vector<obs_sceneitem_t *> *)data)->push_back(item);
    return true;
}
obs_source_t *playing_item_transition(obs_sceneitem_t *item) {
    auto *transition = obs_sceneitem_get_transition(item, obs_sceneitem_visible(item));
    if (!transition)
        return nullptr;
    // Show/Hide runs between a source and transparency.
    // Once playback stops, the active source is input A.
    auto *from = obs_transition_get_source(transition, OBS_TRANSITION_SOURCE_A);
    auto *destination = obs_transition_get_active_source(transition);
    const bool playing = from != destination;
    obs_source_release(from);
    obs_source_release(destination);
    return playing ? transition : nullptr;
}
bool sync_mirror(Compositor *f, obs_scene_t *scene, const SceneFeatures *features, bool dust_active) {
    f->additive_background = false;
    f->has_post_protected = false;
    f->has_blended_items = false;
    if (!scene) {
        f->composition_failure = "parent is not a scene";
        return false;
    }
    prepare_subject_settings(f, scene);
    obs_data_t *layer_settings = retain_layer_settings(f);
    struct RoleGuard {
        obs_data_t *data;
        ~RoleGuard() {
            if (data)
                obs_data_release(data);
        }
    } role_guard{layer_settings};
    std::vector<obs_sceneitem_t *> live;
    obs_scene_enum_items(scene, collect_item, &live);
    bool has_group = false;
    if (!f->scene_capture_callback) {
        for (auto *item : live) {
            if (!obs_sceneitem_is_group(item) || !sceneitem_visible_or_hiding(item))
                continue;
            bool has_child = false;
            obs_scene_enum_items(
                obs_sceneitem_group_get_scene(item),
                [](obs_scene_t *, obs_sceneitem_t *child, void *data) {
                    if (sceneitem_visible_or_hiding(child)) {
                        *static_cast<bool *>(data) = true;
                        return false;
                    }
                    return true;
                },
                &has_child);
            if (has_child) {
                has_group = true;
                break;
            }
        }
    }
    if (has_group) {
        // OBS refreshes group bounds during its owning scene's render_filter.
        if (!f->layout_render)
            f->layout_render = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
        gs_texrender_reset(f->layout_render);
        if (gs_texrender_begin(f->layout_render, 1, 1)) {
            gs_ortho(0, (float)f->width, 0, (float)f->height, -100, 100);
            f->rendering_layers = true;
            obs_source_video_render(obs_scene_get_source(scene));
            f->rendering_layers = false;
            gs_texrender_end(f->layout_render);
        }
        for (auto *item : live)
            obs_sceneitem_release(item);
        live.clear();
        obs_scene_enum_items(scene, collect_item, &live);
    }
    struct PlannedItem {
        bool visible = false;
        bool hiding = false;
        bool visible_or_hiding = false;
        bool is_video = false;
        bool is_subject = false;
        bool is_atmosphere = false;
        bool post_protected = false;
        bool passive_blend = false;
        obs_blending_type blend = OBS_BLEND_NORMAL;
        SourcePolicy policy{};
        SourceProtection protection = SourceProtection::None;
    };
    std::vector<PlannedItem> plan(live.size());
    for (size_t i = 0; i < live.size(); ++i) {
        auto *src = obs_sceneitem_get_source(live[i]);
        auto &p = plan[i];
        p.visible = obs_sceneitem_visible(live[i]);
        p.hiding = !p.visible && playing_item_transition(live[i]) != nullptr;
        p.visible_or_hiding = p.visible || p.hiding;
        p.is_video = src && (obs_source_get_output_flags(src) & OBS_SOURCE_VIDEO) != 0;
        auto override_it = f->move_policy_overrides.find(src);
        p.policy = override_it != f->move_policy_overrides.end() ? override_it->second : source_policy(src);
        p.protection = source_protection(p.policy);
        p.blend = obs_sceneitem_get_blending_mode(live[i]);
        p.is_subject = layer_settings && obs_data_get_bool(layer_settings, subject_setting_key(live[i]).c_str());
        p.is_atmosphere = source_contains_atmosphere(src);
    }
    //THIS IS A TEMPORARY WORK AROUND UNTILL A BETTER SYSTEM FOR 0.9.2
    for (size_t idx = live.size(); idx-- > 0;) {
        auto &p = plan[idx];
        if (!p.visible_or_hiding || !p.is_video)
            continue;
        if (source_is_metadata_light(obs_sceneitem_get_source(live[idx])))
            continue;
        if (p.is_atmosphere)
            break;
        if (p.protection == SourceProtection::Protected) {
            p.post_protected = true;
            f->has_post_protected = true;
            continue;
        }
        break;
    }
    bool interior_exclusions = false;
    for (const auto &p : plan) {
        if (p.visible_or_hiding && p.is_video && !p.post_protected && !p.is_atmosphere &&
            p.protection != SourceProtection::None)
            interior_exclusions = true;
    }
    if (!interior_exclusions && f->has_exclusions)
        release_exclusion_buffers(f);
    f->has_exclusions = interior_exclusions;
    if (features) {
        f->has_spotlight_overrides = ((f->lighting.spotlight_amount > 0 || dust_active) && features->light) ||
            (f->lighting.spotlight_amount > 0 && f->lighting.rays_amount > 0 && features->rays) ||
            (f->lighting.rays_amount > 0 && f->has_exclusions);
    }
    bool supported = true, rebuild = !f->mirror || live.size() != f->items.size() ||
                                    f->has_exclusions != (f->protected_mirror != nullptr) ||
                                    (f->has_exclusions || f->has_reactive_overrides) != (f->protection_mask_mirror != nullptr) ||
                                    f->has_spotlight_overrides != (f->lighting_mask_mirror != nullptr) ||
                                    f->has_post_protected != (f->post_protected_mirror != nullptr);
    const auto reject_blend = [&](obs_sceneitem_t *item, const char *detail) {
        auto *src = obs_sceneitem_get_source(item);
        const char *name = src ? obs_source_get_name(src) : nullptr;
        const auto mode = obs_sceneitem_get_blending_mode(item);
        if (!f->composition_failure) {
            f->composition_failure = "source coverage cannot compose this blend arrangement";
            f->composition_failure_item_id = obs_sceneitem_get_id(item);
            f->composition_failure_blend_mode = int(mode);
        }
        f->composition_issues.push_back({
            obs_sceneitem_get_id(item),
            int(mode),
            name && *name ? std::string(name) : std::string("unavailable"),
            detail ? std::string(detail) : std::string(),
        });
        supported = false;
    };
    bool interior_excluded_below = false;
    bool non_zero_mask_below = false;
    for (size_t i = 0; i < live.size(); ++i) {
        auto &p = plan[i];
        if (p.visible_or_hiding && p.is_video && !p.post_protected) {
            if (p.blend != OBS_BLEND_NORMAL) {
                const bool has_mask_override = p.policy.receive >= 0 || p.policy.produce_effects != 1 ||
                                               p.policy.receive_effects != 1 || p.policy.receive_spotlight != 1 ||
                                               p.policy.receive_rays != 1 || p.policy.reactive_override >= 0;
                if (p.protection != SourceProtection::None) {
                    reject_blend(live[i], "interior Excluded or Spill item cannot use a non-Normal blend mode");
                } else if (p.is_subject) {
                    reject_blend(live[i], "Subject item cannot use a non-Normal blend mode");
                } else if (has_mask_override) {
                    reject_blend(live[i], "non-Normal blended item cannot use Source Controls mask overrides");
                } else if (interior_excluded_below) {
                    reject_blend(live[i], "non-Normal blended item sits above an interior Excluded or Spill item");
                } else if (p.blend == OBS_BLEND_SUBTRACT &&
                           (non_zero_mask_below || f->has_exclusions || f->has_reactive_overrides || f->has_spotlight_overrides)) {
                    reject_blend(live[i], "Subtract blend mode cannot compose over active subject or coverage masks");
                } else {
                    p.passive_blend = true;
                    f->has_blended_items = true;
                }
            }
            if (p.blend == OBS_BLEND_ADDITIVE && !p.passive_blend)
                f->additive_background = true;
            if (!p.is_atmosphere && p.protection != SourceProtection::None)
                interior_excluded_below = true;
            const bool has_any_mask = p.is_subject || p.protection != SourceProtection::None ||
                                      p.policy.produce_effects != 1 || p.policy.receive_effects != 1 ||
                                      p.policy.receive_spotlight != 1 || p.policy.receive_rays != 1 ||
                                      p.policy.reactive_override >= 0;
            non_zero_mask_below |= has_any_mask;
        }
        if (!rebuild && (f->items[i].id != obs_sceneitem_get_id(live[i]) ||
                         f->items[i].view->original != obs_sceneitem_get_source(live[i])))
            rebuild = true;
    }
    if (supported && rebuild) {
        clear_mirror(f);
        f->has_post_protected = std::any_of(plan.begin(), plan.end(), [](const PlannedItem &p) { return p.post_protected; });
        f->has_blended_items = std::any_of(plan.begin(), plan.end(), [](const PlannedItem &p) { return p.passive_blend; });
        f->mirror = obs_scene_create_private("Glowbox composition");
        f->background_mirror = obs_scene_create_private("Glowbox background");
        // OBS caches cropped/scaled scene items within a frame. Mask rendering
        // needs its own items so it cannot reuse the color capture's textures.
        f->mask_mirror = obs_scene_create_private("Glowbox subject mask");
        if (f->has_exclusions) {
            f->protected_mirror = obs_scene_create_private("Glowbox protected colors");
            if (!f->protected_mirror) supported = false;
        }
        if (f->has_exclusions || f->has_reactive_overrides) {
            f->protection_mask_mirror = obs_scene_create_private("Glowbox source coverage");
            if (!f->protection_mask_mirror) supported = false;
        }
        if (f->has_spotlight_overrides) {
            f->lighting_mask_mirror=obs_scene_create_private("Glowbox lighting coverage");
            if (!f->lighting_mask_mirror) supported=false;
        }
        if (f->has_post_protected) {
            f->post_protected_mirror = obs_scene_create_private("Glowbox post-protected");
            if (!f->post_protected_mirror) supported = false;
        }
        if (!f->mirror || !f->background_mirror || !f->mask_mirror)
            supported = false;
        for (auto *item : live) {
            if (!supported)
                break;
            LayerView *view = nullptr;
            auto *wrapper = create_layer_source(obs_sceneitem_get_source(item), f->effect, &view);
            if (!wrapper || !view || !view->effect) {
                if (wrapper)
                    obs_source_release(wrapper);
                supported = false;
                break;
            }
            auto *copy = obs_scene_add(f->mirror, wrapper);
            if (!copy) {
                obs_source_release(wrapper);
                supported = false;
                break;
            }
            auto *background_copy = obs_scene_add(f->background_mirror, wrapper);
            if (!background_copy) {
                obs_source_release(wrapper);
                supported = false;
                break;
            }
            auto *mask_copy = obs_scene_add(f->mask_mirror, wrapper);
            if (!mask_copy) {
                obs_source_release(wrapper);
                supported = false;
                break;
            }
            auto *protected_copy = f->has_exclusions ? obs_scene_add(f->protected_mirror, wrapper) : nullptr;
            auto *protection_mask_copy =
                f->protection_mask_mirror ? obs_scene_add(f->protection_mask_mirror, wrapper) : nullptr;
            auto *lighting_copy=f->lighting_mask_mirror ? obs_scene_add(f->lighting_mask_mirror,wrapper) : nullptr;
            auto *post_protected_copy =
                f->post_protected_mirror ? obs_scene_add(f->post_protected_mirror, wrapper) : nullptr;
            if ((f->lighting_mask_mirror && !lighting_copy) || (f->has_exclusions && !protected_copy) ||
                (f->protection_mask_mirror && !protection_mask_copy) ||
                (f->post_protected_mirror && !post_protected_copy)) {
                obs_source_release(wrapper);
                supported = false;
                break;
            }
            f->items.push_back({obs_sceneitem_get_id(item), wrapper, copy, view, background_copy, mask_copy,
                                protected_copy, protection_mask_copy, lighting_copy, post_protected_copy});
        }
    }
    if (!supported && !f->composition_failure)
        f->composition_failure = "could not create composition scenes or layers";
    if (supported) {
        // Mirror scenes use the OBS video canvas, so source dimensions must match.

        auto *mirror_source = obs_scene_get_source(f->mirror);
        supported = obs_source_get_width(mirror_source) == f->width &&
                    obs_source_get_height(mirror_source) == f->height;
        if (!supported)
            f->composition_failure = "scene dimensions do not match the video canvas";
    }
    if (supported)
        for (size_t i = 0; i < live.size(); ++i) {
            auto &entry = f->items[i];
            auto *transition = f->scene_capture_callback ? nullptr : obs_source_get_ref(playing_item_transition(live[i]));
            obs_source_release(entry.view->transition);
            entry.view->transition = transition;
            const bool visible = obs_sceneitem_visible(live[i]) || transition;
            if (transition) {
                obs_transition_set_size(transition, obs_source_get_width(entry.view->original),
                                        obs_source_get_height(entry.view->original));
            }
            obs_transform_info transform = {};
            obs_sceneitem_get_info2(live[i], &transform);
            obs_sceneitem_crop crop = {};
            obs_sceneitem_get_crop(live[i], &crop);
            bool transform_changed =
                !entry.configured || memcmp(&transform, &entry.transform, sizeof(transform)) != 0;
            bool crop_changed = !entry.configured || memcmp(&crop, &entry.crop, sizeof(crop)) != 0;
            bool subject = layer_settings && obs_data_get_bool(layer_settings, subject_setting_key(live[i]).c_str());
            entry.view->is_subject_plane=subject;
            const auto view_translation=scene_plane_translation(f->view,subject?subject_plane_distance(f->subject_depth):1.f,float(f->height));
            transform_changed=transform_changed || entry.view_translation.x!=view_translation.x || entry.view_translation.y!=view_translation.y;
            auto projected_transform=transform;
            if (scene_view_active(f->view)) {
                projected_transform.pos.x+=view_translation.x;
                projected_transform.pos.y+=view_translation.y;
            }
            const uint32_t raw_w = obs_source_get_width(entry.view->original);
            const uint32_t raw_h = obs_source_get_height(entry.view->original);
            const bool oversize = !f->scene_capture_callback &&
                clamp_capture_extent(raw_w, raw_h, entry.view->capture_axis_limit).clamped;
            obs_sceneitem_crop copy_crop = crop;
            bool empty_crop = false;
            if (oversize) {
                const int64_t crop_x = int64_t(std::max(0, crop.left)) + int64_t(std::max(0, crop.right));
                const int64_t crop_y = int64_t(std::max(0, crop.top)) + int64_t(std::max(0, crop.bottom));
                empty_crop = int64_t(raw_w) <= crop_x || int64_t(raw_h) <= crop_y;
                const uint32_t vis_w = int64_t(raw_w) > crop_x ? uint32_t(int64_t(raw_w) - crop_x) : 1u;
                const uint32_t vis_h = int64_t(raw_h) > crop_y ? uint32_t(int64_t(raw_h) - crop_y) : 1u;
                const auto clamped = clamp_capture_extent(vis_w, vis_h, entry.view->capture_axis_limit);
                if (!entry.view->clamped_capture ||
                    memcmp(&entry.view->raw_crop, &crop, sizeof(crop)) != 0 ||
                    entry.view->raw_width != raw_w || entry.view->raw_height != raw_h ||
                    entry.view->clamped_width != clamped.width || entry.view->clamped_height != clamped.height) {
                    transform_changed = true;
                    crop_changed = true;
                }
                entry.view->clamped_capture = !empty_crop;
                entry.view->raw_crop = crop;
                entry.view->raw_width = raw_w;
                entry.view->raw_height = raw_h;
                entry.view->clamped_width = clamped.width;
                entry.view->clamped_height = clamped.height;
                copy_crop = {};
                if (!empty_crop && projected_transform.bounds_type == OBS_BOUNDS_NONE) {
                    projected_transform.scale.x *= float(vis_w) / float(clamped.width);
                    projected_transform.scale.y *= float(vis_h) / float(clamped.height);
                } else if (!empty_crop && projected_transform.bounds_type == OBS_BOUNDS_MAX_ONLY &&
                           (float(vis_w) > projected_transform.bounds.x ||
                            float(vis_h) > projected_transform.bounds.y)) {
                    projected_transform.bounds_type = OBS_BOUNDS_SCALE_INNER;
                }
            } else {
                if (entry.view->clamped_capture) {
                    transform_changed = true;
                    crop_changed = true;
                }
                entry.view->clamped_capture = false;
                entry.view->raw_crop = {};
                entry.view->raw_width = raw_w;
                entry.view->raw_height = raw_h;
                entry.view->clamped_width = 0;
                entry.view->clamped_height = 0;
            }
            const auto &policy = plan[i].policy;
            entry.view->treatment = policy;
            entry.view->owner = f;
            entry.view->protection = source_protection(policy);
            entry.view->passive_blend = plan[i].passive_blend;
            entry.view->blend_mode = plan[i].blend;
            const bool is_post_protected = plan[i].post_protected;
            for (auto *copy : {entry.item, entry.background_item, entry.mask_item,
                               entry.protected_item, entry.protection_mask_item,
                               entry.lighting_mask_item, entry.post_protected_item}) {
                if (!copy)
                    continue;
                auto *copy_settings = obs_sceneitem_get_private_settings(copy);
                obs_data_set_string(copy_settings, "glowbox_subject_key", subject_setting_key(live[i]).c_str());
                obs_data_release(copy_settings);
                if (transform_changed)
                    obs_sceneitem_set_info2(copy, &projected_transform);
                if (crop_changed)
                    obs_sceneitem_set_crop(copy, &copy_crop);
                auto scale = obs_sceneitem_get_scale_filter(live[i]);
                auto method = obs_sceneitem_get_blending_method(live[i]);
                auto mode = obs_sceneitem_get_blending_mode(live[i]);
                if (scale != obs_sceneitem_get_scale_filter(copy))
                    obs_sceneitem_set_scale_filter(copy, scale);
                if (method != obs_sceneitem_get_blending_method(copy))
                    obs_sceneitem_set_blending_method(copy, method);
                if (mode != obs_sceneitem_get_blending_mode(copy))
                    obs_sceneitem_set_blending_mode(copy, mode);
                bool copy_visible = visible && !empty_crop;
                if (is_post_protected) {
                    copy_visible = copy_visible && (copy == entry.post_protected_item);
                } else {
                    if (copy == entry.post_protected_item)
                        copy_visible = false;
                    else if (copy == entry.background_item && (subject || entry.view->protection != SourceProtection::None))
                        copy_visible = false;
                    else if (plan[i].passive_blend &&
                             (copy == entry.mask_item || copy == entry.protection_mask_item ||
                              copy == entry.lighting_mask_item))
                        copy_visible = false;
                }
                obs_sceneitem_set_visible(copy, copy_visible);
            }
            if (obs_sceneitem_is_group(live[i])) {
                obs_sceneitem_force_update_transform(entry.item);
                matrix4 original, copy;
                obs_sceneitem_get_draw_transform(live[i], &original);
                obs_sceneitem_get_draw_transform(entry.item, &copy);
                float dx = original.t.x+view_translation.x-copy.t.x, dy = original.t.y+view_translation.y-copy.t.y;
                float determinant = copy.x.x * copy.y.y - copy.y.x * copy.x.y;
                if (std::abs(determinant) > .000001f) {
                    entry.view->offset_x = (dx * copy.y.y - dy * copy.y.x) / determinant;
                    entry.view->offset_y = (dy * copy.x.x - dx * copy.x.y) / determinant;
                }
            }
            entry.view_translation=view_translation;
            entry.transform = transform;
            entry.crop = crop;
            entry.configured = true;
        }
    for (auto *item : live)
        obs_sceneitem_release(item);
    return supported;
}
void configure_layers(Compositor *f, bool background_only) {
    obs_data_t *layer_settings = retain_layer_settings(f);
    struct RoleGuard {
        obs_data_t *data;
        ~RoleGuard() {
            if (data)
                obs_data_release(data);
        }
    } role_guard{layer_settings};
    const bool source_matching = std::any_of(f->items.begin(), f->items.end(),
        [](const MirrorItem &item) { return item.view->treatment.match_override >= 0; });
    const bool selected = layer_settings && std::any_of(f->items.begin(), f->items.end(), [&](const MirrorItem &item) {
        return item.view->protection == SourceProtection::None &&
            obs_data_get_bool(layer_settings, subject_setting_key(item.item).c_str());
    });
    for (auto &item : f->items) {
        std::string key = subject_setting_key(item.item);
        bool subject = layer_settings && obs_data_get_bool(layer_settings, key.c_str());
        item.view->skip = false;
        item.view->mask = false;
        item.view->is_subject_plane=subject;
        subject = subject && item.view->protection == SourceProtection::None;
        item.view->is_treated_subject = subject;
        item.view->color_match_amount =
            !background_only && gs_texrender_get_texture(f->color_sample)
                ? (item.view->treatment.match_override >= 0 ? item.view->treatment.match_override
                      : (subject || (source_matching && !selected && item.view->protection == SourceProtection::None))
                          ? f->color_match_strength : item.view->treatment.color_match)
                : 0;
        item.view->color_sample_texture = gs_texrender_get_texture(f->color_sample);
    }
}
bool sample_background_color(Compositor *f) {
    configure_layers(f, true);
    gs_texrender_reset(f->background_render);
    bool ok = gs_texrender_begin(f->background_render, 112, 60);
    if (ok) {
        vec4 clear;
        vec4_zero(&clear);
        gs_clear(GS_CLEAR_COLOR, &clear, 0, 0);
        gs_ortho(0, (float)f->width, 0, (float)f->height, -100, 100);
        f->rendering_layers = true;
        draw_compositor_scene(f, f->background_mirror);
        f->rendering_layers = false;
        gs_texrender_end(f->background_render);
        // Explicit reference still overrides the automatic background sample.
        ok = sample_color_reference(f, gs_texrender_get_texture(f->background_render));
    }
    return ok;
}

}
