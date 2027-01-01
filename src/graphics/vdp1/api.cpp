#include "saturn/vdp1.h"

#include "src/core/runtime/internal.hpp"
#include "src/core/runtime/logic.hpp"
#include "src/graphics/2d/palette/registry.hpp"
#include "src/graphics/2d/rendering/runtime.hpp"
#include "src/core/runtime/state.hpp"
#include "src/hal/vdp1/vdp1.hpp"
#include "src/graphics/vdp1/projected.hpp"

sat_result_t saturn::internal::draw_projected_program(const sat_quad2_t& quad,
    const sat_vdp1_projected_program_t& program) {
    SAT_TRY(saturn::core::require_initialized());
    if (!program.texture) return SAT_ERR_INVALID_ARG;
    return saturn::hal::vdp1::push_projected_program(quad,program.command,*program.texture);
}

sat_result_t saturn::internal::draw_projected_sprite(const sat_quad2_t& quad,
    const sat_vdp1_texture_t& texture, uint16_t flags) {
    SAT_TRY(saturn::core::require_initialized());
    return saturn::hal::vdp1::push_projected_sprite(quad, texture, flags);
}

extern "C" sat_result_t sat_tex_upload_indexed8(
    sat_vdp1_texture_t* out_texture,
    const uint8_t* pixels,
    uint16_t width,
    uint16_t height,
    const uint16_t* palette_rgb555,
    uint16_t palette_index
) {
    using namespace saturn::core;
    sat_result_t st = require_initialized();
    if (st != SAT_OK) {
        return st;
    }
    if (out_texture == nullptr || pixels == nullptr || palette_rgb555 == nullptr) {
        return SAT_ERR_INVALID_ARG;
    }
    st = validate_palette_bank(palette_index);
    if (st != SAT_OK) {
        return st;
    }
    st = validate_indexed8_texture_dims(width, height);
    if (st != SAT_OK) {
        return st;
    }
    st = palette_claim_external(g_palette_registry, static_cast<uint16_t>(palette_index * 256u), 256u);
    if (st != SAT_OK) {
        return st;
    }

    st = saturn::hal::vdp1::upload_palette(palette_rgb555, palette_index);
    if (st != SAT_OK) {
        return st;
    }

    uint16_t srca = 0;
    st = saturn::hal::vdp1::upload_texture_indexed8(pixels, width, height, &srca);
    if (st != SAT_OK) {
        return st;
    }

    out_texture->srca = srca;
    out_texture->width = width;
    out_texture->height = height;
    out_texture->palette = palette_index;
    out_texture->valid = 1;
    out_texture->format = SAT_VDP1_TEXTURE_INDEXED8;
    return SAT_OK;
}

extern "C" sat_result_t sat_palette_upload_indexed8(
    const uint16_t* palette_rgb555,
    uint16_t palette_index
) {
    using namespace saturn::core;
    sat_result_t st = require_initialized();
    if (st != SAT_OK) {
        return st;
    }
    if (palette_rgb555 == nullptr) {
        return SAT_ERR_INVALID_ARG;
    }
    st = validate_palette_bank(palette_index);
    if (st != SAT_OK) {
        return st;
    }
    st = palette_claim_external(g_palette_registry, static_cast<uint16_t>(palette_index * 256u), 256u);
    if (st != SAT_OK) {
        return st;
    }
    return saturn::hal::vdp1::upload_palette(palette_rgb555, palette_index);
}

