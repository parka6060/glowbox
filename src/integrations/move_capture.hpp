#pragma once

#include <obs-module.h>

namespace glowbox::move {
struct Bridge;
struct TransitionEndpoint;
inline constexpr const char *tag_id = "glowbox_move_capture";
void register_capture();
bool capture_owned(obs_source_t *filter);
bool attach_capture(Bridge *b, obs_source_t *source);
void release_captures(Bridge *b);
bool prime_captures(Bridge *b, obs_source_t *parent, uint32_t w, uint32_t h);
bool render_transition_endpoint(Bridge *b, TransitionEndpoint &endpoint, obs_source_t *transition, uint32_t w, uint32_t h);
} // namespace glowbox::move
