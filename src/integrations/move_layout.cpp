#include "move_layout.hpp"
#include "compositor/compositor.hpp"
#include <map>
#include <set>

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
};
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
    // Move skips hidden items and audio-only sources.
    if (!obs_sceneitem_visible(item) || !(obs_source_get_output_flags(source) & OBS_SOURCE_VIDEO))
        return true;
    const bool subject = c->inherited_role
                             ? c->parent_subject
                             : c->config && obs_data_get_bool(c->config, subject_setting_key(item).c_str());
    const bool group = obs_sceneitem_is_group(item);
    c->has_group_inputs = c->has_group_inputs || group;
    if (c->camera_active) {
        obs_source_enum_filters(source, find_override_child_transition, &c->override_child_transition);
        if (c->override_child_transition)
            c->valid = false;
        obs_sceneitem_crop crop{};
        obs_sceneitem_get_crop(item, &crop);
        c->camera_intermediate = c->camera_intermediate || group || crop.left || crop.top || crop.right ||
                                 crop.bottom || obs_sceneitem_get_bounds_type(item) != OBS_BOUNDS_NONE;
        if (obs_sceneitem_get_scale_filter(item) != OBS_SCALE_DISABLE ||
            obs_sceneitem_get_blending_method(item) != OBS_BLEND_METHOD_DEFAULT ||
            (obs_source_is_scene(source) && !group))
            c->valid = false;
        if (group) {
            Collect nested = *c;
            nested.inherited_role = true;
            nested.parent_subject = subject;
            obs_scene_enum_items(obs_sceneitem_group_get_scene(item), collect, &nested);
            c->valid = c->valid && nested.valid;
            c->override_child_transition = c->override_child_transition || nested.override_child_transition;
        }
    }
    const auto blend = obs_sceneitem_get_blending_mode(item);
    c->has_blended_items |= blend != OBS_BLEND_NORMAL;
    if (blend != OBS_BLEND_NORMAL &&
        (c->camera_active || (blend != OBS_BLEND_SCREEN && blend != OBS_BLEND_ADDITIVE && blend != OBS_BLEND_MULTIPLY)))
        c->valid = false;
    for (auto &entry : *c->items)
        if (entry.source == source) {
            if (entry.item[c->side]) {
                // Move handles each placement, but one source cannot have conflicting subject roles.
                if (subject != entry.subject[c->side])
                    c->valid = false;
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
std::string blend_source_key(obs_sceneitem_t *item) {
    auto *source = obs_sceneitem_get_source(item);
    if (!obs_sceneitem_is_group(item))
        return obs_source_get_uuid(source);
    std::vector<std::string> children;
    obs_scene_enum_items(obs_sceneitem_group_get_scene(item), [](obs_scene_t *, obs_sceneitem_t *child, void *data) {
        if (obs_sceneitem_visible(child))
            static_cast<std::vector<std::string> *>(data)->push_back(blend_source_key(child));
        return true;
    }, &children);
    std::sort(children.begin(), children.end());
    std::string key = "[";
    for (const auto &child : children)
        key += child + "/";
    return key + "]";
}
struct BlendPlacement {
    obs_source_t *source;
    std::string key;
    std::pair<obs_blending_type, obs_blending_method> blend;
};
using BlendLayout = std::vector<BlendPlacement>;

BlendLayout collect_blend_layout(obs_scene_t *scene) {
    BlendLayout placements;
    obs_scene_enum_items(scene, [](obs_scene_t *, obs_sceneitem_t *item, void *data) {
        auto *source = obs_sceneitem_get_source(item);
        if (obs_sceneitem_visible(item) && (obs_source_get_output_flags(source) & OBS_SOURCE_VIDEO))
            static_cast<BlendLayout *>(data)->push_back({source, blend_source_key(item),
                {obs_sceneitem_get_blending_mode(item), obs_sceneitem_get_blending_method(item)}});
        return true;
    }, &placements);
    return placements;
}

bool blend_layouts_compatible(const BlendLayout (&layouts)[2]) {
    if (layouts[0].size() != layouts[1].size())
        return false;
    using BlendsBySource = std::map<std::string, std::pair<obs_blending_type, obs_blending_method>>;
    BlendsBySource source_blends[2], background_blends[2];
    bool has_repeated_sources = false;
    for (int side = 0; side < 2; ++side) {
        std::map<std::string, obs_source_t *> sources;
        BlendsBySource treatment_background_blends;
        for (const auto &placement : layouts[side]) {
            const auto inserted = sources.emplace(placement.key, placement.source);
            if (!inserted.second) {
                has_repeated_sources = true;
                if (inserted.first->second != placement.source || source_blends[side].at(placement.key) != placement.blend)
                    return false;
            }
            source_blends[side][placement.key] = placement.blend;
            if (placement.blend.first != OBS_BLEND_NORMAL) {
                background_blends[side] = source_blends[side];
                if (inserted.second)
                    treatment_background_blends = background_blends[side];
            }
        }
        // Combining repeated sources must keep the same sources beneath the last blend.
        if (treatment_background_blends != background_blends[side])
            return false;
    }
    // One capture hook serves all placements of a source, so their order must match.
    if (has_repeated_sources) {
        for (size_t i = 0; i < layouts[0].size(); ++i) {
            if (layouts[0][i].key != layouts[1][i].key)
                return false;
        }
    }
    return source_blends[0] == source_blends[1] && background_blends[0] == background_blends[1];
}

bool build_treatment_order(const std::vector<Item> &items, obs_scene_t *a, obs_scene_t *b, bool blended,
                     std::vector<const Item *> (&order)[2]) {
    BlendLayout layouts[2];
    if (blended) {
        layouts[0] = collect_blend_layout(a);
        layouts[1] = collect_blend_layout(b);
        if (!blend_layouts_compatible(layouts))
            return false;
    }
    for (int side = 0; side < 2; ++side) {
        if (!blended) {
            for (const auto &entry : items)
                order[side].push_back(&entry);
            continue;
        }
        std::set<const Item *> added;
        const auto add_treatment = [&](const Item &entry) {
            const bool first_placement = added.insert(&entry).second;
            if (first_placement)
                order[side].push_back(&entry);
        };
        for (const auto &placement : layouts[side]) {
            for (const auto &entry : items) {
                auto *other = entry.item[1 - side];
                const bool matching_group = !entry.item[side] && other && obs_sceneitem_is_group(other) &&
                                            placement.key == blend_source_key(other);
                if (entry.source == placement.source || matching_group)
                    add_treatment(entry);
            }
        }
        for (const auto &entry : items)
            add_treatment(entry);
    }
    return true;
}
} // namespace

Layout::~Layout() {
    for (const auto &entry : items)
        for (auto *item : entry.item)
            obs_sceneitem_release(item);
}

bool collect_layout(Layout &layout, obs_scene_t *a, obs_scene_t *b, obs_data_t *const configs[2], bool camera) {
    Collect first{&layout.items, 0, configs[0]}, second{&layout.items, 1, configs[1]};
    first.camera_active = second.camera_active = camera;
    obs_scene_enum_items(a, collect, &first);
    obs_scene_enum_items(b, collect, &second);
    layout.camera_intermediate = first.camera_intermediate || second.camera_intermediate;
    layout.has_groups = first.has_group_inputs || second.has_group_inputs;
    layout.override_child_transition = first.override_child_transition || second.override_child_transition;
    return first.valid && second.valid &&
           build_treatment_order(layout.items, a, b, first.has_blended_items || second.has_blended_items, layout.order);
}
} // namespace glowbox::move
