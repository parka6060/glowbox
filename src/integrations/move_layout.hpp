#pragma once

#include <obs-module.h>
#include <vector>

namespace glowbox::move {
struct Item {
    obs_source_t *source; // kept alive by the endpoint items
    obs_sceneitem_t *item[2] = {};
    bool subject[2]{};
};

struct Layout {
    Layout() = default;
    Layout(const Layout &) = delete;
    Layout &operator=(const Layout &) = delete;
    ~Layout();

    std::vector<Item> items; // owns the scene-item refs
    std::vector<const Item *> order[2]; // points into items, keep those entries stable
    bool camera_intermediate = false, has_groups = false, override_child_transition = false;
};
bool collect_layout(Layout &layout, obs_scene_t *a, obs_scene_t *b, obs_data_t *const configs[2], bool camera);
} // namespace glowbox::move
