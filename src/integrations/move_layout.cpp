#include "move_layout.hpp"
#include "compositor/compositor.hpp"
#include <algorithm>
#include <cstring>
#include <unordered_map>

namespace glowbox::move {
namespace {
struct Collect {
    std::vector<Item> *items;
    int side;
    obs_data_t *config;
    bool valid = true, has_blended_items = false;
    bool camera_active = false, camera_intermediate = false, has_group_inputs = false;
    bool inherited_role = false, parent_subject = false;
    bool override_child_transition = false;
    std::string reject_reason;
};
static std::string describe_source(obs_source_t *source) {
    const char *name = source ? obs_source_get_name(source) : nullptr;
    return (name && *name) ? std::string(name) : std::string("unknown");
}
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
void find_override_child_transition(obs_source_t *, obs_source_t *filter, void *data) {
    if (!obs_source_enabled(filter) ||
        strcmp(obs_source_get_unversioned_id(filter), "move_transition_override_filter"))
        return;
    auto *settings = obs_source_get_settings(filter);
    for (const char *key : {"transition_match", "transition_in", "transition_out"}) {
        const char *name = obs_data_get_string(settings, key);
        if (*name && strcmp(name, "None"))
            *static_cast<bool *>(data) = true;
    }
    obs_data_release(settings);
}
bool collect(obs_scene_t *, obs_sceneitem_t *item, void *data) {
    auto *c = static_cast<Collect *>(data);
    auto *source = obs_sceneitem_get_source(item);
    if (!(obs_source_get_output_flags(source) & OBS_SOURCE_VIDEO))
        return true;
    const bool visible = obs_sceneitem_visible(item);
    const bool hiding = !visible && sceneitem_visible_or_hiding(item);
    // Move skips hidden items and audio-only sources.
    if (!visible && !hiding)
        return true;
    if (hiding) {
        const auto hide_blend = obs_sceneitem_get_blending_mode(item);
        if (!c->inherited_role && c->camera_active && hide_blend != OBS_BLEND_NORMAL) {
            c->valid = false;
            if (c->reject_reason.empty())
                c->reject_reason = "active item Hide transition conflicts with Move blend mode " +
                                   std::string(blend_mode_name(hide_blend)) + " on '" +
                                   describe_source(source) + "'";
        }
        return true;
    }
    const bool subject = c->inherited_role
                             ? c->parent_subject
                             : c->config && obs_data_get_bool(c->config, subject_setting_key(item).c_str());
    const bool group = obs_sceneitem_is_group(item);
    c->has_group_inputs = c->has_group_inputs || group;
    if (c->camera_active) {
        obs_source_enum_filters(source, find_override_child_transition, &c->override_child_transition);
        if (c->override_child_transition) {
            c->valid = false;
            if (c->reject_reason.empty())
                c->reject_reason = "source '" + describe_source(source) + "' uses a Move override child transition";
        }
        obs_sceneitem_crop crop{};
        obs_sceneitem_get_crop(item, &crop);
        c->camera_intermediate = c->camera_intermediate || group || crop.left || crop.top || crop.right ||
                                 crop.bottom || obs_sceneitem_get_bounds_type(item) != OBS_BOUNDS_NONE;
        if (obs_sceneitem_get_scale_filter(item) != OBS_SCALE_DISABLE ||
            obs_sceneitem_get_blending_method(item) != OBS_BLEND_METHOD_DEFAULT ||
            (obs_source_is_scene(source) && !group)) {
            c->valid = false;
            if (c->reject_reason.empty())
                c->reject_reason = "camera parallax does not support custom scaling, blending method, or nested scene on '" +
                                   describe_source(source) + "'";
        }
        if (group) {
            Collect nested = *c;
            nested.inherited_role = true;
            nested.parent_subject = subject;
            nested.reject_reason.clear();
            obs_scene_enum_items(obs_sceneitem_group_get_scene(item), collect, &nested);
            c->valid = c->valid && nested.valid;
            if (c->reject_reason.empty() && !nested.reject_reason.empty())
                c->reject_reason = nested.reject_reason;
            c->override_child_transition = c->override_child_transition || nested.override_child_transition;
        }
    }
    const auto blend = obs_sceneitem_get_blending_mode(item);
    c->has_blended_items |= blend != OBS_BLEND_NORMAL;
    if (c->camera_active && blend != OBS_BLEND_NORMAL) {
        c->valid = false;
        if (c->reject_reason.empty()) {
            c->reject_reason = "camera parallax does not support blend mode " +
                               std::string(blend_mode_name(blend)) + " on '" + describe_source(source) + "'";
        }
    }
    if (c->inherited_role)
        return true;
    for (auto &entry : *c->items)
        if (entry.source == source) {
            if (entry.item[c->side]) {
                // Move handles each placement, but one source cannot have conflicting subject roles.
                if (subject != entry.subject[c->side]) {
                    c->valid = false;
                    if (c->reject_reason.empty())
                        c->reject_reason = "conflicting Subject roles on repeated source '" + describe_source(source) + "'";
                }
                return true;
            }
            obs_sceneitem_addref(item);
            entry.item[c->side] = item;
            entry.subject[c->side] = subject;
            return true;
        }
    obs_sceneitem_addref(item);
    Item entry;
    entry.source = source;
    entry.item[c->side] = item;
    entry.subject[c->side] = subject;
    c->items->push_back(entry);
    return true;
}

std::string group_signature_key(obs_sceneitem_t *item) {
    auto *source = obs_sceneitem_get_source(item);
    if (!obs_sceneitem_is_group(item)) {
        const char *uuid = source ? obs_source_get_uuid(source) : nullptr;
        return uuid ? uuid : "";
    }
    std::vector<std::string> children;
    obs_scene_enum_items(
        obs_sceneitem_group_get_scene(item),
        [](obs_scene_t *, obs_sceneitem_t *child, void *data) {
            if (sceneitem_visible_or_hiding(child)) {
                std::string key = group_signature_key(child);
                if (!key.empty())
                    static_cast<std::vector<std::string> *>(data)->push_back(std::move(key));
            }
            return true;
        },
        &children);
    if (children.empty())
        return {};
    std::sort(children.begin(), children.end());
    std::string key = "[";
    for (const auto &child : children)
        key += child + "/";
    return key + "]";
}

void collect_group_leaf_uuids(obs_sceneitem_t *item, std::vector<std::string> &out) {
    if (!obs_sceneitem_is_group(item)) {
        const auto *src = obs_sceneitem_get_source(item);
        const char *uuid = src ? obs_source_get_uuid(src) : nullptr;
        if (uuid && *uuid)
            out.emplace_back(uuid);
        return;
    }
    obs_scene_enum_items(
        obs_sceneitem_group_get_scene(item),
        [](obs_scene_t *, obs_sceneitem_t *child, void *data) {
            if (sceneitem_visible_or_hiding(child))
                collect_group_leaf_uuids(child, *static_cast<std::vector<std::string> *>(data));
            return true;
        },
        &out);
}

std::vector<int> match_duplicated_groups(const std::vector<Item> &items) {
    std::vector<int> partner(items.size(), -1);
    std::vector<size_t> unpaired_a, unpaired_b;
    for (size_t i = 0; i < items.size(); ++i) {
        if (items[i].item[0] && !items[i].item[1] && obs_sceneitem_is_group(items[i].item[0]))
            unpaired_a.push_back(i);
        else if (items[i].item[1] && !items[i].item[0] && obs_sceneitem_is_group(items[i].item[1]))
            unpaired_b.push_back(i);
    }
    if (unpaired_a.empty() || unpaired_b.empty())
        return partner;
    std::vector<std::string> sig_a(unpaired_a.size()), sig_b(unpaired_b.size());
    std::vector<std::vector<std::string>> uuids_a(unpaired_a.size()), uuids_b(unpaired_b.size());
    auto prepare_lists = [](const std::vector<size_t> &indices, const std::vector<Item> &all, int side,
                            std::vector<std::string> &sigs, std::vector<std::vector<std::string>> &uuids) {
        for (size_t k = 0; k < indices.size(); ++k) {
            auto *item = all[indices[k]].item[side];
            sigs[k] = group_signature_key(item);
            collect_group_leaf_uuids(item, uuids[k]);
            std::sort(uuids[k].begin(), uuids[k].end());
            uuids[k].erase(std::unique(uuids[k].begin(), uuids[k].end()), uuids[k].end());
        }
    };
    prepare_lists(unpaired_a, items, 0, sig_a, uuids_a);
    prepare_lists(unpaired_b, items, 1, sig_b, uuids_b);
    std::vector<bool> used_a(unpaired_a.size(), false), used_b(unpaired_b.size(), false);
    for (size_t a_idx = 0; a_idx < unpaired_a.size(); ++a_idx) {
        if (sig_a[a_idx].empty())
            continue;
        for (size_t b_idx = 0; b_idx < unpaired_b.size(); ++b_idx) {
            if (!used_b[b_idx] && sig_a[a_idx] == sig_b[b_idx]) {
                used_a[a_idx] = used_b[b_idx] = true;
                partner[unpaired_a[a_idx]] = (int)unpaired_b[b_idx];
                partner[unpaired_b[b_idx]] = (int)unpaired_a[a_idx];
                break;
            }
        }
    }
    for (size_t a_idx = 0; a_idx < unpaired_a.size(); ++a_idx) {
        if (used_a[a_idx] || uuids_a[a_idx].empty())
            continue;
        size_t best_b = unpaired_b.size();
        size_t best_overlap = 0;
        for (size_t b_idx = 0; b_idx < unpaired_b.size(); ++b_idx) {
            if (used_b[b_idx] || uuids_b[b_idx].empty())
                continue;
            size_t overlap = 0, ia = 0, ib = 0;
            while (ia < uuids_a[a_idx].size() && ib < uuids_b[b_idx].size()) {
                if (uuids_a[a_idx][ia] == uuids_b[b_idx][ib]) {
                    ++overlap;
                    ++ia;
                    ++ib;
                } else if (uuids_a[a_idx][ia] < uuids_b[b_idx][ib])
                    ++ia;
                else
                    ++ib;
            }
            const size_t needed = std::max(uuids_a[a_idx].size(), uuids_b[b_idx].size());
            if (overlap > best_overlap && overlap * 2 >= needed) {
                best_overlap = overlap;
                best_b = b_idx;
            }
        }
        if (best_b < unpaired_b.size()) {
            used_a[a_idx] = used_b[best_b] = true;
            partner[unpaired_a[a_idx]] = (int)unpaired_b[best_b];
            partner[unpaired_b[best_b]] = (int)unpaired_a[a_idx];
        }
    }
    return partner;
}

//THIS IS A TEMPORARY WORK AROUND UNTILL A BETTER SYSTEM FOR 0.9.2
struct ScenePlanEntry {
    obs_sceneitem_t *item = nullptr;
    obs_source_t *source = nullptr;
    bool hiding = false;
    bool is_subject = false;
    bool is_atmosphere = false;
    bool post_protected = false;
    bool passive_blend = false;
    obs_blending_type blend = OBS_BLEND_NORMAL;
    SourcePolicy policy{};
    SourceProtection protection = SourceProtection::None;
};

struct ScenePlanContext {
    obs_data_t *config = nullptr;
    std::vector<ScenePlanEntry> entries;
};

bool validate_scene_frame_plan(obs_scene_t *scene, int side, obs_data_t *config, std::vector<Item> &layout_items,
                               bool &has_any_mask, bool &has_subtract_blend, bool &has_interior_exclusion,
                               bool &has_passive_blend, bool &has_post_protected, std::string &reject_reason) {
    ScenePlanContext ctx{config, {}};
    obs_scene_enum_items(
        scene,
        [](obs_scene_t *, obs_sceneitem_t *item, void *data) {
            auto *c = static_cast<ScenePlanContext *>(data);
            auto *source = obs_sceneitem_get_source(item);
            if (!source || obs_source_removed(source) || !(obs_source_get_output_flags(source) & OBS_SOURCE_VIDEO))
                return true;
            const bool visible = obs_sceneitem_visible(item);
            const bool hiding = !visible && sceneitem_visible_or_hiding(item);
            if (!visible && !hiding)
                return true;
            ScenePlanEntry e;
            e.item = item;
            e.source = source;
            e.hiding = hiding;
            e.is_subject = c->config && obs_data_get_bool(c->config, subject_setting_key(item).c_str());
            e.is_atmosphere = source_contains_atmosphere(source);
            e.blend = obs_sceneitem_get_blending_mode(item);
            e.policy = source_policy(source);
            e.protection = source_protection(e.policy);
            c->entries.push_back(e);
            return true;
        },
        &ctx);

    auto &entries = ctx.entries;
    for (size_t idx = entries.size(); idx-- > 0;) {
        auto &p = entries[idx];
        if (source_is_metadata_light(p.source))
            continue;
        if (p.is_atmosphere)
            break;
        if (p.protection == SourceProtection::Protected) {
            p.post_protected = true;
            has_post_protected = true;
            continue;
        }
        break;
    }

    const auto features = scene_features(scene);
    bool has_interior_exclusions = false;
    for (const auto &p : entries) {
        if (source_is_metadata_light(p.source))
            continue;
        if (!p.post_protected && !p.is_atmosphere && p.protection != SourceProtection::None)
            has_interior_exclusions = true;
    }
    has_interior_exclusion |= has_interior_exclusions;
    const bool has_reactive_overrides = features.reactive_overrides;
    const bool has_spotlight_overrides = features.light || features.rays || has_interior_exclusions;

    bool interior_excluded_below = false;
    bool non_zero_mask_below = false;
    for (auto &p : entries) {
        if (p.hiding && p.blend != OBS_BLEND_NORMAL) {
            reject_reason = "active item Hide transition conflicts with Move blend mode " +
                            std::string(blend_mode_name(p.blend)) + " on '" +
                            describe_source(p.source) + "'";
            return false;
        }
        if (p.post_protected || source_is_metadata_light(p.source))
            continue;
        if (p.blend != OBS_BLEND_NORMAL) {
            const bool has_mask_override = p.policy.receive >= 0 || p.policy.produce_effects != 1 ||
                                           p.policy.receive_effects != 1 || p.policy.receive_spotlight != 1 ||
                                           p.policy.receive_rays != 1 || p.policy.reactive_override >= 0;
            if (p.protection != SourceProtection::None) {
                reject_reason = "interior Excluded or Spill item '" + describe_source(p.source) +
                                "' cannot use blend mode " + blend_mode_name(p.blend);
                return false;
            }
            if (p.is_subject) {
                reject_reason = "Subject item '" + describe_source(p.source) + "' cannot use blend mode " +
                                blend_mode_name(p.blend);
                return false;
            }
            if (has_mask_override) {
                reject_reason = "blended item '" + describe_source(p.source) + "' (blend " +
                                blend_mode_name(p.blend) + ") cannot use Source Controls mask overrides";
                return false;
            }
            if (interior_excluded_below) {
                reject_reason = "blended item '" + describe_source(p.source) + "' (blend " +
                                blend_mode_name(p.blend) + ") sits above an interior Excluded or Spill item";
                return false;
            }
            if (p.blend == OBS_BLEND_SUBTRACT) {
                has_subtract_blend = true;
                if (non_zero_mask_below || has_interior_exclusions || has_reactive_overrides || has_spotlight_overrides) {
                    reject_reason = "Subtract blend mode on '" + describe_source(p.source) +
                                    "' cannot compose over active subject or coverage masks";
                    return false;
                }
            }
            p.passive_blend = true;
            has_passive_blend = true;
        }
        if (!p.is_atmosphere && p.protection != SourceProtection::None)
            interior_excluded_below = true;
        const bool mask_item = p.is_subject || p.protection != SourceProtection::None ||
                               p.policy.produce_effects != 1 || p.policy.receive_effects != 1 ||
                               p.policy.receive_spotlight != 1 || p.policy.receive_rays != 1 ||
                               p.policy.reactive_override >= 0;
        non_zero_mask_below |= mask_item;
    }

    std::unordered_map<obs_source_t *, const ScenePlanEntry *> seen;
    for (const auto &p : entries) {
        if (p.hiding)
            continue;
        auto [it, inserted] = seen.emplace(p.source, &p);
        if (!inserted) {
            const auto *first = it->second;
            const bool blended_pair = first->blend != OBS_BLEND_NORMAL || p.blend != OBS_BLEND_NORMAL;
            if (first->post_protected != p.post_protected || first->passive_blend != p.passive_blend ||
                (blended_pair && first->blend != p.blend)) {
                reject_reason = "repeated source '" + describe_source(p.source) +
                                "' has conflicting roles or blend modes";
                return false;
            }
            continue;
        }
        for (auto &item : layout_items) {
            if (item.source == p.source) {
                item.post_protected[side] = p.post_protected;
                item.passive_blend[side] = p.passive_blend;
                break;
            }
        }
    }

    has_any_mask |=
        non_zero_mask_below || has_interior_exclusions || has_reactive_overrides || has_spotlight_overrides;
    return true;
}

void build_scene_order_ranks(obs_scene_t *scene, const std::vector<Item> &items, int side, std::vector<size_t> &out) {
    struct RankCtx {
        const std::vector<Item> *items;
        int side;
        std::vector<size_t> *out;
        std::vector<bool> seen;
    } ctx{&items, side, &out, std::vector<bool>(items.size(), false)};
    obs_scene_enum_items(
        scene,
        [](obs_scene_t *, obs_sceneitem_t *item, void *data) {
            auto *c = static_cast<RankCtx *>(data);
            auto *src = obs_sceneitem_get_source(item);
            for (size_t i = 0; i < c->items->size(); ++i) {
                if (!c->seen[i] && (*c->items)[i].source == src && (*c->items)[i].item[c->side] == item) {
                    c->seen[i] = true;
                    c->out->push_back(i);
                    break;
                }
            }
            return true;
        },
        &ctx);
}

void build_treatment_order(const Layout &layout, obs_scene_t *a, obs_scene_t *b, bool blended,
                           std::vector<const Item *> (&order)[2]) {
    if (!blended) {
        for (int side = 0; side < 2; ++side)
            for (const auto &entry : layout.items)
                order[side].push_back(&entry);
        return;
    }

    std::vector<size_t> scene_ranks[2];
    build_scene_order_ranks(a, layout.items, 0, scene_ranks[0]);
    build_scene_order_ranks(b, layout.items, 1, scene_ranks[1]);

    for (int side = 0; side < 2; ++side) {
        const auto &items = layout.items;
        std::vector<bool> eff_post(items.size(), false), eff_passive(items.size(), false);
        for (size_t i = 0; i < items.size(); ++i) {
            const auto &entry = items[i];
            if (entry.item[side]) {
                eff_post[i] = entry.post_protected[side];
                eff_passive[i] = entry.passive_blend[side];
            } else {
                const int partner = layout.group_partner[i];
                const Item &source_entry = partner >= 0 ? items[size_t(partner)] : entry;
                const int source_side = partner >= 0 ? side : (1 - side);
                eff_post[i] = source_entry.post_protected[source_side];
                eff_passive[i] = source_entry.passive_blend[source_side];
            }
        }

        const int other = 1 - side;
        std::vector<bool> added(items.size(), false);
        auto append_index = [&](size_t idx) {
            if (!added[idx]) {
                added[idx] = true;
                order[side].push_back(&items[idx]);
            }
        };

        // Tier 1: passive non-Normal blended items sit below exclusions on this endpoint.
        for (size_t idx : scene_ranks[side])
            if (!eff_post[idx] && eff_passive[idx])
                append_index(idx);
        for (size_t idx : scene_ranks[other])
            if (!eff_post[idx] && eff_passive[idx])
                append_index(idx);

        // Tier 2: non-post_protected items (non-native in other scene order, then native in this scene order).
        for (size_t idx : scene_ranks[other])
            if (!items[idx].item[side] && !eff_post[idx] && !eff_passive[idx])
                append_index(idx);
        for (size_t idx : scene_ranks[side])
            if (!eff_post[idx] && !eff_passive[idx])
                append_index(idx);

        // Tier 3: contiguous top-of-scene Excluded overlays.
        for (size_t idx : scene_ranks[side])
            if (eff_post[idx])
                append_index(idx);
        for (size_t idx : scene_ranks[other])
            if (eff_post[idx])
                append_index(idx);

        for (size_t i = 0; i < items.size(); ++i)
            append_index(i);
    }
}
} // namespace

Layout::~Layout() {
    for (const auto &entry : items)
        for (auto *item : entry.item)
            obs_sceneitem_release(item);
}

bool collect_layout(Layout &layout, obs_scene_t *a, obs_scene_t *b, obs_data_t *const configs[2], bool camera) {
    Collect first{}, second{};
    first.items = second.items = &layout.items;
    first.side = 0;
    second.side = 1;
    first.config = configs[0];
    second.config = configs[1];
    first.camera_active = second.camera_active = camera;
    obs_scene_enum_items(a, collect, &first);
    obs_scene_enum_items(b, collect, &second);
    layout.camera_intermediate = first.camera_intermediate || second.camera_intermediate;
    layout.has_groups = first.has_group_inputs || second.has_group_inputs;
    layout.override_child_transition = first.override_child_transition || second.override_child_transition;
    if (!first.reject_reason.empty())
        layout.reject_reason = first.reject_reason;
    else if (!second.reject_reason.empty())
        layout.reject_reason = second.reject_reason;
    if (!first.valid || !second.valid)
        return false;

    layout.group_partner = match_duplicated_groups(layout.items);
    const bool any_blended = first.has_blended_items || second.has_blended_items;
    bool any_post_protected = false;
    if (!camera) {
        bool masks_a = false, masks_b = false;
        bool subtract_a = false, subtract_b = false;
        bool excl_a = false, excl_b = false;
        bool passive_a = false, passive_b = false;
        bool post_a = false, post_b = false;
        std::string plan_reason;
        if (!validate_scene_frame_plan(a, 0, configs[0], layout.items, masks_a, subtract_a, excl_a, passive_a,
                                       post_a, plan_reason) ||
            !validate_scene_frame_plan(b, 1, configs[1], layout.items, masks_b, subtract_b, excl_b, passive_b,
                                       post_b, plan_reason)) {
            layout.reject_reason = plan_reason;
            return false;
        }
        any_post_protected = post_a || post_b;
        if ((passive_a && excl_b) || (passive_b && excl_a)) {
            layout.reject_reason =
                "passive blended item conflicts with interior Excluded or Spill items in the other Move scene";
            return false;
        }
        if ((subtract_a || subtract_b) && (masks_a || masks_b)) {
            layout.reject_reason = "Subtract blend mode cannot compose over active subject or coverage masks";
            return false;
        }
        for (const auto &entry : layout.items) {
            if (entry.item[0] && entry.item[1]) {
                const auto b0 = obs_sceneitem_get_blending_mode(entry.item[0]);
                const auto b1 = obs_sceneitem_get_blending_mode(entry.item[1]);
                if (!(entry.post_protected[0] && entry.post_protected[1]) && b0 != b1) {
                    layout.reject_reason = "source '" + describe_source(entry.source) +
                                           "' changes blend mode across Move scenes (" +
                                           blend_mode_name(b0) + " -> " + blend_mode_name(b1) + ")";
                    return false;
                }
            }
        }
    }

    build_treatment_order(layout, a, b, !camera && (any_blended || any_post_protected), layout.order);
    return true;
}
} // namespace glowbox::move
