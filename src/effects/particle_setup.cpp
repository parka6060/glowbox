#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#else
#include <dlfcn.h>
#endif

#include "effects/particle_setup.hpp"
#include <algorithm>
#include <obs.hpp>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

namespace glowbox {
namespace {
constexpr char compositor_id[] = "glowbox_compositor_filter";
constexpr char scene_key[] = "particle_setup_scene";
constexpr char scene_status_key[] = "particle_setup_status";

enum class Placement { Missing, Hidden, Visible };

std::string escape_label(const char *name) {
    // OBS info labels auto-detect rich text. Scene and filter names must stay plain text.
    std::string text;
    for (const char *cursor = name; cursor && *cursor; ++cursor) {
        switch (*cursor) {
        case '<': text += "&lt;"; break;
        case '>': text += "&gt;"; break;
        case '&': text += "&amp;"; break;
        case '\r':
        case '\n': text += ' '; break;
        default: text += *cursor; break;
        }
    }
    return text;
}

Placement find_placement(obs_scene_t *scene, obs_source_t *source) {
    struct Search {
        obs_source_t *source;
        Placement placement = Placement::Missing;
    } search{source};
    obs_scene_enum_items(scene, [](obs_scene_t *, obs_sceneitem_t *item, void *data) {
        auto &search = *static_cast<Search *>(data);
        auto *item_source = obs_sceneitem_get_source(item);
        if (obs_source_removed(item_source)) return true;

        Placement placement = Placement::Missing;
        if (item_source == search.source)
            placement = Placement::Visible;
        else if (obs_sceneitem_is_group(item))
            placement = find_placement(obs_sceneitem_group_get_scene(item), search.source);
        if (placement != Placement::Missing && !obs_sceneitem_visible(item))
            placement = Placement::Hidden;
        if (placement > search.placement) search.placement = placement;
        return search.placement != Placement::Visible;
    }, &search);
    return search.placement;
}

struct SceneMatch {
    OBSSourceAutoRelease source;
    Placement placement;
};

std::vector<SceneMatch> containing_scenes(obs_source_t *particle_source) {
    if (!particle_source || obs_source_removed(particle_source)) return {};

    // Snapshot public scenes before traversing their items or filters.
    std::vector<OBSSourceAutoRelease> scenes;
    obs_enum_all_sources([](void *data, obs_source_t *candidate) {
        if (!obs_obj_is_private(candidate) && !obs_source_removed(candidate) && obs_scene_from_source(candidate)) {
            if (auto *scene = obs_source_get_ref(candidate))
                static_cast<std::vector<OBSSourceAutoRelease> *>(data)->emplace_back(scene);
        }
        return true;
    }, &scenes);
    std::vector<SceneMatch> matches;
    for (auto &scene : scenes) {
        const auto placement = find_placement(obs_scene_from_source(scene), particle_source);
        if (placement != Placement::Missing) matches.push_back({std::move(scene), placement});
    }
    std::sort(matches.begin(), matches.end(), [](const SceneMatch &a, const SceneMatch &b) {
        return std::strcmp(obs_source_get_name(a.source), obs_source_get_name(b.source)) < 0;
    });
    return matches;
}

struct SceneFilters {
    OBSSourceAutoRelease compositor;
    bool has_compositor = false;
    bool has_enabled_video = false;
};

SceneFilters scene_filters(obs_source_t *scene) {
    SceneFilters filters;
    obs_source_enum_filters(scene, [](obs_source_t *, obs_source_t *filter, void *data) {
        auto &filters = *static_cast<SceneFilters *>(data);
        const bool is_compositor = !std::strcmp(obs_source_get_unversioned_id(filter), compositor_id);
        filters.has_compositor |= is_compositor;
        if (filters.has_enabled_video || !obs_source_enabled(filter) ||
            !(obs_source_get_output_flags(filter) & OBS_SOURCE_VIDEO)) return;
        filters.has_enabled_video = true;
        if (is_compositor) filters.compositor = obs_source_get_ref(filter);
    }, &filters);
    return filters;
}

bool scene_has_canvas_size(obs_source_t *scene) {
    obs_video_info video{};
    return !obs_get_video_info(&video) ||
        (obs_source_get_base_width(scene) == video.base_width && obs_source_get_base_height(scene) == video.base_height);
}

bool scene_is_sdr(obs_source_t *scene) {
    const gs_color_space preferred[] = {GS_CS_SRGB};
    return obs_source_get_color_space(scene, 1, preferred) == GS_CS_SRGB;
}

using OpenSceneFilters = void (*)(obs_source_t *);

OpenSceneFilters frontend_open_scene_filters() {
    // The standalone OBS tests and libobs hosts can use setup without loading the frontend.
#ifdef _WIN32
    const auto module = GetModuleHandleW(L"obs-frontend-api.dll");
    const auto symbol = module ? GetProcAddress(module, "obs_frontend_open_source_filters") : nullptr;
#else
    const auto symbol = dlsym(RTLD_DEFAULT, "obs_frontend_open_source_filters");
#endif
    OpenSceneFilters open = nullptr;
    static_assert(sizeof(open) == sizeof(symbol));
    std::memcpy(&open, &symbol, sizeof(open));
    return open;
}

struct SetupPanel {
    OBSSourceAutoRelease particle_source;
    obs_properties_t *properties;
    OpenSceneFilters open_filters;
    std::string scene_choice;
    std::string shown_scene;
    bool add_above_filters = false;
};

void set_status(SetupPanel &panel, const char *key, const std::string &status,
                const char *scene_name = nullptr) {
    const std::string label = scene_name ?
        "<html><b>" + escape_label(scene_name) + "</b><br>" + status + "</html>" : status;
    obs_property_set_description(obs_properties_get(panel.properties, key), label.c_str());
}

obs_property_t *show(SetupPanel &panel, const char *key, bool visible = true) {
    auto *property = obs_properties_get(panel.properties, key);
    obs_property_set_visible(property, visible);
    return property;
}

const SceneMatch *chosen_scene(const SetupPanel &panel, const std::vector<SceneMatch> &matches) {
    if (matches.size() == 1) return &matches.front();
    for (const auto &match : matches)
        if (panel.scene_choice == obs_source_get_uuid(match.source)) return &match;
    return nullptr;
}

void update_setup_controls(SetupPanel &panel) {
    auto matches = containing_scenes(panel.particle_source);
    show(panel, "scene_connection");
    show(panel, scene_status_key);
    auto *scene_list = show(panel, scene_key, matches.size() > 1);
    obs_property_list_clear(scene_list);
    obs_property_list_add_string(scene_list, "Choose a scene", "");
    for (const auto &match : matches)
        obs_property_list_add_string(scene_list, obs_source_get_name(match.source), obs_source_get_uuid(match.source));

    auto *add = show(panel, "particle_setup_add_compositor", false);
    show(panel, "particle_setup_open_filters", false);
    show(panel, "particle_setup_check", true);

    const auto *match = chosen_scene(panel, matches);
    panel.shown_scene = match ? obs_source_get_uuid(match->source) : "";
    panel.add_above_filters = false;
    if (!match) {
        set_status(panel, scene_status_key, matches.empty() ? "Add this particle source to a scene, then check again."
                                                            : "This source is shared. Choose a scene to set up.");
        show(panel, "particle_setup_check", matches.empty());
        return;
    }

    auto *scene_source = match->source.Get();
    const char *name = obs_source_get_name(scene_source);
    const auto filters = scene_filters(scene_source);
    if (match->placement == Placement::Hidden) {
        set_status(panel, scene_status_key, "Show this particle source in Sources, including any groups above it.", name);
        return;
    }
    if (!scene_is_sdr(scene_source)) {
        set_status(panel, scene_status_key, "Glowbox needs an SDR scene.", name);
        return;
    }
    if (!scene_has_canvas_size(scene_source)) {
        set_status(panel, scene_status_key, "Particle setup needs a scene matching the OBS canvas size.", name);
        return;
    }
    if (!filters.has_compositor) {
        set_status(panel, scene_status_key, "Glowbox Compositor is required to display particles.", name);
        panel.add_above_filters = filters.has_enabled_video;
        obs_property_set_description(add, panel.add_above_filters ? "Add Glowbox Compositor Above Other Filters"
                                                                 : "Add Glowbox Compositor");
        show(panel, "particle_setup_add_compositor");
        show(panel, "particle_setup_check", false);
        return;
    }

    if (!filters.compositor) {
        set_status(panel, scene_status_key, "In this scene's Filters, enable Glowbox Compositor and move it above other enabled video filters.", name);
        show(panel, "particle_setup_open_filters", panel.open_filters != nullptr);
        return;
    }
    if (!obs_obj_get_data(filters.compositor.Get())) {
        set_status(panel, scene_status_key, "Glowbox Compositor could not start. Check this scene's Filters.", name);
        show(panel, "particle_setup_open_filters", panel.open_filters != nullptr);
        return;
    }

    show(panel, "scene_connection", matches.size() > 1);
    show(panel, scene_status_key, false);
    show(panel, "particle_setup_check", false);
}

std::string compositor_name(obs_source_t *scene) {
    const char *display_name = obs_source_get_display_name(compositor_id);
    const std::string base = display_name ? display_name : "Glowbox Compositor";
    std::string name = base;
    for (unsigned occurrence = 2;; ++occurrence) {
        OBSSourceAutoRelease existing = obs_source_get_filter_by_name(scene, name.c_str());
        if (!existing) return name;
        name = base + " " + std::to_string(occurrence);
    }
}

bool add_compositor(obs_source_t *scene, bool may_add_above_filters) {
    const auto filters = scene_filters(scene);
    if (filters.has_compositor || (filters.has_enabled_video && !may_add_above_filters)) return false;

    // Connecting particles does not apply a look to the rest of the scene.
    OBSDataAutoRelease settings = obs_data_create();
    obs_data_set_int(settings, "screen_mode", 0);
    obs_data_set_double(settings, "subject_exposure", 0);
    OBSSourceAutoRelease compositor = obs_source_create(compositor_id, compositor_name(scene).c_str(), settings, nullptr);
    if (!compositor || !obs_obj_get_data(compositor.Get())) return false;

    obs_source_filter_add(scene, compositor);
    if (obs_filter_get_parent(compositor) != scene) return false;
    if (filters.has_enabled_video)
        obs_source_filter_set_order(scene, compositor, OBS_ORDER_MOVE_TOP);
    return true;
}

bool setup_button_clicked(obs_properties_t *, obs_property_t *button, void *data) {
    auto &panel = *static_cast<SetupPanel *>(data);
    const std::string_view action = obs_property_name(button);
    if (action == "particle_setup_check") {
        update_setup_controls(panel);
        return true;
    }

    const auto matches = containing_scenes(panel.particle_source);
    const auto *match = chosen_scene(panel, matches);
    if (!match || panel.shown_scene != obs_source_get_uuid(match->source)) {
        update_setup_controls(panel);
        return true;
    }

    if (action == "particle_setup_open_filters") {
        if (panel.open_filters) panel.open_filters(match->source);
        return false;
    }
    bool add_failed = false;
    if (match->placement == Placement::Visible && scene_is_sdr(match->source) && scene_has_canvas_size(match->source) &&
        action == "particle_setup_add_compositor") {
        const auto filters = scene_filters(match->source);
        if (!filters.has_compositor && (!filters.has_enabled_video || panel.add_above_filters))
            add_failed = !add_compositor(match->source, panel.add_above_filters);
    }

    update_setup_controls(panel);
    if (add_failed)
        set_status(panel, scene_status_key, "Glowbox Compositor could not be added. Try again or open this scene's Filters.",
                   obs_source_get_name(match->source));
    if (add_failed && panel.open_filters)
        show(panel, "particle_setup_open_filters");
    return true;
}

bool setup_choice_changed(void *data, obs_properties_t *, obs_property_t *property, obs_data_t *settings) {
    auto &panel = *static_cast<SetupPanel *>(data);
    if (std::strcmp(obs_property_name(property), scene_key) != 0) return false;
    const std::string scene = obs_data_get_string(settings, scene_key);
    if (panel.scene_choice == scene) return false;
    panel.scene_choice = scene;
    update_setup_controls(panel);
    return true;
}
} // namespace

void add_particle_scene_setup(obs_properties_t *properties, obs_source_t *source) {
    if (!source) return;
    auto *connection = obs_property_group_content(obs_properties_get(properties, "scene_connection"));
    if (!connection) return;

    auto *panel = new SetupPanel{OBSSourceAutoRelease(obs_source_get_ref(source)), properties,
                                 frontend_open_scene_filters(), {}, {}, false};
    obs_properties_set_param(connection, panel, [](void *data) { delete static_cast<SetupPanel *>(data); });
    obs_properties_add_text(connection, scene_status_key, "", OBS_TEXT_INFO);
    auto *scenes = obs_properties_add_list(connection, scene_key, "Scene", OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_STRING);
    obs_property_set_long_description(scenes, "Choose which scene to check. Particle edits apply everywhere this source is used.");
    obs_property_set_modified_callback2(scenes, setup_choice_changed, panel);
    obs_properties_add_button2(connection, "particle_setup_add_compositor", "Add Glowbox Compositor", setup_button_clicked, panel);
    obs_properties_add_button2(connection, "particle_setup_open_filters", "Open Scene Filters", setup_button_clicked, panel);
    obs_properties_add_button2(connection, "particle_setup_check", "Check Scene Setup", setup_button_clicked, panel);

    OBSDataAutoRelease settings = obs_source_get_settings(source);
    panel->scene_choice = obs_data_get_string(settings, scene_key);
    update_setup_controls(*panel);
}
} // namespace glowbox