extern "C" sat_result_t sat_tex_upload_indexed8_pixels(
    sat_vdp1_texture_t* out_texture,
    const uint8_t* pixels,
    uint16_t width,
    uint16_t height,
    uint16_t palette_index
) {
    using namespace saturn::core;
    sat_result_t st = require_initialized();
    if (st != SAT_OK) {
        return st;
    }
    if (out_texture == nullptr || pixels == nullptr) {
        return SAT_ERR_INVALID_ARG;
    }
    st = validate_palette_bank(palette_index);
    if (st != SAT_OK) {
        return st;
    }
    st = validate_indexed8_texture_dims(width, height);
    if (st != SAT_OK) {
        return st;
    }
    st = palette_claim_external(g_palette_registry, static_cast<uint16_t>(palette_index * 256u), 256u);
    if (st != SAT_OK) {
        return st;
    }

    uint16_t srca = 0;
    st = saturn::hal::vdp1::upload_texture_indexed8(pixels, width, height, &srca);
    if (st != SAT_OK) {
        return st;
    }

    out_texture->srca = srca;
    out_texture->width = width;
    out_texture->height = height;
    out_texture->palette = palette_index;
    out_texture->valid = 1;
    out_texture->format = SAT_VDP1_TEXTURE_INDEXED8;
    return SAT_OK;
}

extern "C" sat_result_t sat_vdp1_vram_reserve(uint32_t bytes, uint32_t* out_offset) {
    SAT_TRY(saturn::core::require_initialized());
    return saturn::hal::vdp1::reserve_texture_region(bytes, out_offset);
}

extern "C" uint32_t sat_vdp1_vram_free_bytes(void) {
    return saturn::hal::vdp1::texture_arena_free_bytes();
}

extern "C" volatile void* sat_vdp1_vram_address(uint32_t offset, uint32_t bytes) {
    if (saturn::core::require_initialized() != SAT_OK) return nullptr;
    return saturn::hal::vdp1::texture_region_address(offset, bytes);
}

extern "C" sat_result_t sat_vdp1_vram_write(uint32_t offset, const void* src, uint32_t bytes) {
    SAT_TRY(saturn::core::require_initialized());
    return saturn::hal::vdp1::write_texture_region(offset, src, bytes);
}

extern "C" sat_result_t sat_vdp1_upload_lut(const uint16_t* lut_rgb555, uint16_t* out_lut) {
    SAT_TRY(saturn::core::require_initialized());
    if (lut_rgb555 == nullptr || out_lut == nullptr) return SAT_ERR_INVALID_ARG;
    return saturn::hal::vdp1::upload_lut(lut_rgb555, out_lut);
}

extern "C" sat_result_t sat_tex_upload_lut4_pixels(
    sat_vdp1_texture_t* out_texture,
    const uint8_t* pixels,
    uint16_t width,
    uint16_t height,
    uint16_t lut
) {
    using namespace saturn::core;
    SAT_TRY(require_initialized());
    /* A table can never sit at VRAM 0 (the command list starts there). */
    if (out_texture == nullptr || pixels == nullptr || lut == 0u) return SAT_ERR_INVALID_ARG;
    SAT_TRY(validate_indexed8_texture_dims(width, height));
    uint16_t srca = 0;
    SAT_TRY(saturn::hal::vdp1::upload_texture_lut4(pixels, width, height, &srca));
    out_texture->srca = srca;
    out_texture->width = width;
    out_texture->height = height;
    out_texture->palette = lut;
    out_texture->valid = 1;
    out_texture->format = SAT_VDP1_TEXTURE_LUT4;
    return SAT_OK;
}

extern "C" sat_result_t sat_vdp1_reserve_overlay_commands(uint16_t count) {
    SAT_TRY(saturn::core::require_initialized());
    return saturn::hal::vdp1::reserve_overlay_commands(count);
}

extern "C" sat_result_t sat_vdp1_command_stats(
    sat_vdp1_command_stats_t* out) {
    SAT_TRY(saturn::core::require_initialized());
    if (out == nullptr) return SAT_ERR_INVALID_ARG;
    bool overlay_pass = false;
    saturn::hal::vdp1::command_stats(
        out->used, out->capacity, out->overlay_reserved, overlay_pass);
    out->overlay_pass = overlay_pass ? 1u : 0u;
    out->reserved = 0u;
    return SAT_OK;
}

extern "C" sat_result_t sat_vdp1_frame_stats(sat_vdp1_frame_stats_t* out) {
    SAT_TRY(saturn::core::require_initialized());
    if (out == nullptr) return SAT_ERR_INVALID_ARG;
    out->late_swaps = saturn::hal::vdp1::late_swaps();
    out->draw_waits = saturn::hal::vdp1::draw_waits();
    out->draw_timeouts = saturn::hal::vdp1::draw_timeouts();
    return SAT_OK;
}

