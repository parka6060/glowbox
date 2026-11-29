#pragma once
#include <obs.h>
#include <cstring>

namespace glowbox {
// The caller releases the acquired source. Unresolved selections remain saved.
inline obs_source_t *acquire_source_reference(const char *id) {
    return std::strncmp(id, "uuid:", 5) == 0 ? obs_get_source_by_uuid(id + 5) : obs_get_source_by_name(id);
}
inline bool source_matches_reference(obs_source_t *source, const char *id) {
    return std::strncmp(id, "uuid:", 5) == 0 ? std::strcmp(id + 5, obs_source_get_uuid(source)) == 0
                                             : std::strcmp(id, obs_source_get_name(source)) == 0;
}
inline bool source_has_reference_image(obs_source_t *source) {
    const char *id = obs_source_get_unversioned_id(source);
    return std::strcmp(id, "glowbox_light_source") != 0 && std::strcmp(id, "glowbox_atmosphere") != 0;
}
// Resolve the preceding video filter actually supplying frames to this filter,
// skipping disabled or non-video filters above it. Do not call while holding
// parent's filter_mutex, such as inside an obs_source_enum_filters callback.
inline obs_source_t *effective_filter_target(obs_source_t *filter) {
    if (!filter) return nullptr;
    auto *parent = obs_filter_get_parent(filter);
    auto *raw_target = obs_filter_get_target(filter);
    if (!parent || !raw_target || raw_target == parent) return raw_target;
    struct Search {
        obs_source_t *filter;
        obs_source_t *active_prior;
        bool reached = false;
    } search{filter, parent};
    obs_source_enum_filters(parent, [](obs_source_t *, obs_source_t *candidate, void *data) {
        auto &search = *static_cast<Search *>(data);
        if (search.reached) return;
        if (candidate == search.filter) {
            search.reached = true;
            return;
        }
        if (obs_source_enabled(candidate) && (obs_source_get_output_flags(candidate) & OBS_SOURCE_VIDEO) != 0)
            search.active_prior = candidate;
    }, &search);
    return search.reached ? search.active_prior : raw_target;
}
inline bool source_reference_is_safe(obs_source_t *source, obs_source_t *filter) {
    if (!source || obs_source_removed(source) || !source_has_reference_image(source)) return false;
    struct ReferenceCheck {
        obs_source_t *filter, *parent, *raw_target, *effective_target;
        bool recursive = false;
        bool contains(obs_source_t *candidate) const {
            return candidate == filter || candidate == parent || candidate == raw_target ||
                   candidate == effective_target;
        }
    } check{filter, filter ? obs_filter_get_parent(filter) : nullptr,
            filter ? obs_filter_get_target(filter) : nullptr, effective_filter_target(filter)};
    if (check.contains(source)) return false;
    obs_source_enum_full_tree(source, [](obs_source_t *, obs_source_t *child, void *data) {
        auto &check = *static_cast<ReferenceCheck *>(data);
        check.recursive |= check.contains(child);
    }, &check);
    return !check.recursive;
}
} // namespace glowbox
