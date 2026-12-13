#include "effects/atmosphere_internal.hpp"
#include "compositor/native_renderer.hpp"
#include <filesystem>
#include <fstream>
#include <util/platform.h>

namespace glowbox {
using namespace atmosphere_detail;

namespace {
bool prepare_custom_atlases(Atmosphere &atmosphere) {
    for (auto &entry : atmosphere.custom_atlases) entry.used = false;
    for (auto &placement : atmosphere.placements) {
        const auto &s = placement.settings;
        placement.custom_atlas_texture = nullptr;
        placement.custom_symbol_texture = nullptr;
        if (placement.opacity <= 0 || s.opacity <= 0 || !s.count ||
            !uses_custom_artwork(s) ||
            !placement.custom_atlas || !placement.custom_atlas->valid())
            continue;
        auto found = std::find_if(atmosphere.custom_atlases.begin(), atmosphere.custom_atlases.end(),
                                  [&](const auto &entry) {
                                      return entry.source_uuid == placement.source_uuid &&
                                             (!entry.used || entry.revision == placement.custom_atlas->revision);
                                  });
        if (found == atmosphere.custom_atlases.end()) {
            atmosphere.custom_atlases.push_back({});
            found = atmosphere.custom_atlases.end() - 1;
            found->source_uuid = placement.source_uuid;
        }
        if (found->revision != placement.custom_atlas->revision || !found->texture) {
            gs_texture_destroy(found->texture);
            gs_texture_destroy(found->symbol_texture);
            found->texture = nullptr;
            found->symbol_texture = nullptr;
            const uint8_t *data = placement.custom_atlas->pixels.data();
            found->texture = gs_texture_create(placement.custom_atlas->width,
                                               placement.custom_atlas->height,
                                               GS_RGBA, 1, &data, 0);
            if (!found->texture) return false;
            if (!placement.custom_atlas->symbol_material_pixels.empty()) {
                const uint8_t *symbol_data = reinterpret_cast<const uint8_t *>(placement.custom_atlas->symbol_material_pixels.data());
                found->symbol_texture = gs_texture_create(custom_symbol_atlas_width,
                    custom_symbol_tile_size * placement.custom_atlas->image_count, GS_RG16F, 1, &symbol_data, 0);
                if (!found->symbol_texture) return false;
            }
            found->revision = placement.custom_atlas->revision;
        }
        found->used = true;
        placement.custom_atlas_texture = found->texture;
        placement.custom_symbol_texture = found->symbol_texture;
    }
    for (auto it = atmosphere.custom_atlases.begin(); it != atmosphere.custom_atlases.end();) {
        if (it->used) { ++it; continue; }
        gs_texture_destroy(it->texture);
        gs_texture_destroy(it->symbol_texture);
        it = atmosphere.custom_atlases.erase(it);
    }
    return true;
}

// Load a prefiltered heart/star atlas once. All calls and destruction hold the graphics context.
bool load_symbol_material(Atmosphere::SymbolMaterial &material, const char *filename) {
    if (material.texture) return true;
    const uint64_t now = os_gettime_ns();
    if (now < material.retry_after_ns) return false;
    char *path = obs_module_file(filename);
    // Keep file ownership inside the plugin's CRT, OBS may use a different Windows runtime.
    std::ifstream file(path ? std::filesystem::u8path(path) : std::filesystem::path{}, std::ios::binary);
    std::vector<uint8_t> pixels(256 * 2048 * 4); // Two binary16 channels per texel.
    const bool valid = file.read(reinterpret_cast<char *>(pixels.data()), pixels.size()) &&
                       file.peek() == std::ifstream::traits_type::eof();
    if (valid) {
        const uint8_t *data = pixels.data();
        material.texture = gs_texture_create(256, 2048, GS_RG16F, 1, &data, 0);
    }
    if (!material.texture) {
        if (!material.retry_after_ns) {
            const char *reason = !path ? "module file path unavailable"
                                 : !file.is_open() ? "file missing or unreadable"
                                 : !valid ? "unexpected file size or format"
                                 : "GPU texture creation failed";
            blog(LOG_WARNING, "[Glowbox] Cannot load %s at '%s' (%s). Retrying every two seconds while in use.",
                 filename, path ? path : "null", reason);
        }
        material.retry_after_ns = now + 2000000000ULL;
        bfree(path);
        return false;
    }
    bfree(path);
    material.retry_after_ns = 0;
    return true;
}

void skip_missing_symbols(Atmosphere &atmosphere) {
    const char *filenames[] = {"hearts-material.rg16f", "stars-material.rg16f"};
    auto &placements = atmosphere.placements;
    placements.erase(std::remove_if(placements.begin(), placements.end(), [&](const auto &placement) {
        const auto &settings = placement.settings;
        if (placement.opacity <= 0 || settings.opacity <= 0 || !settings.count ||
            settings.fleck || settings.symbol_style || !is_symbol_shape(settings.shape)) return false;
        const int index = settings.shape - int(ParticleShape::Heart);
        return !load_symbol_material(atmosphere.symbol_materials[index], filenames[index]);
    }), placements.end());
}

bool prepare_particle_buffers(Compositor *f) {
    auto &a = *f->atmosphere;
    if (!a.particle_indices) {
        auto *indices = static_cast<uint32_t *>(bmalloc(max_particles * 6 * sizeof(uint32_t)));
        const uint32_t corners[] = {0, 1, 2, 2, 1, 3};
        for (unsigned id = 0; id < max_particles; ++id)
            for (unsigned corner = 0; corner < 6; ++corner)
                indices[id * 6 + corner] = id * 4 + corners[corner];
        a.particle_indices = gs_indexbuffer_create(GS_UNSIGNED_LONG, indices, max_particles * 6, 0);
        if (!a.particle_indices) return false;
    }

    for (auto &buffer : a.particle_buffers) buffer.used = false;
    for (auto &placement : a.placements) {
        const uint64_t emitter_id = placement.emitter ? placement.emitter->id : 0;
        auto found = std::find_if(a.particle_buffers.begin(), a.particle_buffers.end(), [&](const auto &entry) {
            return entry.source_uuid == placement.source_uuid && entry.emitter_id == emitter_id &&
                   (!entry.used || entry.revision == placement.motion_revision);
        });
        if (found == a.particle_buffers.end()) {
            a.particle_buffers.push_back({});
            found = a.particle_buffers.end() - 1;
            found->source_uuid = placement.source_uuid;
            found->emitter_id = emitter_id;
        }
        auto &buffer = *found;
        buffer.used = true;
        const unsigned limit = std::min<unsigned>(
            placement.settings.count, std::min<unsigned>(unsigned(placement.particles.size()), max_particles));
        if (limit == 0) {
            buffer.draw_count = 0;
            buffer.upload_limit = 0;
            buffer.revision = placement.motion_revision;
        } else {
            if (!buffer.vertices || limit > buffer.capacity) {
                unsigned capacity = std::max(64u, buffer.capacity);
                while (capacity < limit) capacity = std::min(max_particles, capacity * 2);
                gs_vertexbuffer_destroy(buffer.vertices);
                buffer.vertices = nullptr;
                buffer.revision = 0;
                buffer.capacity = capacity;
                auto *data = gs_vbdata_create();
                data->num = capacity * 4;
                data->points = static_cast<vec3 *>(bzalloc(data->num * sizeof(vec3)));
                const vec2 corners[] = {{-1, -1}, {1, -1}, {-1, 1}, {1, 1}};
                for (unsigned id = 0; id < capacity; ++id)
                    for (unsigned corner = 0; corner < 4; ++corner)
                        vec3_set(&data->points[id * 4 + corner], corners[corner].x, corners[corner].y, 0.f);
                data->num_tex = 4;
                data->tvarray = static_cast<gs_tvertarray *>(bzalloc(4 * sizeof(gs_tvertarray)));
                for (unsigned channel = 0; channel < 4; ++channel) {
                    const unsigned width = channel == 3 ? 2 : 4;
                    data->tvarray[channel].width = width;
                    data->tvarray[channel].array = bzalloc(data->num * width * sizeof(float));
                }
                buffer.vertices = gs_vertexbuffer_create(data, GS_DYNAMIC);
                if (!buffer.vertices) return false;
            }
            if (buffer.revision != placement.motion_revision || buffer.upload_limit != limit) {
                auto *data = gs_vertexbuffer_get_data(buffer.vertices);
                auto *motion = static_cast<vec4 *>(data->tvarray[0].array);
                auto *identity = static_cast<vec4 *>(data->tvarray[1].array);
                auto *state = static_cast<vec4 *>(data->tvarray[2].array);
                // The guide uses the ID even when OpenGL optimizes heat out of its shader.
                auto *id_heat = static_cast<vec2 *>(data->tvarray[3].array);
                const auto &settings = placement.settings;
                unsigned active_count = 0;
                for (unsigned id = 0; id < limit; ++id) {
                    const auto &p = placement.particles[id];
                    if (p.opacity <= 0.f) continue;
                    const float warmth = settings.cool_glow || settings.cool_to_ash || settings.fleck
                        ? particle_heat(p, settings) : 1.f;
                    float glow = p.energy;
                    if (settings.heat_updraft && !settings.cool_glow) glow = 1.f;
                    if (!settings.heat_updraft && settings.cool_glow) glow *= warmth;
                    vec4 material = {p.opacity, glow, p.tint_mix, p.spin_angle};
                    if (settings.shape == 2 && !settings.fleck) {
                        const auto petal = petal_appearance(p, settings.turbulence);
                        // Petals use their own bank and angle in the existing material fields.
                        material.z = petal.bank;
                        material.w = petal.angle;
                    } else if (is_symbol_shape(settings.shape) && !settings.fleck) {
                        material.w = p.knock_spin_angle + (settings.heat_updraft ? p.spin_angle : 0.f);
                    } else if (uses_custom_artwork(settings)) {
                        const float wobble = std::sin(p.spin_angle) *
                            (settings.custom_motion_style == int(CustomMotionStyle::FallDrift) ? .36f : .22f);
                        material.w = (settings.heat_updraft ? p.spin_angle : wobble) + p.knock_spin_angle;
                    }
                    if (p.bounced) material.w += p.bounce_spin_angle;
                    const float vx = p.velocity.x + p.knock_velocity.x;
                    const float vy = p.velocity.y + p.knock_velocity.y;
                    for (unsigned corner = 0; corner < 4; ++corner) {
                        const size_t vertex = size_t(active_count) * 4 + corner;
                        motion[vertex] = {p.position.x, p.position.y, vx, vy};
                        identity[vertex] = {p.start.x, p.start.y, p.grain, p.plane};
                        state[vertex] = material;
                        id_heat[vertex] = {float(id), warmth};
                    }
                    ++active_count;
                }
                if (active_count > 0) {
                    // Corner positions never change, upload only the moving attributes.
                    auto upload = *data;
                    upload.points = nullptr;
                    upload.num_tex = 4;
                    gs_vertexbuffer_flush_direct(buffer.vertices, &upload);
                }
                buffer.draw_count = active_count;
                buffer.upload_limit = limit;
                buffer.revision = placement.motion_revision;
            }
        }
        const unsigned splash_count =
            placement.settings.shape == 4 && placement.settings.rain_splashes > 0.f
                ? std::min<unsigned>(unsigned(placement.splashes.size()), max_particles)
                : 0u;
        placement.splash_count = splash_count;
        placement.splash_vertices = nullptr;
        if (splash_count > 0) {
            if (!buffer.splash_vertices || splash_count > buffer.splash_capacity) {
                unsigned scap = std::max(64u, buffer.splash_capacity);
                while (scap < splash_count) scap = std::min(max_particles, scap * 2);
                gs_vertexbuffer_destroy(buffer.splash_vertices);
                buffer.splash_vertices = nullptr;
                buffer.splash_revision = 0;
                buffer.splash_capacity = scap;
                auto *sdata = gs_vbdata_create();
                sdata->num = scap * 4;
                sdata->points = static_cast<vec3 *>(bzalloc(sdata->num * sizeof(vec3)));
                const vec2 corners[] = {{-1, -1}, {1, -1}, {-1, 1}, {1, 1}};
                for (unsigned id = 0; id < scap; ++id)
                    for (unsigned corner = 0; corner < 4; ++corner)
                        vec3_set(&sdata->points[id * 4 + corner], corners[corner].x, corners[corner].y, 0.f);
                sdata->num_tex = 3;
                sdata->tvarray = static_cast<gs_tvertarray *>(bzalloc(3 * sizeof(gs_tvertarray)));
                for (unsigned channel = 0; channel < 3; ++channel) {
                    sdata->tvarray[channel].width = 4;
                    sdata->tvarray[channel].array = bzalloc(sdata->num * 4 * sizeof(float));
                }
                buffer.splash_vertices = gs_vertexbuffer_create(sdata, GS_DYNAMIC);
                if (!buffer.splash_vertices) return false;
            }
            if (buffer.splash_revision != placement.motion_revision || buffer.splash_count != splash_count) {
                auto *sdata = gs_vertexbuffer_get_data(buffer.splash_vertices);
                auto *origin_age = static_cast<vec4 *>(sdata->tvarray[0].array);
                auto *normal_vel = static_cast<vec4 *>(sdata->tvarray[1].array);
                auto *meta = static_cast<vec4 *>(sdata->tvarray[2].array);
                for (unsigned id = 0; id < splash_count; ++id) {
                    const auto &sp = placement.splashes[id];
                    for (unsigned corner = 0; corner < 4; ++corner) {
                        const size_t vertex = size_t(id) * 4 + corner;
                        origin_age[vertex] = {sp.origin.x, sp.origin.y, sp.age, sp.strength};
                        normal_vel[vertex] = {sp.normal.x, sp.normal.y, sp.velocity.x, sp.velocity.y};
                        meta[vertex] = {sp.id, sp.grain, sp.tint_mix, sp.heat};
                    }
                }
                auto upload = *sdata;
                upload.points = nullptr;
                upload.num_tex = 3;
                gs_vertexbuffer_flush_direct(buffer.splash_vertices, &upload);
                buffer.splash_revision = placement.motion_revision;
                buffer.splash_count = splash_count;
            }
            placement.splash_vertices = buffer.splash_vertices;
        }
        placement.draw_count = buffer.draw_count;
        placement.vertices = buffer.draw_count > 0 ? buffer.vertices : nullptr;
    }
    for (auto it = a.particle_buffers.begin(); it != a.particle_buffers.end();) {
        if (it->used) { ++it; continue; }
        gs_vertexbuffer_destroy(it->vertices);
        gs_vertexbuffer_destroy(it->splash_vertices);
        it = a.particle_buffers.erase(it);
    }
    return true;
}

bool prepare_colour(Compositor *f, gs_texture_t *input) {
    auto *a = f->atmosphere;
    a->colour_ready = false;
    const bool matching = f->color_sample && gs_texrender_get_texture(f->color_sample) &&
        std::any_of(a->placements.begin(), a->placements.end(), [](const auto &p) { return p.color_match > 0; });
    const bool reactive = !f->bounded_reactive && f->reactive_ready &&
        std::any_of(a->placements.begin(), a->placements.end(), [&](const auto &p) {
            return p.reactive_override >= 0 ? p.reactive_override > 0 :
                (f->reactive_background || (f->follow_amount > 0 && f->exposure_background));
        });
    if (!matching && !reactive) {
        destroy_texrender(a->colour);
        return true;
    }
    if (!a->colour) a->colour = gs_texrender_create(GS_RGBA16F, GS_ZS_NONE);
    if (!a->colour) return false;
    auto *spatial = reactive && f->reactive_spatial_ready ? gs_texrender_get_texture(f->reactive_spatial[f->reactive_index]) : nullptr;
    const uint32_t width = spatial ? gs_texture_get_width(spatial) : 2;
    const uint32_t height = spatial ? gs_texture_get_height(spatial) : 1;
    const vec2 size = {float(width), float(height + 1)};
    bind_source_reactive(f, input);
    const auto &p = ensure_atmosphere_params(f);
    gs_effect_set_vec2(p.particle_colour_size, &size);
    gs_effect_set_texture(p.auto_image, matching ? gs_texrender_get_texture(f->color_sample) : input);
    gs_blend_state_push();
    gs_blend_op(GS_BLEND_OP_ADD);
    gs_blend_function(GS_BLEND_ONE, GS_BLEND_ZERO);
    a->colour_ready = render_pass(f, a->colour, input, width, height + 1, "ParticleColourField");
    gs_blend_state_pop();
    return a->colour_ready;
}

bool draw_splashes(Compositor *f, const ParticlePlacement &placement, const char *technique) {
    if (!placement.splash_count || !placement.splash_vertices) return true;
    auto &target = f->atmosphere->splashes;
    if (!begin_clear_target(target, GS_RGBA16F, std::max(1u, f->width / 2), std::max(1u, f->height / 2),
                            f->width, f->height))
        return false;
    gs_load_vertexbuffer(placement.splash_vertices);
    gs_load_indexbuffer(f->atmosphere->particle_indices);
    while (gs_effect_loop(f->effect, technique)) gs_draw(GS_TRIS, 0, placement.splash_count * 6);
    gs_texrender_end(target);
    gs_load_indexbuffer(nullptr);
    gs_load_vertexbuffer(nullptr);
    auto *texture = gs_texrender_get_texture(target);
    gs_effect_set_texture(ensure_atmosphere_params(f).image, texture);
    while (gs_effect_loop(f->effect, "Copy")) gs_draw_sprite(texture, 0, f->width, f->height);
    return true;
}

bool render_particle_mask(Compositor *f, gs_texture_t *input, bool lit,
                          gs_texrender_t *&target, bool participation) {
    auto *a = f->atmosphere;
    if (!begin_clear_target(target, GS_RGBA, f->width, f->height, f->width, f->height)) return false;
    gs_blend_state_push();
    gs_blend_op(GS_BLEND_OP_ADD);
    gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
    // Single-pass coverage matches unified particle body and glow opacity.
    for (const auto &placement : a->placements) {
        if (protected_particle(placement)) continue;
        const auto &s = placement.settings;
        const unsigned draw_count = placement.draw_count;
        const bool has_splashes = placement.splash_count > 0 && placement.splash_vertices;
        if (placement.opacity <= 0 || (!draw_count && !has_splashes)) continue;
        if (draw_count > 0 && placement.vertices) {
            gs_load_vertexbuffer(placement.vertices);
            gs_load_indexbuffer(a->particle_indices);
            bind_particles(f, placement, input, lit);
            const auto &p = a->params;
            gs_effect_set_bool(p.particle_participation_mask, participation);
            while (gs_effect_loop(f->effect, s.shape == 4 ? "RainReactiveMask" : "ParticleReactiveMask"))
                gs_draw(GS_TRIS, 0, draw_count * 6);
        }
        if (has_splashes) {
            bind_particles(f, placement, input, lit);
            const auto &p = a->params;
            gs_effect_set_bool(p.particle_participation_mask, participation);
            if (!draw_splashes(f, placement, "SplashReactiveMask")) {
                gs_load_indexbuffer(nullptr);
                gs_load_vertexbuffer(nullptr);
                gs_blend_state_pop();
                gs_texrender_end(target);
                return false;
            }
        }
    }
    gs_load_indexbuffer(nullptr);
    gs_load_vertexbuffer(nullptr);
    gs_blend_state_pop();
    gs_texrender_end(target);
    return true;
}

bool prepare_particle_masks(Compositor *f, gs_texture_t *input, bool lit) {
    auto *a = f->atmosphere;
    const bool reactive = f->bounded_reactive && f->reactive_ready && f->reactive_lighting_active &&
        std::any_of(a->placements.begin(), a->placements.end(),
                    [](const auto &p) { return !protected_particle(p) && p.reactive_override >= 0; });
    const bool participation = (f->has_screen_overrides && f->screen_mode != 0 && f->screen_opacity > 0) ||
        (f->has_spotlight_overrides && f->lighting.rays_amount > 0);
    a->reactive_mask_ready = reactive && render_particle_mask(f, input, lit, a->reactive_mask, false);
    if (!reactive) destroy_texrender(a->reactive_mask);
    a->participation_ready = participation && render_particle_mask(f, input, lit, a->participation_mask, true);
    if (!participation) destroy_texrender(a->participation_mask);
    return (!reactive || a->reactive_mask_ready) && (!participation || a->participation_ready);
}

bool placement_is_treated(Compositor *f, const ParticlePlacement &placement) {
    auto *a = f->atmosphere;
    if (!a || !a->colour_ready) return false;
    const bool reactive = !f->bounded_reactive && f->reactive_ready &&
        (placement.reactive_override >= 0 ? placement.reactive_override > 0
                                          : (f->reactive_background || (f->follow_amount > 0 && f->exposure_background)));
    const float receiving = placement.reactive_override >= 0 ? placement.reactive_override : float(f->reactive_background);
    const float following = placement.reactive_override >= 0 ? placement.reactive_override : float(f->exposure_background);
    return (placement.color_match > 0 && f->color_sample) ||
        (reactive && ((receiving > 0 && f->reactive_strength > 0) || (following > 0 && f->follow_amount > 0)));
}

ParticleBlend effective_material_blend(const ParticleSettings &s) {
    return s.show_depth_guide ? ParticleBlend::Normal : s.material_blend;
}

const char *particle_technique(const ParticleSettings &s, bool treated) {
    if (s.show_depth_guide)
        return s.shape == 4 ? "RainDepthGuide" : "ParticlesDepthGuide";
    if (s.shape == 4) return "Rain";
    if (!s.fleck && is_symbol_shape(s.shape)) return treated ? "ColouredSymbols" : "Symbols";
    return "Particles";
}

bool prepare_screen_exclusion(Compositor *f, gs_texture_t *input, bool lit, bool blended_material) {
    auto *a = f->atmosphere;
    a->screen_excluded_ready = false;
    const bool needed = f->screen_mode != 0 && f->screen_opacity > 0 &&
        std::any_of(a->placements.begin(), a->placements.end(), [](const auto &p) { return p.policy.produce_effects < 1; });
    if (!needed) {
        destroy_texrender(a->screen_excluded);
        return true;
    }
    if (!begin_clear_target(a->screen_excluded, GS_RGBA16F, f->width, f->height, f->width, f->height)) return false;
    gs_blend_state_push();
    gs_blend_op(GS_BLEND_OP_ADD);
    bool valid = true;
    // Match the existing body-over and additive-emission order, retaining full body coverage.
    for (bool body : {true, false}) {
        if (body && blended_material) continue;
        gs_blend_function_separate(GS_BLEND_ONE, body ? GS_BLEND_INVSRCALPHA : GS_BLEND_ONE,
                                   GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
        for (const auto &placement : a->placements) {
            if (protected_particle(placement)) continue;
            const auto &s = placement.settings;
            const unsigned count = placement.draw_count;
            const bool has_splashes = placement.splash_count > 0 && placement.splash_vertices;
            if (placement.opacity <= 0 || (!count && !has_splashes)) continue;
            if (body && s.body <= 0 && !s.has_ash_body() && !s.show_depth_guide) continue;
            if (!body && (s.show_depth_guide || placement.policy.produce_effects >= 1)) continue;
            if (count > 0 && placement.vertices) {
                bind_particles(f, placement, input, lit);
                const auto &p = a->params;
                gs_effect_set_bool(p.particle_render_body, body);
                gs_effect_set_bool(p.particle_render_excluded, true);
                gs_load_vertexbuffer(placement.vertices);
                gs_load_indexbuffer(a->particle_indices);
                const char *technique = particle_technique(s, placement_is_treated(f, placement));
                while (gs_effect_loop(f->effect, technique)) gs_draw(GS_TRIS, 0, count * 6);
            }
            if (has_splashes) {
                bind_particles(f, placement, input, lit);
                const auto &p = a->params;
                gs_effect_set_bool(p.particle_render_body, body);
                gs_effect_set_bool(p.particle_render_excluded, true);
                valid &= draw_splashes(f, placement, "RainSplashes");
            }
        }
    }
    gs_load_indexbuffer(nullptr);
    gs_load_vertexbuffer(nullptr);
    gs_blend_state_pop();
    gs_texrender_end(a->screen_excluded);
    a->screen_excluded_ready = valid;
    return valid;
}

bool placement_has_material(const ParticlePlacement &placement) {
    const auto &s = placement.settings;
    const bool has_geometry = (placement.draw_count > 0 && placement.vertices) ||
                              (placement.splash_count > 0 && placement.splash_vertices);
    return !protected_particle(placement) && placement.opacity > 0 && s.opacity > 0 && has_geometry &&
           (s.body > 0 || s.has_ash_body() || s.show_depth_guide);
}

bool draw_particle_placement(Compositor *f, const ParticlePlacement &placement, gs_texture_t *input,
                             bool lit, bool body, bool lighting, int receiver) {
    const auto &s = placement.settings;
    const unsigned count = placement.draw_count;
    const auto &p = f->atmosphere->params;
    if (count > 0 && placement.vertices) {
        gs_load_vertexbuffer(placement.vertices);
        gs_load_indexbuffer(f->atmosphere->particle_indices);
        bind_particles(f, placement, input, lit);
        gs_effect_set_bool(p.particle_render_body, body);
        gs_effect_set_float(p.particle_cast_light, s.cast_light);
        gs_effect_set_float(p.particle_light_range, s.light_range);
        gs_effect_set_bool(p.particle_light_group_clip, !placement.group_path.empty());
        gs_effect_set_float(p.particle_receiver_plane, receiver == 0 ? spotlight_plane_scale(f) : 1.f);
        gs_effect_set_bool(p.particle_receiver_is_subject, receiver == 0);
        const char *technique = lighting ? "ParticleLight" : particle_technique(s, placement_is_treated(f, placement));
        while (gs_effect_loop(f->effect, technique)) gs_draw(GS_TRIS, 0, count * 6);
    }
    if (!lighting && placement.splash_count && placement.splash_vertices) {
        bind_particles(f, placement, input, lit);
        gs_effect_set_bool(p.particle_render_body, body);
        return draw_splashes(f, placement, "RainSplashes");
    }
    return true;
}

void bind_particle_composite(Compositor *f, gs_texture_t *input, gs_texture_t *material,
                             ParticleBlend blend, bool apply_lighting, bool material_only) {
    auto *a = f->atmosphere;
    const auto &p = ensure_atmosphere_params(f);
    bind_spotlight(f, f->effect, input);
    // Protected overlays must not change which surface receives the mote's light.
    gs_effect_set_bool(p.spotlight_has_subject, f->layered && f->subject_texture);
    gs_effect_set_texture(p.spotlight_mask, f->subject_texture ? f->subject_texture : input);
    gs_effect_set_bool(p.particle_has_lighting, a->has_lighting);
    auto *light = a->has_lighting ? gs_texrender_get_texture(a->lighting) : input;
    gs_effect_set_texture(p.particle_lighting, light);
    const vec2 texel = {1.f / gs_texture_get_width(light), 2.f / gs_texture_get_height(light)};
    gs_effect_set_vec2(p.particle_light_texel, &texel);
    const bool has_emission = a->has_emission && a->field != nullptr;
    gs_effect_set_bool(p.particle_has_protection, f->has_exclusions);
    gs_effect_set_texture(p.particle_protection, f->has_exclusions ? gs_texrender_get_texture(f->protection_mask) : input);
    gs_effect_set_bool(p.particle_has_emission, has_emission);
    gs_effect_set_texture(p.particle_field, has_emission ? gs_texrender_get_texture(a->field) : input);
    gs_effect_set_bool(p.particle_has_body, material != nullptr);
    gs_effect_set_texture(p.particle_body_field, material ? material : input);
    gs_effect_set_float(p.particle_exposure, f->exposure_gain);
    gs_effect_set_int(p.particle_material_blend, int(blend));
    gs_effect_set_bool(p.particle_apply_lighting, apply_lighting);
    gs_effect_set_bool(p.particle_material_only, material_only);
}

bool track_material_exclusion(Compositor *f, gs_texture_t *surface, gs_texture_t *material,
                              ParticleBlend blend, bool apply_lighting, float contribution) {
    auto *a = f->atmosphere;
    auto *&target = a->material_exclusion_ready ? a->material_exclusion_scratch : a->material_exclusion;
    if (!target) target = gs_texrender_create(GS_RGBA16F, GS_ZS_NONE);
    if (!target) return false;
    bind_particle_composite(f, surface, material, blend, apply_lighting, true);
    const auto &p = a->params;
    gs_effect_set_texture(p.source_screen_mask, f->subject_texture);
    gs_effect_set_float(p.particle_screen_contribution, contribution);
    gs_effect_set_bool(p.particle_has_material_exclusion, a->material_exclusion_ready);
    gs_effect_set_texture(p.particle_material_exclusion,
                          a->material_exclusion_ready ? gs_texrender_get_texture(a->material_exclusion) : surface);
    if (!render_pass(f, target, surface, f->width, f->height, "ParticleMaterialExclusion")) return false;
    if (a->material_exclusion_ready) std::swap(a->material_exclusion, a->material_exclusion_scratch);
    a->material_exclusion_ready = true;
    return true;
}

bool composite_material_sources(Compositor *f, gs_texture_t *input, bool lit, bool track_exclusion) {
    auto *a = f->atmosphere;
    if (!a->material_layer) a->material_layer = gs_texrender_create(GS_RGBA16F, GS_ZS_NONE);
    if (!a->material_surface) a->material_surface = gs_texrender_create(GS_RGBA16F, GS_ZS_NONE);
    if (!a->material_layer || !a->material_surface) return false;
    auto *surface = input;
    bool first = true;
    // Source order matters: each material blends against the result beneath it.
    for (const auto &placement : a->placements) {
        if (!placement_has_material(placement)) continue;
        if (!begin_clear_target(a->material_layer, GS_RGBA16F, f->width, f->height, f->width, f->height)) return false;
        gs_blend_state_push();
        gs_blend_op(GS_BLEND_OP_ADD);
        gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
        const bool drawn = draw_particle_placement(f, placement, input, lit, true, false, 0);
        gs_load_indexbuffer(nullptr);
        gs_load_vertexbuffer(nullptr);
        gs_blend_state_pop();
        gs_texrender_end(a->material_layer);
        if (!drawn) return false;
        auto *target = surface == gs_texrender_get_texture(a->material_surface) ? a->combined : a->material_surface;
        auto *material = gs_texrender_get_texture(a->material_layer);
        const auto blend = effective_material_blend(placement.settings);
        if (track_exclusion && !track_material_exclusion(f, surface, material,
                blend, first, placement.policy.produce_effects)) return false;
        // OBS clears texture inputs at technique end, each pass owns its bindings.
        bind_particle_composite(f, surface, material, blend, first, true);
        if (!render_pass(f, target, surface, f->width, f->height, "CompositeParticles")) return false;
        surface = gs_texrender_get_texture(target);
        first = false;
    }
    auto *target = surface == gs_texrender_get_texture(a->combined) ? a->material_surface : a->combined;
    bind_particle_composite(f, surface, nullptr, ParticleBlend::Normal, false, false);
    if (!render_pass(f, target, surface, f->width, f->height, "CompositeParticles")) return false;
    if (target != a->combined) std::swap(a->combined, a->material_surface);
    return true;
}

bool render_protected_particle_layer(Compositor *f, const ParticlePlacement &placement,
                                     gs_texture_t *input, bool body, gs_texrender_t *&target) {
    if (!begin_clear_target(target, GS_RGBA16F, f->width, f->height, f->width, f->height)) return false;
    gs_blend_state_push();
    gs_blend_op(GS_BLEND_OP_ADD);
    gs_blend_function_separate(GS_BLEND_ONE, body ? GS_BLEND_INVSRCALPHA : GS_BLEND_ONE,
                               GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
    const bool drawn = draw_particle_placement(f, placement, input, false, body, false, 0);
    gs_load_indexbuffer(nullptr);
    gs_load_vertexbuffer(nullptr);
    gs_blend_state_pop();
    gs_texrender_end(target);
    return drawn;
}
} // namespace

const Atmosphere::AtmosphereParams &ensure_atmosphere_params(Compositor *f) {
    auto &p = f->atmosphere->params;
    if (p.effect == f->effect) return p;
    p = {};
    p.effect = f->effect;
    if (!f->effect) return p;
#define GLOWBOX_RESOLVE_ATMO_PARAM(name) p.name = shader_parameter(f, #name);
    GLOWBOX_ATMO_PARAMS(GLOWBOX_RESOLVE_ATMO_PARAM)
#undef GLOWBOX_RESOLVE_ATMO_PARAM
    return p;
}

void bind_particles(Compositor *f, const ParticlePlacement &placement, gs_texture_t *input, bool lit) {
    const auto &s = placement.settings;
    const auto &p = ensure_atmosphere_params(f);
    bind_spotlight(f, f->effect, input);
    gs_effect_set_bool(p.particle_participation_mask, false);
    gs_effect_set_bool(p.particle_render_excluded, false);
    gs_effect_set_float(p.particle_screen_contribution, placement.policy.produce_effects);
    gs_effect_set_float(p.particle_screen_receive, placement.policy.receive_effects);
    gs_effect_set_float(p.particle_rays_receive, placement.policy.receive_rays);

    gs_effect_set_bool(p.particle_has_coverage, placement.coverage != nullptr);
    gs_effect_set_texture(p.particle_coverage, placement.coverage ? placement.coverage : input);
    gs_effect_set_bool(p.particle_has_protection, f->has_exclusions && !protected_particle(placement));
    gs_effect_set_texture(p.particle_protection, f->has_exclusions ? gs_texrender_get_texture(f->protection_mask) : input);
    // OBS shader matrices use the transpose of its CPU transform.
    matrix4 shader_transform;
    matrix4_transpose(&shader_transform, &placement.transform);
    gs_effect_set_matrix4(p.particle_transform, &shader_transform);
    gs_effect_set_vec4(p.particle_crop, &placement.crop);
    gs_effect_set_bool(p.particle_volume, s.volume);
    gs_effect_set_float(p.particle_depth_scale, s.depth_scale);
    gs_effect_set_bool(p.particle_behind_subject, s.depth_placement == int(DepthPlacement::FollowBehind));
    gs_effect_set_float(p.particle_behind_subject_weight, s.behind_subject_weight);
    gs_effect_set_int(p.particle_cast_light_depth, s.cast_light_depth);
    gs_effect_set_float(p.particle_size, s.size);
    gs_effect_set_int(p.particle_shape, s.shape);
    vec3 end_color;
    // The default picker approximates the original ash tint. Keep that tint at full precision.
    if (s.end_color == 0xff0a0a0bU) {
        vec3_set(&end_color, .045f, .040f, .038f);
    } else {
        vec3_set(&end_color,
                 float(s.end_color & 0xffU) / 255.f,
                 float((s.end_color >> 8) & 0xffU) / 255.f,
                 float((s.end_color >> 16) & 0xffU) / 255.f);
    }
    gs_effect_set_vec3(p.particle_end_color, &end_color);
    gs_effect_set_float(p.particle_seed, float(s.seed));
    gs_effect_set_float(p.particle_time, float(placement.time));
    gs_effect_set_float(p.particle_motion_speed, placement.motion_speed);
    gs_effect_set_float(p.particle_response, lit ? s.response * placement.policy.receive_spotlight : 0);
    gs_effect_set_float(p.particle_shadow_darkening,
                        lit && placement.policy.receive_spotlight > 0
                            ? s.shadow_darkening * placement.policy.receive_spotlight
                            : 0.f);
    gs_effect_set_float(p.particle_opacity, placement.opacity * s.opacity);
    gs_effect_set_float(p.particle_size_variation, s.size_variation);
    gs_effect_set_float(p.particle_softness, s.softness);
    gs_effect_set_float(p.particle_emission, s.emission);
    gs_effect_set_float(p.particle_body, s.body);
    gs_effect_set_bool(p.particle_fleck, s.fleck);
    gs_effect_set_bool(p.particle_ash, s.cool_to_ash);
    gs_effect_set_float(p.particle_source_exposure, placement.policy.exposure);
    gs_effect_set_float(p.particle_source_saturation, placement.policy.saturation);
    vec3 source_tint;
    vec3_set(&source_tint, placement.policy.tint.x, placement.policy.tint.y, placement.policy.tint.z);
    gs_effect_set_vec3(p.particle_source_tint, &source_tint);
    gs_effect_set_float(p.particle_rain_length, s.rain_length);
    gs_effect_set_float(p.particle_rain_sheen, s.rain_sheen);
    gs_effect_set_float(p.particle_rain_shimmer, s.rain_shimmer);
    gs_effect_set_float(p.particle_rain_shape_variation, s.rain_shape_variation);
    gs_effect_set_texture(p.image, input);
    gs_effect_set_vec4(p.particle_color, &s.color);
    gs_effect_set_float(p.particle_rain_splashes, s.rain_splashes);
    gs_effect_set_float(p.particle_splash_size, s.splash_size);
    gs_effect_set_float(p.particle_splash_variation, s.splash_variation);
    auto *a = f->atmosphere;
    const bool colour = a->colour_ready;
    gs_texture_t *symbol = nullptr;
    if (!s.fleck && is_symbol_shape(s.shape)) {
        symbol = s.symbol_style
            ? placement.custom_symbol_texture
            : a->symbol_materials[s.shape - int(ParticleShape::Heart)].texture;
    }
    gs_effect_set_texture(p.particle_symbol_material, symbol ? symbol : input);
    const bool symbol_style_active = s.symbol_style && is_symbol_shape(s.shape) && placement.custom_symbol_texture;
    const bool needs_symbol_material = s.symbol_style && is_symbol_shape(s.shape);
    const unsigned custom_count = uses_custom_artwork(s) && (!needs_symbol_material || symbol_style_active) &&
                                  placement.custom_atlas_texture && placement.custom_atlas
        ? placement.custom_atlas->image_count : 0u;
    gs_effect_set_float(p.particle_custom_image_count, float(custom_count));
    gs_effect_set_bool(p.particle_symbol_style, needs_symbol_material);
    gs_effect_set_float(p.particle_empty_image_tiles, custom_count ? float(placement.custom_atlas->empty_tiles) : 0.f);
    if (custom_count > 0 && placement.custom_atlas_texture)
        gs_effect_set_texture_srgb(p.particle_custom_image_atlas, placement.custom_atlas_texture);
    else
        gs_effect_set_texture(p.particle_custom_image_atlas, input);
    auto *field = colour ? gs_texrender_get_texture(a->colour) : input;
    const vec2 size = {float(gs_texture_get_width(field)), float(gs_texture_get_height(field))};
    gs_effect_set_texture(p.particle_colour_field, field);
    gs_effect_set_vec2(p.particle_colour_size, &size);
    gs_effect_set_float(p.particle_match, colour && f->color_sample ? placement.color_match : 0);
    const bool reactive = colour && !f->bounded_reactive && f->reactive_ready;
    const float receiving = placement.reactive_override >= 0 ? placement.reactive_override : float(f->reactive_background);
    const float following = placement.reactive_override >= 0 ? placement.reactive_override : float(f->exposure_background);
    gs_effect_set_float(p.particle_reactive, reactive ? receiving : 0);
    gs_effect_set_float(p.particle_follow, reactive ? following : 0);
    gs_effect_set_float(p.reactive_strength, f->reactive_ready ? f->reactive_strength : 0);
    gs_effect_set_float(p.particle_reactive_override, placement.reactive_override);
    gs_effect_set_bool(p.particle_treated, placement_is_treated(f, placement));
}

bool atmosphere_receives_reactive(Compositor *f) {
    return f->atmosphere && std::any_of(f->atmosphere->placements.begin(), f->atmosphere->placements.end(),
        [](const auto &p) { return p.reactive_override > 0; });
}

bool atmosphere_has_placements(const Compositor *f) {
    return f->atmosphere && !f->atmosphere->placements.empty();
}

void reset_atmosphere(Compositor *f) {
    if (!f->atmosphere) return;
    f->atmosphere->ready = false;
    f->atmosphere->placements.clear();
    auto &bindings = f->atmosphere->emitters;
    bindings.erase(std::remove_if(bindings.begin(), bindings.end(),
        [](const auto &binding) { return !binding.used; }), bindings.end());
    for (auto &binding : bindings) binding.used = false;
    f->atmosphere->layers.clear();
    f->atmosphere->covering_layers.clear();
}

void destroy_atmosphere(Compositor *f) {
    if (!f->atmosphere) return;
    auto *a = f->atmosphere;
    destroy_subject_field(a);
    for (auto &coverage : a->coverage) destroy_coverage(coverage);
    for (auto &buffer : a->particle_buffers) {
        gs_vertexbuffer_destroy(buffer.vertices);
        gs_vertexbuffer_destroy(buffer.splash_vertices);
    }
    for (auto &atlas : a->custom_atlases) {
        gs_texture_destroy(atlas.texture);
        gs_texture_destroy(atlas.symbol_texture);
    }
    gs_indexbuffer_destroy(a->particle_indices);
    destroy_texrender(a->field);
    destroy_texrender(a->body);
    destroy_texrender(a->combined);
    destroy_texrender(a->material_layer);
    destroy_texrender(a->material_surface);
    destroy_texrender(a->protected_body);
    destroy_texrender(a->protected_emission);
    destroy_texrender(a->protected_result);
    destroy_texrender(a->protected_scratch);
    for (auto &material : a->symbol_materials) gs_texture_destroy(material.texture);
    destroy_texrender(a->lighting);
    destroy_texrender(a->colour);
    destroy_texrender(a->reactive_mask);
    destroy_texrender(a->participation_mask);
    destroy_texrender(a->screen_excluded);
    destroy_texrender(a->screen_output);
    destroy_texrender(a->material_exclusion);
    destroy_texrender(a->material_exclusion_scratch);
    destroy_texrender(a->splashes);
    a->params = {};
    delete a;
    f->atmosphere = nullptr;
}

gs_texture_t *atmosphere_participation_mask(Compositor *f) {
    auto *a = f->atmosphere;
    return a && a->ready && a->participation_ready ? gs_texrender_get_texture(a->participation_mask) : nullptr;
}

gs_texture_t *atmosphere_screen_emission(Compositor *f, gs_texture_t *input) {
    auto *a = f->atmosphere;
    if (!a || !a->ready) return input;
    if (!a->screen_output) a->screen_output = gs_texrender_create(GS_RGBA16F, GS_ZS_NONE);
    if (!a->screen_output) {
        if (!a->screen_emission_failed) {
            auto *parent = f->source ? obs_filter_get_parent(f->source) : nullptr;
            const char *scene_name = parent ? obs_source_get_name(parent) : nullptr;
            blog(LOG_WARNING, "[Glowbox] Scene '%s': Atmosphere screen_output allocation failed (%u x %u)",
                 scene_name && *scene_name ? scene_name : "unknown", f->width, f->height);
        }
        a->screen_emission_failed = true;
        return input;
    }
    const auto &p = ensure_atmosphere_params(f);
    const bool has_emission = a->has_emission && a->field != nullptr;
    gs_effect_set_texture(p.source_screen_mask, f->subject_texture);
    gs_effect_set_bool(p.particle_has_emission, has_emission);
    gs_effect_set_texture(p.particle_field, has_emission ? gs_texrender_get_texture(a->field) : input);
    gs_effect_set_bool(p.particle_has_body, a->has_body);
    gs_effect_set_texture(p.particle_body_field, a->has_body ? gs_texrender_get_texture(a->body) : input);
    gs_effect_set_bool(p.particle_has_protection, f->has_exclusions);
    gs_effect_set_texture(p.particle_protection, f->has_exclusions ? gs_texrender_get_texture(f->protection_mask) : input);
    gs_effect_set_bool(p.particle_has_screen_excluded, a->screen_excluded_ready);
    gs_effect_set_texture(p.particle_screen_excluded, a->screen_excluded_ready ? gs_texrender_get_texture(a->screen_excluded) : input);
    gs_effect_set_float(p.particle_exposure, f->exposure_gain);
    gs_effect_set_bool(p.particle_has_material_exclusion, a->material_exclusion_ready);
    gs_effect_set_texture(p.particle_material_exclusion,
                          a->material_exclusion_ready ? gs_texrender_get_texture(a->material_exclusion) : input);
    if (!render_pass(f, a->screen_output, input, f->width, f->height, "ParticleScreenEmission")) {
        if (!a->screen_emission_failed) {
            auto *parent = f->source ? obs_filter_get_parent(f->source) : nullptr;
            const char *scene_name = parent ? obs_source_get_name(parent) : nullptr;
            blog(LOG_WARNING, "[Glowbox] Scene '%s': Atmosphere ParticleScreenEmission pass failed (%u x %u)",
                 scene_name && *scene_name ? scene_name : "unknown", f->width, f->height);
        }
        a->screen_emission_failed = true;
        return input;
    }
    a->screen_emission_failed = false;
    return gs_texrender_get_texture(a->screen_output);
}

gs_texture_t *atmosphere_reactive_mask(Compositor *f) {
    auto *a = f->atmosphere;
    return a && a->ready && a->reactive_mask_ready ? gs_texrender_get_texture(a->reactive_mask) : nullptr;
}

void destroy_inactive_atmosphere_targets(Atmosphere *a) {
    destroy_texrender(a->field);
    destroy_texrender(a->body);
    destroy_texrender(a->combined);
    destroy_texrender(a->material_layer);
    destroy_texrender(a->material_surface);
    destroy_texrender(a->protected_body);
    destroy_texrender(a->protected_emission);
    destroy_texrender(a->protected_result);
    destroy_texrender(a->protected_scratch);
    destroy_texrender(a->lighting);
    destroy_texrender(a->colour);
    destroy_texrender(a->reactive_mask);
    destroy_texrender(a->participation_mask);
    destroy_texrender(a->screen_excluded);
    destroy_texrender(a->screen_output);
    destroy_texrender(a->material_exclusion);
    destroy_texrender(a->material_exclusion_scratch);
    destroy_texrender(a->splashes);
}

void release_awaiting_burst_draws(Atmosphere *a) {
    for (const auto &placement : a->placements) {
        if (!placement.awaiting_burst_draw) continue;
        auto *source = placement.source ? static_cast<ParticleSource *>(obs_obj_get_data(placement.source)) : nullptr;
        if (!source) continue;
        std::lock_guard<std::mutex> lock(source->mutex);
        placement.emitter->drew_burst(placement.motion_generation);
    }
}

gs_texture_t *apply_atmosphere(Compositor *f, gs_texture_t *input) {
    auto *a = f->atmosphere;
    if (!a) return input;
    const auto failed = [&](const char *stage) {
        if (!a->failed) {
            auto *parent = f->source ? obs_filter_get_parent(f->source) : nullptr;
            const char *scene_name = parent ? obs_source_get_name(parent) : nullptr;
            blog(LOG_WARNING,
                 "[Glowbox] Scene '%s': Atmosphere %s stage failed (%u x %u). Showing input scene until recovery",
                 scene_name && *scene_name ? scene_name : "unknown",
                 stage ? stage : "unknown", f->width, f->height);
        }
        a->failed = true;
        return input;
    };
    a->ready = false;
    a->material_exclusion_ready = false;
    const bool lit = atmosphere_light_active(f->lighting);
    bool visible = false;
    bool knock_needed = false;
    bool contacts_needed = false;
    bool avoid_alpha_needed = false;
    a->has_lighting = false;
    a->has_body = false;
    a->has_emission = false;
    a->has_protected = false;
    skip_missing_symbols(*a);
    for (const auto &placement : a->placements) {
        const auto &s = placement.settings;
        if (placement.opacity <= 0 || s.opacity <= 0 || !s.count) continue;
        const bool is_protected = protected_particle(placement);
        const bool emits_field = !is_protected && !s.show_depth_guide &&
            (s.has_ash_body() || s.emission > 0 || (lit && s.response * placement.policy.receive_spotlight > 0));
        a->has_lighting |= s.cast_light > 0 && s.emission > 0;
        a->has_protected |= is_protected;
        a->has_body |= !is_protected && (s.body > 0 || s.has_ash_body() || s.show_depth_guide);
        a->has_emission |= emits_field;
        visible |= particles_visible(s, placement.policy, lit);
        knock_needed |= !is_protected && s.subject_knock > 0.f;
        contacts_needed |= !is_protected && placement_uses_contacts(f, placement);
        avoid_alpha_needed |= !is_protected && s.avoid_subject > 0.f && !s.uses_subject_bounce();
    }
    knock_needed &= visible && f->layered && f->subject_texture != nullptr && !f->atmosphere_morph;
    contacts_needed &= visible && f->layered && f->subject_texture != nullptr && !f->atmosphere_morph;
    avoid_alpha_needed &= visible && f->layered && f->subject_texture != nullptr && has_full_canvas_subject_item(f);
    const bool subject_field_needed = knock_needed || contacts_needed || avoid_alpha_needed;
    if (!subject_field_needed) {
        destroy_subject_field(a, true);
    } else {
        if (!knock_needed) a->subject_motion = {};
        if (!contacts_needed) a->subject_alpha.reset();
        for (const auto &placement : a->placements) {
            const auto &s = placement.settings;
            const bool inactive = protected_particle(placement) || placement.opacity <= 0 ||
                                  s.opacity <= 0 || !s.count;
            if (!knock_needed || inactive || s.subject_knock <= 0.f)
                clear_placement_subject_motion(placement);
            if (!contacts_needed || inactive || !placement_uses_contacts(f, placement))
                clear_placement_subject_alpha(placement);
        }
    }
    if (!avoid_alpha_needed) {
        a->avoid_alpha_valid = false;
        a->avoid_alpha_box = {};
    }
    if (!a->has_emission) destroy_texrender(a->field);
    if (!a->has_body) destroy_texrender(a->body);
    if (!a->has_lighting) destroy_texrender(a->lighting);
    if (!a->has_protected) {
        destroy_texrender(a->protected_body);
        destroy_texrender(a->protected_emission);
        destroy_texrender(a->protected_result);
        destroy_texrender(a->protected_scratch);
        a->protected_failed = false;
    }
    if (!visible) {
        destroy_inactive_atmosphere_targets(a);
        release_awaiting_burst_draws(a);
        a->failed = false;
        a->screen_emission_failed = false;
        a->protected_failed = false;
        return input;
    }
    if (subject_field_needed &&
        !prepare_subject_field(f, input, knock_needed, contacts_needed, avoid_alpha_needed))
        return failed("subject_field");
    if (!prepare_custom_atlases(*a))
        return failed("custom_atlases");
    if (!prepare_particle_buffers(f))
        return failed("particle_buffers");
    const bool any_live = std::any_of(a->placements.begin(), a->placements.end(), [](const auto &p) {
        return p.opacity > 0 && p.settings.opacity > 0 &&
               ((p.draw_count > 0 && p.vertices) || (p.splash_count > 0 && p.splash_vertices));
    });
    if (!any_live) {
        destroy_inactive_atmosphere_targets(a);
        release_awaiting_burst_draws(a);
        a->failed = false;
        a->screen_emission_failed = false;
        a->protected_failed = false;
        return input;
    }
    if (!prepare_coverage(f))
        return failed("coverage");
    if (!prepare_colour(f, input))
        return failed("color_field");
    unsigned material_sources = 0;
    float material_contribution = 1;
    ParticleBlend blend = ParticleBlend::Normal;
    for (const auto &placement : a->placements) {
        if (!placement_has_material(placement)) continue;
        ++material_sources;
        material_contribution = placement.policy.produce_effects;
        const auto resolved_blend = effective_material_blend(placement.settings);
        if (resolved_blend != ParticleBlend::Normal) blend = resolved_blend;
    }
    const bool blended_material = blend != ParticleBlend::Normal;
    const bool ordered_materials = material_sources > 1 && blended_material;
    // Ordered materials draw their own bodies. Screen Effects can still sample the combined body.
    const bool needs_combined_body = a->has_body &&
        (!ordered_materials || (f->screen_mode != 0 && f->screen_opacity > 0));
    if (ordered_materials && !needs_combined_body) destroy_texrender(a->body);
    if (!a->combined) a->combined = gs_texrender_create(GS_RGBA16F, GS_ZS_NONE);
    if (!a->combined) return failed("combined_alloc");
    if (a->has_emission && !a->field) a->field = gs_texrender_create(GS_RGBA16F, GS_ZS_NONE);
    if (a->has_emission && !a->field) return failed("field_alloc");
    if (needs_combined_body && !a->body) a->body = gs_texrender_create(GS_RGBA16F, GS_ZS_NONE);
    if (needs_combined_body && !a->body) return failed("body_alloc");
    if (a->has_lighting && !a->lighting) a->lighting = gs_texrender_create(GS_RGBA16F, GS_ZS_NONE);
    if (a->has_lighting && !a->lighting) return failed("lighting_alloc");
    gs_texrender_t *targets[] = {a->field, a->body, a->lighting};
    const char *pass_stages[] = {"emission_pass", "body_pass", "lighting_pass"};
    for (int pass = 0; pass < 3; ++pass) {
        const bool emission = pass == 0;
        const bool body = pass == 1;
        const bool lighting = pass == 2;
        if (emission && !a->has_emission) continue;
        if (body && !needs_combined_body) continue;
        if (lighting && !a->has_lighting) continue;
        auto *target = targets[pass];
        const uint32_t height = lighting ? std::max(1u, std::min(180u, f->height / 6)) : f->height;
        const uint32_t width = lighting ? std::max(1u, uint32_t(uint64_t(f->width) * height / f->height)) : f->width;
        if (!begin_clear_target(target, GS_RGBA16F, width, lighting ? height * 2 : height, f->width, f->height))
            return failed(pass_stages[pass]);
        gs_blend_state_push();
        gs_blend_op(GS_BLEND_OP_ADD);
        gs_blend_function_separate(GS_BLEND_ONE, body ? GS_BLEND_INVSRCALPHA : GS_BLEND_ONE, GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
        gs_load_indexbuffer(a->particle_indices);
        // Subject light occupies the top half, background light occupies the bottom.
        for (int receiver = 0; receiver < (lighting ? 2 : 1); ++receiver) {
            if (lighting) gs_set_viewport(0, receiver * height, width, height);
            for (const auto &placement : a->placements) {
                if (!lighting && protected_particle(placement)) continue;
                const auto &s = placement.settings;
                const unsigned draw_count = placement.draw_count;
                const bool has_splashes = placement.splash_count > 0 && placement.splash_vertices;
                if (placement.opacity <= 0 || (!draw_count && !has_splashes)) continue;
                if (lighting && (s.cast_light <= 0 || s.emission <= 0 || !draw_count)) continue;
                if (body && s.body <= 0 && !s.has_ash_body() && !s.show_depth_guide) continue;
                if (!body && !lighting && (s.show_depth_guide ||
                    (!s.has_ash_body() && s.emission <= 0 && (!lit || s.response * placement.policy.receive_spotlight <= 0)))) continue;
                if (!draw_particle_placement(f, placement, input, lit, body, lighting, receiver)) {
                    gs_load_indexbuffer(nullptr);
                    gs_load_vertexbuffer(nullptr);
                    gs_blend_state_pop();
                    gs_texrender_end(target);
                    return failed(pass_stages[pass]);
                }
            }
        }
        gs_load_indexbuffer(nullptr);
        gs_load_vertexbuffer(nullptr);
        gs_blend_state_pop();
        gs_texrender_end(target);
    }

    const bool track_exclusion = blended_material && f->has_screen_overrides &&
                                 f->screen_mode != 0 && f->screen_opacity > 0;
    if (!track_exclusion) {
        destroy_texrender(a->material_exclusion);
        destroy_texrender(a->material_exclusion_scratch);
    }
    if (!prepare_particle_masks(f, input, lit)) return failed("particle_masks");
    if (!prepare_screen_exclusion(f, input, lit, blended_material)) return failed("screen_exclusion");
    if (ordered_materials) {
        if (!composite_material_sources(f, input, lit, track_exclusion)) return failed("composite_materials");
    } else {
        // Normal scenes and a single blended source retain the original render-pass count.
        destroy_texrender(a->material_layer);
        destroy_texrender(a->material_surface);
        auto *body = a->has_body ? gs_texrender_get_texture(a->body) : nullptr;
        if (track_exclusion && !track_material_exclusion(f, input, body, blend, true, material_contribution)) return failed("track_material_exclusion");
        bind_particle_composite(f, input, body, blend, true, false);
        if (!render_pass(f, a->combined, input, f->width, f->height, "CompositeParticles")) return failed("composite_particles");
    }
    a->failed = false;
    a->ready = true;
    release_awaiting_burst_draws(a);
    return gs_texrender_get_texture(a->combined);
}

bool atmosphere_has_protected(Compositor *f) {
    return f->atmosphere && f->atmosphere->ready && f->atmosphere->has_protected;
}

bool atmosphere_has_failure(const Compositor *f) {
    return f && f->atmosphere &&
           (f->atmosphere->failed || f->atmosphere->screen_emission_failed || f->atmosphere->protected_failed);
}

bool draw_protected_atmosphere(Compositor *f, gs_texture_t *input) {
    auto *a = f->atmosphere;
    auto *surface = input;
    gs_blend_state_push();
    gs_blend_op(GS_BLEND_OP_ADD);
    gs_blend_function(GS_BLEND_ONE, GS_BLEND_ZERO);
    bool valid = true;
    // Source Controls protect authored material and glow. Depth, contacts and Cast Light retain their owners.
    for (const auto &placement : a->placements) {
        const bool has_geometry = (placement.draw_count > 0 && placement.vertices) ||
                                  (placement.splash_count > 0 && placement.splash_vertices);
        if (!protected_particle(placement) || placement.opacity <= 0 || !has_geometry) continue;
        if (!render_protected_particle_layer(f, placement, input, true, a->protected_body) ||
            !render_protected_particle_layer(f, placement, input, false, a->protected_emission)) {
            valid = false;
            break;
        }
        auto *&target = surface == (a->protected_result ? gs_texrender_get_texture(a->protected_result) : nullptr)
            ? a->protected_scratch : a->protected_result;
        if (!target) target = gs_texrender_create(GS_RGBA16F, GS_ZS_NONE);
        if (!target) { valid = false; break; }
        const auto &p = ensure_atmosphere_params(f);
        bind_reactive_controls(f, f->effect, input);
        gs_effect_set_float(p.particle_selected_reactive,
            f->bounded_reactive && f->reactive_ready && f->reactive_lighting_active
                ? std::max(0.f, placement.reactive_override) : 0);
        gs_effect_set_texture(p.particle_body_field, gs_texrender_get_texture(a->protected_body));
        gs_effect_set_texture(p.particle_field, gs_texrender_get_texture(a->protected_emission));
        gs_effect_set_int(p.particle_material_blend, int(effective_material_blend(placement.settings)));
        auto *spill = native_spill_texture(f);
        const float intensity = f->screen_intensity, opacity = f->screen_opacity;
        const float gain = f->screen_mode == 3 ? (.1f + .9f * intensity) * opacity * opacity
            : f->screen_mode == 2 ? intensity * opacity
            : (.18f + .02f * intensity) * (.2f + .2f * intensity) * opacity;
        gs_effect_set_texture(p.particle_spill, spill ? spill : input);
        gs_effect_set_float(p.particle_spill_amount, spill ? std::max(0.f, placement.policy.receive) * gain : 0);
        if (!render_pass(f, target, surface, f->width, f->height, "ProtectedParticleComposite")) {
            valid = false;
            break;
        }
        surface = gs_texrender_get_texture(target);
    }
    gs_blend_state_pop();
    if (!valid) {
        if (!a->protected_failed) {
            auto *parent = f->source ? obs_filter_get_parent(f->source) : nullptr;
            const char *scene_name = parent ? obs_source_get_name(parent) : nullptr;
            blog(LOG_WARNING, "[Glowbox] Scene '%s': Atmosphere protected composite failed (%u x %u)",
                 scene_name && *scene_name ? scene_name : "unknown", f->width, f->height);
        }
        a->protected_failed = true;
        surface = input;
    } else {
        a->protected_failed = false;
    }
    gs_effect_set_texture(ensure_atmosphere_params(f).image, surface);
    while (gs_effect_loop(f->effect, "Copy")) gs_draw_sprite(surface, 0, f->width, f->height);
    return true;
}

gs_texture_t *atmosphere_output(Compositor *f) {
    return f->atmosphere && f->atmosphere->ready ? gs_texrender_get_texture(f->atmosphere->combined) : nullptr;
}
} // namespace glowbox