extern "C" uint32_t sat_vdp1_list_serial(void) {
    return saturn::hal::vdp1::list_serial();
}

extern "C" sat_result_t sat_vdp1_set_swap_handler(sat_vdp1_swap_handler_t handler, void* user) {
    SAT_TRY(saturn::core::require_initialized());
    saturn::hal::vdp1::set_swap_handler(handler, user);
    return SAT_OK;
}

extern "C" sat_result_t sat_vdp1_set_min_swap_fields(uint8_t fields) {
    SAT_TRY(saturn::core::require_initialized());
    if (fields < 1u || fields > 4u) return SAT_ERR_INVALID_ARG;
    saturn::hal::vdp1::set_min_swap_fields(fields);
    return SAT_OK;
}

extern "C" uint8_t sat_vdp1_min_swap_fields(void) {
    return saturn::hal::vdp1::min_swap_fields();
}

extern "C" sat_result_t sat_vdp1_set_swap_commits_vdp2(uint8_t enable) {
    SAT_TRY(saturn::core::require_initialized());
    if (enable > 1u) return SAT_ERR_INVALID_ARG;
    saturn::hal::vdp1::set_swap_commits_vdp2(enable != 0u);
    return SAT_OK;
}

extern "C" sat_result_t sat_vdp1_wait_swap_requested(void) {
    SAT_TRY(saturn::core::require_initialized());
    saturn::hal::vdp1::wait_swap_requested();
    return SAT_OK;
}

extern "C" sat_result_t sat_vdp1_command_checkpoint(
    sat_vdp1_command_checkpoint_t* out) {
    SAT_TRY(saturn::core::require_initialized());
    return saturn::hal::vdp1::command_checkpoint(out);
}

extern "C" sat_result_t sat_vdp1_command_rollback(
    const sat_vdp1_command_checkpoint_t* checkpoint) {
    SAT_TRY(saturn::core::require_initialized());
    return saturn::hal::vdp1::command_rollback(checkpoint);
}

#if SAT_NATIVE_SCENE_COMMANDS
extern "C" sat_result_t sat_vdp1_command_batch_reserve(uint16_t capacity,sat_vdp1_command_batch_t* out) {
    SAT_TRY(saturn::core::require_initialized());
    return saturn::hal::vdp1::command_batch_reserve(capacity,out);
}
extern "C" sat_result_t sat_vdp1_command_batch_link(sat_vdp1_command_batch_t* batch,uint16_t index) {
    return saturn::hal::vdp1::command_batch_link(batch,index);
}
extern "C" sat_result_t sat_vdp1_command_batch_finish(sat_vdp1_command_batch_t* batch) {
    return saturn::hal::vdp1::command_batch_finish(batch);
}
extern "C" sat_result_t sat_vdp1_command_batch_cancel(sat_vdp1_command_batch_t* batch) {
    return saturn::hal::vdp1::command_batch_cancel(batch);
}
#endif

extern "C" sat_result_t sat_vdp1_overlay_begin(void) {
    SAT_TRY(saturn::core::require_initialized());
    return saturn::hal::vdp1::begin_overlay_pass();
}

extern "C" sat_result_t sat_vdp1_set_user_clip(int16_t x0, int16_t y0, int16_t x1, int16_t y1) {
    using namespace saturn::core;
    SAT_TRY(require_initialized());
    Vdp1UserClipRect r = {};
    if (!clamp_user_clip(x0, y0, x1, y1, g_state.config.width, g_state.config.height, &r)) {
        return SAT_ERR_INVALID_ARG;
    }
    SAT_TRY(saturn::hal::vdp1::push_user_clip({r.x0, r.y0, r.x1, r.y1}));
    /* The VDP1 has one user rectangle: render2d's has to be sent again. */
    g_render2d_runtime.clip_dirty = g_render2d_runtime.current.clip_enabled;
    return SAT_OK;
}

