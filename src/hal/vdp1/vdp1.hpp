#ifndef SATURN_HAL_VDP1_HPP
#define SATURN_HAL_VDP1_HPP

#include <stdint.h>

#include "saturn/core.h"
#include "saturn/fx_compositor.h"
#include "saturn/sprite_batch.h"
#include "saturn/vdp1.h"
#include "saturn/render3d.h"
#include "saturn/vdp1_command_batch.h"
#include "src/hal/vdp1/color_bank.hpp"

namespace saturn::hal::vdp1 {

using Command = sat_vdp1_native_command_t;

struct SpriteRequest {
    int16_t x;
    int16_t y;
    uint16_t width;
    uint16_t height;
    uint16_t srca;
    uint16_t palette;
    uint16_t flags;
    uint16_t format;
    bool user_clip;
};

struct ScaledSpriteRequest {
    int16_t x0, y0;
    int16_t x1, y1;
    uint16_t width;
    uint16_t height;
    uint16_t srca;
    uint16_t palette;
    uint16_t flags;
    uint16_t format;
    bool user_clip;
};

struct DistortedSpriteRequest {
    int16_t x[4];
    int16_t y[4];
    uint16_t width;
    uint16_t height;
    uint16_t srca;
    uint16_t palette;
    uint16_t flags;
    uint16_t format;
    bool user_clip;
};

struct PolygonRequest {
    int16_t xa, ya;
    int16_t xb, yb;
    int16_t xc, yc;
    int16_t xd, yd;
    uint16_t color;
    uint16_t flags;
    bool user_clip;
};

struct LineRequest {
    int16_t x0, y0;
    int16_t x1, y1;
    uint16_t color;
    uint16_t flags;
    bool user_clip;
};

struct UserClipRequest {
    uint16_t x0, y0;
    uint16_t x1, y1;
};

void init(uint16_t width, uint16_t height, uint16_t clear_color);
void set_clear_color(uint16_t rgb555);
void set_erase_transparent();
void set_erase_enabled(bool enable, uint16_t width, uint16_t height);
/* Rotation-8 framebuffer (512 x 512 x 8 bits); the surface drawn is width x height. */
void set_fb_rotation(uint16_t width, uint16_t height);
bool fb_rotation();
/* SAT_VDP1_FRAME_ON_SUBMIT when true; applied by the next begin_frame. */
void set_frame_mode(bool on_submit);
/* Starts a frame: its command table and Gouraud tables are written in the VRAM bank the VDP1 is not reading. `capacity`
 * limits the table (0: the whole bank, 2048 commands and 2048 Gouraud tables). */
void begin_frame(uint16_t capacity = 0u);
/* The frame's command table (VRAM) and CMDLINK value of command `index` of it; for tests. */
Command* frame_commands();
uint16_t frame_command_link(uint32_t index);
/* Host tests: VDP1 VRAM is this window (512 KiB) instead of the hardware address. Null restores the hardware. */
void set_vram_window(uint8_t* window);
/* Host tests: the VDP1 registers in plain memory. `poll` runs before every COPR read, so a test can model the VDP1
 * over time. Null arguments restore the hardware. */
void set_register_window(volatile uint8_t* vdp1_registers, void (*poll)());
/* Caller-owned frame command-buffer partition: protected overlay quota. */
sat_result_t reserve_overlay_commands(uint16_t count);
sat_result_t command_checkpoint(sat_vdp1_command_checkpoint_t* out);
sat_result_t command_rollback(const sat_vdp1_command_checkpoint_t* checkpoint);
sat_result_t command_batch_reserve(uint16_t capacity,sat_vdp1_command_batch_t* out);
sat_result_t command_batch_link(sat_vdp1_command_batch_t* batch,uint16_t command);
sat_result_t command_batch_finish(sat_vdp1_command_batch_t* batch);
sat_result_t command_batch_cancel(sat_vdp1_command_batch_t* batch);
bool command_batch_pending();
void command_stats(uint16_t& used, uint16_t& capacity,
                   uint16_t& overlay_reserved, bool& overlay_pass);
sat_result_t begin_overlay_pass();
sat_result_t push_user_clip(const UserClipRequest& req);
sat_result_t push_sprite(const SpriteRequest& req);
/* The commands push_sprite would write for each glyph of an ASCII string
 * drawn from the 96 font textures (pen at native x, y), with the same checks
 * in the same order: one call for the string instead of one per glyph. */
sat_result_t push_ascii_text(const sat_vdp1_texture_t* textures, const char* text,
                             int x, int y, int char_spacing,
                             uint16_t palette_override, uint16_t flags);
/* Bulk push of prepared frames (saturn/sprite_batch.h): one pass, no
 * per-sprite validation. Same command words as push_sprite, plus the
 * pre-clipping disable bit for sprites wholly on screen. */
sat_result_t push_sprite_batch(const sat_sprite_frame_t* frames, uint32_t frame_count,
                               const sat_sprite_instance_t* instances, uint32_t count,
                               uint32_t options, sat_sprite_batch_stats_t* stats);

/* The window of sat_sprite_batch_begin/end: command slots of the current list, written by the caller. */
sat_result_t sprite_batch_window_begin(sat_sprite_batch_window_t* win, uint32_t max_commands, uint32_t options);
sat_result_t sprite_batch_window_end(const sat_sprite_batch_window_t* win, sat_sprite_batch_stats_t* stats);
sat_result_t push_scaled_sprite(const ScaledSpriteRequest& req);
sat_result_t push_distorted_sprite(const DistortedSpriteRequest& req);
/* Private static-palette probe, not a managed texture format. The pattern
 * uses an existing resident byte-per-texel upload; caller guarantees all
 * indices fit the requested mode and palette ownership remains live. */
sat_result_t push_color_bank_probe(const sat_quad2_t& quad,
    const sat_vdp1_texture_t& pattern, const sat_vdp2_palette_range_t& range,
    uint16_t flags, bool profile_ok);
sat_result_t push_projected_program(const sat_quad2_t& quad,
    const uint16_t* prefix,const sat_vdp1_texture_t& texture);
/* Storage for the next commands push_projected_program would append and how
 * many of them it would accept before SAT_ERR_CAPACITY. Null when no frame
 * buffer is bound. The caller fills at most `available` records exactly as
 * push_projected_program does, then commits that count. */
Command* projected_program_slots(uint32_t* available);
void commit_projected_programs(uint32_t count);
sat_result_t push_projected_sprite(const sat_quad2_t& quad,
    const sat_vdp1_texture_t& texture, uint16_t flags);
sat_result_t push_distorted_sprite_gouraud(const DistortedSpriteRequest& req, const uint16_t* gouraud);
sat_result_t push_polygon(const PolygonRequest& req);
sat_result_t push_polyline(const PolygonRequest& req);
sat_result_t push_line(const LineRequest& req);
sat_result_t push_polygon_gouraud(const PolygonRequest& req, const uint16_t* gouraud);
sat_result_t push_polyline_gouraud(const PolygonRequest& req, const uint16_t* gouraud);
sat_result_t push_line_gouraud(const LineRequest& req, const uint16_t* gouraud);
void submit();

sat_result_t upload_palette(const uint16_t* palette_rgb555, uint16_t palette_index);

/* Uploads a VDP1 indexed8 character pattern from rows separated by `pitch`
 * bytes. Width is the logical row width and must obey VDP1's multiple-of-8
 * rule; padding bytes are never copied. */
sat_result_t upload_texture_indexed8_pitched(
    const uint8_t* pixels,
    uint16_t width,
    uint16_t height,
    uint16_t pitch,
    uint16_t* out_srca);

sat_result_t upload_texture_indexed8(
    const uint8_t* pixels,
    uint16_t width,
    uint16_t height,
    uint16_t* out_srca);

/* Returns the VRAM of a texture uploaded with upload_texture_indexed8[_pitched]
 * to the arena so a later upload can reuse it. `srca`, `width` and `height` are
 * the values that upload produced and was given. The caller must not draw the
 * texture afterwards; a later upload that reuses the span waits for the VDP1 to
 * finish the last submitted list before overwriting it. */
void release_texture_indexed8(uint16_t srca, uint16_t width, uint16_t height);

/* Allocates and writes a 16-entry color lookup table; *out_colr is the
 * CMDCOLR value (VRAM address / 8, 32-byte aligned, never 0). */
sat_result_t upload_lut(const uint16_t* lut_rgb555, uint16_t* out_colr);

/* Allocates and writes a 4 bits-per-texel character pattern. */
sat_result_t upload_texture_lut4(
    const uint8_t* pixels,
    uint16_t width,
    uint16_t height,
    uint16_t* out_srca);

/* Waits until the VDP1 has finished drawing the last submitted command list
 * (EDSR.CEF), bounded to about two frames; false on timeout. True at once
 * when it is idle or nothing was submitted yet. Call before rewriting VRAM
 * that list may read: the command table (submit() does) or a texture. */
bool wait_draw_end();
/* How often wait_draw_end found drawing in progress, and gave up. */
uint32_t draw_waits();
uint32_t draw_timeouts();
/* Frames submit() dropped because the VDP1 still read the published bank (counted with a draw timeout). */
uint32_t frames_dropped();

/* Called by the SCU VBlank-IN handler: in ON_SUBMIT mode it asks for the
 * framebuffer change once the submitted list has ended. */
void on_vblank_in();
/* VBlank-INs an ON_SUBMIT swap waited through because its list had not
 * ended: fields that kept showing the previous picture. */
uint32_t late_swaps();
/* ON_SUBMIT: called in the VBlank in which the swap of list `serial` (the
 * list_serial() its submit left) is asked for. NULL removes it. */
void set_swap_handler(void (*handler)(uint32_t serial, void* user), void* user);
void set_min_swap_fields(uint8_t fields);
uint8_t min_swap_fields();
void set_swap_commits_vdp2(bool enable);
/* Lists submitted since init. */
uint32_t list_serial();
/* ON_SUBMIT: called by sat_wait_vblank after VBlank-IN; returns once the
 * last list's swap has been asked for (or none is outstanding), in a VBlank,
 * so VDP2 state committed next is shown with that list. */
void wait_swap_requested();
bool held_swap_pending();
sat_result_t hold_next_swap();
sat_result_t wait_held_draw(uint32_t serial);
sat_result_t present_held_swap(uint32_t serial);
sat_result_t wait_presented_swap(uint32_t serial);
sat_result_t append_effect_pass(const sat_vdp1_command_checkpoint_t& first,
    const sat_vdp1_command_checkpoint_t& last, const sat_fx_mask_t* masks, uint16_t mask_count,
    uint8_t& first_row, uint8_t& end_row);

/* Texture VRAM an application streams into itself (sat_vdp1_vram_*):
 * reserve takes an 8-byte aligned span from the upload arena; write copies
 * into [kTextureBase, arena cursor) after the VDP1 finished its last list. */
sat_result_t reserve_texture_region(uint32_t bytes, uint32_t* out_offset);
sat_result_t write_texture_region(uint32_t offset, const void* src, uint32_t bytes);
/* vram() + offset for a range inside the allocated texture arena, else null. */
volatile void* texture_region_address(uint32_t offset, uint32_t bytes);
/* Bytes between the texture arena's cursor and the end of VRAM. */
uint32_t texture_arena_free_bytes();

/* Every check update_texture_indexed8_pitched / _rect perform before
 * writing, without writing: callers preflight a multi-transfer update so it
 * fails before its first write rather than halfway through. */
sat_result_t check_texture_indexed8_update(
    uint16_t srca, uint16_t width, uint16_t height, uint16_t pitch);
sat_result_t check_texture_indexed8_rect(
    uint16_t srca, uint16_t texture_width, uint16_t texture_height, uint16_t pitch,
    uint16_t x, uint16_t y, uint16_t width, uint16_t height);

/* Rewrites an already allocated character pattern in place. The caller must
 * pass the original width/height; the range is checked against the texture
 * arena already allocated by this HAL. */
sat_result_t update_texture_indexed8_pitched(
    uint16_t srca,
    const uint8_t* pixels,
    uint16_t width,
    uint16_t height,
    uint16_t pitch);

/* Rewrites a subrectangle of an existing INDEX8 character pattern without
 * reallocating VRAM. pixels starts at the full source origin. Odd X bounds
 * expand to the adjacent 16-bit word, using the same source for both bytes. */
sat_result_t update_texture_indexed8_rect(
    uint16_t srca, const uint8_t* pixels,
    uint16_t texture_width, uint16_t texture_height, uint16_t pitch,
    uint16_t x, uint16_t y, uint16_t width, uint16_t height);

}  // namespace saturn::hal::vdp1

#endif
