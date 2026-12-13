#pragma once
#include <obs.h>
#include <graphics/vec4.h>
#include <algorithm>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace glowbox {
enum class SourceProtection { None, Protected, Spill };
struct SourcePolicy {
    // receive: negative = normal, zero = protected, positive = spill amount.
    float receive = -1, color_match = 0, reactive = 0;
    float exposure = 1, saturation = 1;
    float produce_effects = 1, receive_effects = 1, receive_spotlight = 1, receive_rays = 1;
    float match_override = -1, reactive_override = -1;
    vec4 tint = {1, 1, 1, 1};
};
inline bool has_color_adjustment(const SourcePolicy &policy) {
    return policy.exposure != 1 || policy.saturation != 1 || policy.tint.x != 1 || policy.tint.y != 1 ||
           policy.tint.z != 1;
}
inline bool has_source_treatment(const SourcePolicy &policy) {
    return policy.color_match > 0 || policy.reactive > 0 || policy.match_override >= 0 ||
           policy.reactive_override >= 0 || has_color_adjustment(policy);
}
inline SourceProtection source_protection(const SourcePolicy &policy) {
    return policy.receive < 0    ? SourceProtection::None
           : policy.receive == 0 ? SourceProtection::Protected
                                 : SourceProtection::Spill;
}
inline bool sceneitem_visible_or_hiding(obs_sceneitem_t *item) {
    if (!item)
        return false;
    if (obs_sceneitem_visible(item))
        return true;
    auto *hide = obs_sceneitem_get_transition(item, false);
    if (!hide)
        return false;
    auto *from = obs_transition_get_source(hide, OBS_TRANSITION_SOURCE_A);
    auto *destination = obs_transition_get_active_source(hide);
    const bool hiding = from && from != destination;
    obs_source_release(from);
    obs_source_release(destination);
    return hiding;
}
inline SourcePolicy compose_atmosphere_policy(SourcePolicy child, const SourcePolicy &parent) {
    if (source_protection(parent) != SourceProtection::None) {
        auto policy = parent;
        // Protection changes scene treatment, never the emitter's existence or its authored Cast Light.
        policy.produce_effects = policy.receive_effects = policy.receive_spotlight = policy.receive_rays = 0;
        policy.match_override = policy.color_match;
        policy.reactive_override = policy.reactive;
        return policy;
    }
    if (source_protection(child) != SourceProtection::None) {
        child.produce_effects = child.receive_effects = child.receive_spotlight = child.receive_rays = 0;
        child.match_override = child.color_match;
        child.reactive_override = child.reactive;
        return child;
    }
    child.produce_effects = std::min(child.produce_effects, parent.produce_effects);
    child.receive_effects = std::min(child.receive_effects, parent.receive_effects);
    child.receive_spotlight = std::min(child.receive_spotlight, parent.receive_spotlight);
    child.receive_rays = std::min(child.receive_rays, parent.receive_rays);
    if (child.match_override < 0)
        child.match_override = parent.match_override;
    if (child.reactive_override < 0)
        child.reactive_override = parent.reactive_override;
    return child;
}
SourceProtection source_protection(obs_source_t *source);
bool source_has_controls(obs_source_t *source);
bool source_is_metadata_light(obs_source_t *source);
struct SceneFeatures {
    bool exclusions = false, screen = false, reactive = false, reactive_overrides = false;
    bool light = false, rays = false, treatment = false;
    std::vector<std::pair<std::string, std::string>> group_child_controls;
};
using PolicyOverrides = std::unordered_map<obs_source_t *, SourcePolicy>;
SceneFeatures scene_features(obs_scene_t *scene, const PolicyOverrides *overrides = nullptr);
SourcePolicy source_policy(obs_source_t *source);
bool scene_has_source_treatment(obs_scene_t *scene);
bool scene_has_source_reactive(obs_scene_t *scene);
} // namespace glowbox