extern "C" sat_result_t sat_vdp1_view_begin(uint16_t x, uint16_t y, uint16_t width, uint16_t height) {
    using namespace saturn::core;
    SAT_TRY(require_initialized());
    SAT_TRY(saturn::hal::vdp1::view_begin(x, y, width, height));
    g_render2d_runtime.clip_dirty = g_render2d_runtime.current.clip_enabled;
    return SAT_OK;
}

extern "C" sat_result_t sat_vdp1_view_end(void) {
    SAT_TRY(saturn::core::require_initialized());
    return saturn::hal::vdp1::view_end();
}

extern "C" sat_result_t sat_draw_sprite(const sat_sprite_cmd_t* cmd) {
    using namespace saturn::core;
    sat_result_t st = require_initialized();
    if (st != SAT_OK) {
        return st;
    }

    ResolvedSprite resolved = {};
    st = resolve_sprite_cmd(cmd, &resolved);
    if (st != SAT_OK) {
        return st;
    }

    saturn::hal::vdp1::SpriteRequest req = {};
    req.x = resolved.x;
    req.y = resolved.y;
    req.width = resolved.width;
    req.height = resolved.height;
    req.srca = resolved.srca;
    req.palette = resolved.palette;
    req.flags = resolved.flags;
    req.format = resolved.format;
    req.user_clip = (resolved.flags & SAT_SPRITE_FLAG_USER_CLIP) != 0u;
    return saturn::hal::vdp1::push_sprite(req);
}

extern "C" sat_result_t sat_draw_sprite_screen(
    const sat_vdp1_texture_t* texture,
    int16_t screen_x,
    int16_t screen_y,
    uint16_t width,
    uint16_t height,
    uint16_t palette_override
) {
    using namespace saturn::core;
    sat_result_t st = require_initialized();
    if (st != SAT_OK) {
        return st;
    }
    if (texture == nullptr || texture->valid == 0u) {
        return SAT_ERR_INVALID_ARG;
    }

    const uint16_t vdp1_w = (width != 0u) ? width : texture->width;
    const uint16_t vdp1_h = (height != 0u) ? height : texture->height;
    const sat_video_config_t& cfg = g_state.config;
    const int32_t left = static_cast<int32_t>(screen_x) - static_cast<int32_t>(vdp1_w / 2u);
    const int32_t top = static_cast<int32_t>(screen_y) - static_cast<int32_t>(vdp1_h / 2u);
    const int16_t vdp1_x = saturn::internal::screen_to_native(static_cast<int>(left), cfg.width);
    const int16_t vdp1_y = saturn::internal::screen_to_native(static_cast<int>(top), cfg.height);

    sat_sprite_cmd_t cmd = {
        static_cast<sat_fx16_t>(static_cast<int32_t>(vdp1_x) * SAT_FX16_ONE),
        static_cast<sat_fx16_t>(static_cast<int32_t>(vdp1_y) * SAT_FX16_ONE),
        vdp1_w,
        vdp1_h,
        texture,
        palette_override,
        0
    };
    return sat_draw_sprite(&cmd);
}

extern "C" sat_result_t sat_draw_sprite_scaled(const sat_scaled_sprite_cmd_t* cmd) {
    using namespace saturn::core;
    sat_result_t st = require_initialized();
    if (st != SAT_OK) {
        return st;
    }

    ResolvedScaledSprite resolved = {};
    st = resolve_scaled_sprite_cmd(cmd, &resolved);
    if (st != SAT_OK) {
        return st;
    }

    saturn::hal::vdp1::ScaledSpriteRequest req = {};
    req.x0 = resolved.x0;
    req.y0 = resolved.y0;
    req.x1 = resolved.x1;
    req.y1 = resolved.y1;
    req.width = resolved.width;
    req.height = resolved.height;
    req.srca = resolved.srca;
    req.palette = resolved.palette;
    req.flags = resolved.flags;
    req.format = resolved.format;
    req.user_clip = (resolved.flags & SAT_SPRITE_FLAG_USER_CLIP) != 0u;
    return saturn::hal::vdp1::push_scaled_sprite(req);
}

