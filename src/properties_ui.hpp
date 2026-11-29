#pragma once
#include <obs-module.h>
#include <cstring>
#include "sources/source_reference.hpp"

namespace glowbox {
inline void add_glowbox_footer(obs_properties_t *properties) {
    obs_properties_add_text(properties, "glowbox_links",
        "<a href=\"https://glowbox.eninabox.art/guide.html\">Glowbox guide</a>"
        " &nbsp; "
        "<a href=\"https://buy.stripe.com/4gM14nc66cxJ9N18D61RC02\">Support Glowbox</a>"
        " &nbsp; "
        "<a href=\"https://eninabox.art\">Created by eninabox</a>", OBS_TEXT_INFO);
}
inline bool property_source_available(obs_data_t *settings, const char *key) {
    const char *id = obs_data_get_string(settings, key);
    if (!*id) return false;
    auto *source = acquire_source_reference(id);
    const bool found = source && !obs_source_removed(source);
    obs_source_release(source);
    return found;
}
inline void add_missing_source_choice(obs_property_t *list, obs_data_t *settings, const char *key) {
    const char *id=obs_data_get_string(settings,key);
    if (*id && !property_source_available(settings,key))
        obs_property_list_add_string(list,"Source unavailable (choose another)",id);
}
inline void exposure_units(obs_properties_t *properties, const char *key) {
    auto *p = obs_properties_get(properties, key);
    obs_property_float_set_suffix(p, " stops");
}
}