extern "C" sat_result_t sat_draw_sprite_scaled_screen(
    const sat_vdp1_texture_t* texture,
    int16_t screen_x,
    int16_t screen_y,
    uint16_t draw_width,
    uint16_t draw_height,
    uint16_t palette_override
) {
    using namespace saturn::core;
    const sat_result_t st = require_initialized();
    if (st != SAT_OK) {
        return st;
    }
    if (texture == nullptr || texture->valid == 0u || draw_width == 0u || draw_height == 0u) {
        return SAT_ERR_INVALID_ARG;
    }

    const sat_video_config_t& cfg = g_state.config;
    const int32_t left = static_cast<int32_t>(screen_x) - static_cast<int32_t>(draw_width / 2u);
    const int32_t top = static_cast<int32_t>(screen_y) - static_cast<int32_t>(draw_height / 2u);

    /* The request sat_draw_sprite_scaled would build, without its second
     * initialization check and the command/resolved copies: HUDs call this
     * dozens of times an image. */
    saturn::hal::vdp1::ScaledSpriteRequest req = {};
    req.x0 = saturn::internal::screen_to_native(static_cast<int>(left), cfg.width);
    req.y0 = saturn::internal::screen_to_native(static_cast<int>(top), cfg.height);
    req.x1 = static_cast<int16_t>(req.x0 + static_cast<int16_t>(draw_width) - 1);
    req.y1 = static_cast<int16_t>(req.y0 + static_cast<int16_t>(draw_height) - 1);
    req.width = texture->width;
    req.height = texture->height;
    req.srca = texture->srca;
    req.palette = palette_override != 0u ? palette_override : texture->palette;
    req.flags = 0;
    req.format = texture->format;
    req.user_clip = false;
    return saturn::hal::vdp1::push_scaled_sprite(req);
}

static sat_result_t draw_distorted_impl(const sat_distorted_sprite_cmd_t* cmd,const uint16_t* gouraud) {
    using namespace saturn::core;
    sat_result_t st = require_initialized();
    if (st != SAT_OK) {
        return st;
    }

    ResolvedDistortedSprite resolved = {};
    st = resolve_distorted_sprite_cmd(cmd, &resolved);
    if (st != SAT_OK) {
        return st;
    }

    saturn::hal::vdp1::DistortedSpriteRequest req = {};
    for (int i = 0; i < 4; ++i) {
        req.x[i] = resolved.x[i];
        req.y[i] = resolved.y[i];
    }
    req.width = resolved.width;
    req.height = resolved.height;
    req.srca = resolved.srca;
    req.palette = resolved.palette;
    req.flags = resolved.flags;
    req.format = resolved.format;
    req.user_clip = (resolved.flags & SAT_SPRITE_FLAG_USER_CLIP) != 0u;
    return gouraud?saturn::hal::vdp1::push_distorted_sprite_gouraud(req,gouraud)
        :saturn::hal::vdp1::push_distorted_sprite(req);
}
extern "C" sat_result_t sat_draw_sprite_distorted(const sat_distorted_sprite_cmd_t* cmd) {
    return draw_distorted_impl(cmd,nullptr);
}
extern "C" sat_result_t sat_draw_sprite_distorted_gouraud(const sat_distorted_sprite_cmd_t* cmd,const uint16_t gouraud[4]) {
    if(!gouraud)return SAT_ERR_INVALID_ARG;
    return draw_distorted_impl(cmd,gouraud);
}

extern "C" sat_result_t sat_vdp1_draw_polygon(const sat_polygon_cmd_t* cmd) {
    using namespace saturn::core;
    sat_result_t st = require_initialized();
    if (st != SAT_OK) {
        return st;
    }
    if (cmd == nullptr) {
        return SAT_ERR_INVALID_ARG;
    }

    saturn::hal::vdp1::PolygonRequest req = {};
    req.xa = cmd->x[0];
    req.ya = cmd->y[0];
    req.xb = cmd->x[1];
    req.yb = cmd->y[1];
    req.xc = cmd->x[2];
    req.yc = cmd->y[2];
    req.xd = cmd->x[3];
    req.yd = cmd->y[3];
    req.color = cmd->color;
    req.flags = cmd->flags;
    return saturn::hal::vdp1::push_polygon(req);
}

extern "C" sat_result_t sat_vdp1_draw_polyline(const sat_polygon_cmd_t* cmd) {
    using namespace saturn::core;
    sat_result_t st = require_initialized();
    if (st != SAT_OK) {
        return st;
    }
    if (cmd == nullptr) {
        return SAT_ERR_INVALID_ARG;
    }

    saturn::hal::vdp1::PolygonRequest req = {};
    req.xa = cmd->x[0];
    req.ya = cmd->y[0];
    req.xb = cmd->x[1];
    req.yb = cmd->y[1];
    req.xc = cmd->x[2];
    req.yc = cmd->y[2];
    req.xd = cmd->x[3];
    req.yd = cmd->y[3];
    req.color = cmd->color;
    req.flags = cmd->flags;
    return saturn::hal::vdp1::push_polyline(req);
}

extern "C" sat_result_t sat_vdp1_draw_line(const sat_line_cmd_t* cmd) {
    using namespace saturn::core;
    sat_result_t st = require_initialized();
    if (st != SAT_OK) {
        return st;
    }
    if (cmd == nullptr) {
        return SAT_ERR_INVALID_ARG;
    }

    saturn::hal::vdp1::LineRequest req = {};
    req.x0 = cmd->x0;
    req.y0 = cmd->y0;
    req.x1 = cmd->x1;
    req.y1 = cmd->y1;
    req.color = cmd->color;
    req.flags = cmd->flags;
    return saturn::hal::vdp1::push_line(req);
}

namespace {

saturn::hal::vdp1::PolygonRequest polygon_request(const sat_polygon_cmd_t* cmd) {
    saturn::hal::vdp1::PolygonRequest req = {};
    req.xa = cmd->x[0];
    req.ya = cmd->y[0];
    req.xb = cmd->x[1];
    req.yb = cmd->y[1];
    req.xc = cmd->x[2];
    req.yc = cmd->y[2];
    req.xd = cmd->x[3];
    req.yd = cmd->y[3];
    req.color = cmd->color;
    req.flags = cmd->flags;
    return req;
}

}  // namespace

extern "C" sat_result_t sat_vdp1_draw_polygon_gouraud(
    const sat_polygon_cmd_t* cmd,
    const uint16_t gouraud[4]
) {
    sat_result_t st = saturn::core::require_initialized();
    if (st != SAT_OK) {
        return st;
    }
    if (cmd == nullptr || gouraud == nullptr) {
        return SAT_ERR_INVALID_ARG;
    }
    return saturn::hal::vdp1::push_polygon_gouraud(polygon_request(cmd), gouraud);
}

extern "C" sat_result_t sat_vdp1_draw_polyline_gouraud(
    const sat_polygon_cmd_t* cmd,
    const uint16_t gouraud[4]
) {
    sat_result_t st = saturn::core::require_initialized();
    if (st != SAT_OK) {
        return st;
    }
    if (cmd == nullptr || gouraud == nullptr) {
        return SAT_ERR_INVALID_ARG;
    }
    return saturn::hal::vdp1::push_polyline_gouraud(polygon_request(cmd), gouraud);
}

extern "C" sat_result_t sat_vdp1_draw_line_gouraud(const sat_line_cmd_t* cmd, const uint16_t gouraud[2]) {
    sat_result_t st = saturn::core::require_initialized();
    if (st != SAT_OK) {
        return st;
    }
    if (cmd == nullptr || gouraud == nullptr) {
        return SAT_ERR_INVALID_ARG;
    }
    saturn::hal::vdp1::LineRequest req = {};
    req.x0 = cmd->x0;
    req.y0 = cmd->y0;
    req.x1 = cmd->x1;
    req.y1 = cmd->y1;
    req.color = cmd->color;
    req.flags = cmd->flags;
    return saturn::hal::vdp1::push_line_gouraud(req, gouraud);
}
