#ifndef SATURN_VDP1_H
#define SATURN_VDP1_H

#include <stdint.h>

#include "saturn/core.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ------------------------------------------------------------------ */
/* Native VDP1 texture                                                */
/* ------------------------------------------------------------------ */
/* Hardware-facing representation. srca is a VDP1 VRAM character address and
 * palette is a CRAM bank. Game-facing/runtime texture APIs must not expose
 * this structure. */
/* Character pattern formats.
 *
 * INDEXED8: one byte per texel, a color bank (`palette`) in VDP2 CRAM.
 * LUT4: four bits per texel, leftmost texel in the high nibble, looked up in
 *   a 16-entry RGB555 table in VDP1 VRAM (`palette` holds the table address
 *   / 8, as CMDCOLR takes it). Half the VRAM of INDEXED8, a palette per
 *   texture instead of a shared bank, and the texels reach the framebuffer
 *   as RGB codes. */
#define SAT_VDP1_TEXTURE_INDEXED8 0u
#define SAT_VDP1_TEXTURE_LUT4 1u

typedef struct sat_vdp1_texture {
    uint16_t srca;
    uint16_t width;
    uint16_t height;
    uint16_t palette;
    uint16_t valid;
    uint16_t format; /* SAT_VDP1_TEXTURE_INDEXED8 (0) or SAT_VDP1_TEXTURE_LUT4 */
} sat_vdp1_texture_t;

/* Opaque immutable command prefix produced by the scene material compiler.
 * Six native header words; XY and final GRDA/PAD words are emitted per face.
 * command[1] (the link, written per face) holds the Gouraud form of command[2]. */
typedef struct sat_vdp1_projected_program {
    uint16_t command[6];
    const sat_vdp1_texture_t* texture;
} sat_vdp1_projected_program_t;


/* Sprite flags                                                        */
#define SAT_SPRITE_FLAG_OPAQUE 0x0001u
/* CMDPMOD bit 8: checkerboard 50% coverage, not an alpha blend. */
#define SAT_SPRITE_FLAG_MESH 0x0002u
/* CMDPMOD color calculation 011B: (RGB source + RGB framebuffer)/2.
 * The pre-existing framebuffer pixel must have MSB=1. On an empty/VDP2-only
 * background this mode REPLACES the pixel; it does NOT blend with VDP2.
 * Supported on RGB-coded polygons, lines and Gouraud polygons, not INDEX8
 * palette sprites. VDP1 color calculation has substantial rendering cost. */
#define SAT_SPRITE_FLAG_HALF_TRANSPARENT 0x0004u
/* CMDPMOD color calculation 010B: halves RGB source brightness, without
 * mixing with the underlying framebuffer. */
#define SAT_SPRITE_FLAG_HALF_LUMINANCE 0x0008u
/* CMDPMOD color calculation 001B (shadow), for sprites: the sprite draws
 * nothing itself; every framebuffer pixel under one of its opaque texels
 * is halved in brightness -- if that pixel is RGB (MSB 1). Palette pixels
 * and empty (VDP2-only) pixels are left as they are. */
#define SAT_SPRITE_FLAG_SHADOW 0x0010u
/* Sprite commands only (normal, scaled, distorted): the texture is read
 * mirrored left-right / top-bottom by the VDP1 itself (CMDCTRL Dir bits),
 * so one pattern in VRAM serves every orientation. */
#define SAT_SPRITE_FLAG_FLIP_H 0x0020u
#define SAT_SPRITE_FLAG_FLIP_V 0x0040u
/* Sprite commands only (normal, scaled, distorted): pixels outside the
 * rectangle of the last sat_vdp1_set_user_clip are not drawn (CMDPMOD
 * Clip=1, Cmod=0). Without a rectangle set this frame the VDP1 uses
 * whatever an earlier command list left, so set one first. */
#define SAT_SPRITE_FLAG_USER_CLIP 0x0080u
/* CMDPMOD bit 15 (MON, VDP1 manual 6.38): instead of writing the texture's
 * colour, set bit 15 of the pixels already in the frame buffer where the
 * texture is opaque. With VDP2 sprite type 2-7 this turns a palette dot into
 * a VDP2 MSB shadow: a non-zero lower 15 bits is a sprite shadow (the sprite
 * itself is darkened), all-zero lower bits is a transparent shadow (the
 * selected scroll/back screen is darkened). Draw the normal sprite first,
 * then this pass over the same shape. Palette (INDEXED8) textures only; the
 * manual says MSB-on cannot be combined with VDP1 colour calculation. */
#define SAT_SPRITE_FLAG_MSB_ON 0x0100u
/* Sprite commands only (normal, scaled, distorted): CMDPMOD bit 12, HSS
 * (VDP1 manual 6.31). A line drawn at less than 1:1 reads only the even
 * texels of the source (FBCR EOS=0), so the VDP1 no longer steps through
 * texels it then overwrites: a large texture on a small face costs about
 * what a texture matched to its size does. Thin features one texel wide
 * may drop out while shrunk. */
#define SAT_SPRITE_FLAG_HIGH_SPEED_SHRINK 0x0200u

/* ------------------------------------------------------------------ */
/* Sprite command                                                      */
/* ------------------------------------------------------------------ */
typedef struct sat_sprite_cmd {
    sat_fx16_t x;
    sat_fx16_t y;
    uint16_t width;
    uint16_t height;
    const sat_vdp1_texture_t* texture;
    uint16_t palette_override;
    uint16_t flags;
} sat_sprite_cmd_t;

typedef struct sat_scaled_sprite_cmd {
    int16_t x0;
    int16_t y0;
    int16_t x1;
    int16_t y1;
    const sat_vdp1_texture_t* texture;
    uint16_t palette_override;
    uint16_t flags;
} sat_scaled_sprite_cmd_t;

typedef struct sat_distorted_sprite_cmd {
    int16_t x[4];
    int16_t y[4];
    const sat_vdp1_texture_t* texture;
    uint16_t palette_override;
    uint16_t flags;
} sat_distorted_sprite_cmd_t;

typedef struct sat_polygon_cmd {
    int16_t x[4];
    int16_t y[4];
    uint16_t color;
    uint16_t flags;
} sat_polygon_cmd_t;

typedef struct sat_line_cmd {
    int16_t x0, y0;
    int16_t x1, y1;
    uint16_t color;
    uint16_t flags;
} sat_line_cmd_t;

/* Native command APIs intentionally carry the VDP1 prefix. High-level
 * screen/world-space shapes live in render2d.h and use sat_color_t/Camera2D. */

sat_result_t sat_tex_upload_indexed8(
    sat_vdp1_texture_t* out_texture,
    const uint8_t* pixels,
    uint16_t width,
    uint16_t height,
    const uint16_t* palette_rgb555,
    uint16_t palette_index
);

sat_result_t sat_palette_upload_indexed8(
    const uint16_t* palette_rgb555,
    uint16_t palette_index
);

sat_result_t sat_tex_upload_indexed8_pixels(
    sat_vdp1_texture_t* out_texture,
    const uint8_t* pixels,
    uint16_t width,
    uint16_t height,
    uint16_t palette_index
);

/* Uploads a 16-entry RGB555 color lookup table to VDP1 VRAM and returns its
 * CMDCOLR handle for sat_tex_upload_lut4_pixels. Entries are written to the
 * framebuffer as-is: give them the RGB bit (0x8000) to mix with color-bank
 * sprites. Tables may be shared by any number of LUT4 textures. */
sat_result_t sat_vdp1_upload_lut(const uint16_t* lut_rgb555, uint16_t* out_lut);

/* Uploads a LUT4 character pattern: width * height / 2 bytes, two texels per
 * byte with the leftmost in the high nibble. `lut` is a handle returned by
 * sat_vdp1_upload_lut. Width is a multiple of 8 as for INDEXED8. */
sat_result_t sat_tex_upload_lut4_pixels(
    sat_vdp1_texture_t* out_texture,
    const uint8_t* pixels,
    uint16_t width,
    uint16_t height,
    uint16_t lut
);

/* Streamed texture VRAM. The upload calls above allocate from a one-way
 * arena: right for assets that live all game, wrong for a world that pages
 * cells in and out and wants fixed VDP1 slots for their textures, rewritten
 * as the cells change. sat_vdp1_vram_reserve takes `bytes` from the same
 * arena once (8-byte aligned; it is released only by the next sat_init) and
 * returns its VDP1 VRAM byte offset, so a pattern at byte `o` of the region
 * has srca (offset + o) / 8: fill a sat_vdp1_texture_t with it yourself. */
sat_result_t sat_vdp1_vram_reserve(uint32_t bytes, uint32_t* out_offset);

/* Copies `bytes` from `src` (any readable memory, the RAM cart included) to
 * reserved texture VRAM at byte `offset`. It first waits for the VDP1 to
 * finish the last submitted command list, so a pattern that list still reads
 * is never overwritten mid-draw: call it where the frame waits anyway, e.g.
 * just before sat_end_frame. A range outside the texture arena that has been
 * reserved or uploaded so far is refused with SAT_ERR_INVALID_ARG, nothing
 * written; SAT_ERR_TIMEOUT if the VDP1 never finished. */
sat_result_t sat_vdp1_vram_write(uint32_t offset, const void* src, uint32_t bytes);

/* The CPU address of `bytes` of reserved texture VRAM at byte `offset`, or
 * NULL when the range is not inside the arena reserved or uploaded so far.
 * Writes through it do not wait for the VDP1: the list it is drawing may
 * read old and new data alike. Use it for data that tolerates that and is
 * rewritten often, such as Gouraud tables relit every image; prefer
 * sat_vdp1_vram_write otherwise. Either CPU may write (the region is not
 * cached). */
volatile void* sat_vdp1_vram_address(uint32_t offset, uint32_t bytes);

/* Texture VRAM still untouched past the arena's cursor, in bytes: what later
 * uploads and reservations can take without reusing a freed span. */
uint32_t sat_vdp1_vram_free_bytes(void);

/* Call immediately after sat_begin_frame to reserve command-list slots for
 * an overlay/HUD drawn AFTER the world. In the world pass the shared VDP1
 * writer enforces this reservation for every sprite/polygon/line command;
 * SAT_ERR_CAPACITY then means world budget exhausted, NOT that HUD was lost.
 * Begin the final overlay pass just before issuing HUD commands; reservations
 * then become drawable slots. The END command is always reserved separately.
 *
 * The overlay pass is irreversible until the next sat_begin_frame. This is a
 * command-list budget, not a GPU raster-time guarantee. Callers must handle a
 * world draw returning SAT_ERR_CAPACITY without aborting the HUD pass. */
sat_result_t sat_vdp1_reserve_overlay_commands(uint16_t count);
sat_result_t sat_vdp1_overlay_begin(void);

/* Command-list occupancy, for debug overlays and capacity tuning.
 *
 * Running out of commands is the one failure a well-behaved caller is
 * expected to swallow -- draw calls return SAT_ERR_CAPACITY and decorations
 * are optional -- which also makes it invisible. A frame that silently stops
 * drawing part of a character looks like a clipping or animation bug, and
 * there is no way to tell from outside without this. `used` counts commands
 * issued this frame, excluding the END terminator; `overlay_reserved` is the
 * quota still withheld from the world pass. */
typedef struct sat_vdp1_command_stats {
    uint16_t used;
    uint16_t capacity;
    uint16_t overlay_reserved;
    uint8_t overlay_pass;
    uint8_t reserved;
} sat_vdp1_command_stats_t;

sat_result_t sat_vdp1_command_stats(sat_vdp1_command_stats_t* out);

/* Frame pacing counters since sat_init, for debug overlays and harnesses.
 * `late_swaps`: VBlanks at which a SAT_VDP1_FRAME_ON_SUBMIT list had not
 * ended, so the previous picture stayed up a field longer. `draw_waits` /
 * `draw_timeouts`: times the CPU waited for the VDP1 to finish a list (or,
 * in ON_SUBMIT mode, for its swap) before reusing its VRAM, and gave up. */
typedef struct sat_vdp1_frame_stats {
    uint32_t late_swaps;
    uint32_t draw_waits;
    uint32_t draw_timeouts;
} sat_vdp1_frame_stats_t;

sat_result_t sat_vdp1_frame_stats(sat_vdp1_frame_stats_t* out);

/* Lists handed to the VDP1 since sat_init: sat_end_frame's list is the value
 * read right after it. */
uint32_t sat_vdp1_list_serial(void);

/* SAT_VDP1_FRAME_ON_SUBMIT: called in the VBlank in which the framebuffer
 * change that shows list `serial` is asked for, so VDP2 VRAM written there
 * appears with that list's sprites, without the CPU waiting for the list to
 * end. Not called for the first list after entering ON_SUBMIT mode, whose
 * change goes out with it. It runs in the VBlank-IN interrupt or inside a
 * library wait, possibly while the program is between two library calls:
 * keep it short and write VRAM with the CPU only (no SCU-DMA, no library
 * calls). NULL removes it. */
typedef void (*sat_vdp1_swap_handler_t)(uint32_t serial, void* user);
sat_result_t sat_vdp1_set_swap_handler(sat_vdp1_swap_handler_t handler, void* user);

/* SAT_VDP1_FRAME_ON_SUBMIT pacing: ask for a list's swap no sooner than
 * `fields` VBlanks (1..4, default 1) after the previous one was asked for, so
 * a program that can run faster than its target shows every picture for the
 * same time: 2 gives a steady 30 Hz on NTSC instead of a mix of one- and
 * two-field pictures. Fields held only by this interval are not late_swaps.
 * Unlike a sat_wait_vblank at the top of the loop, the CPU is not held: it
 * builds the next list while the VDP1 draws and the swap waits. Reset to 1
 * by sat_init. SAT_ERR_INVALID_ARG outside 1..4. */
sat_result_t sat_vdp1_set_min_swap_fields(uint8_t fields);
uint8_t sat_vdp1_min_swap_fields(void);

/* SAT_VDP1_FRAME_ON_SUBMIT: with enable 1 the library replays
 * sat_vdp2_layers_commit() itself in the VBlank in which each list's swap is
 * asked for (before the swap handler), so VDP2 scroll, window and priority
 * state appears with that list's sprites without the CPU waiting for the
 * swap. The program can then skip sat_wait_vblank and overlap its next frame
 * with the VDP1's drawing. Contract: the replay uses the VDP2 state as it is
 * at that VBlank, so a list's VDP2 changes must wait until the PREVIOUS
 * list's swap has been asked for: build the commands, call
 * sat_vdp1_wait_swap_requested(), set the VDP2 layer state, then
 * sat_end_frame (which would wait for that swap anyway, so this costs
 * nothing extra). While it is on, layer scroll, zoom and line-scroll,
 * cell-scroll or line-window table changes reach the registers only at that replay or at an
 * explicit sat_vdp2_layers_commit(), even when set inside a VBlank: a program
 * that stops submitting lists must commit them itself, and so must one that
 * turns this off with changes pending. Layer priority and enable are still
 * written at once as well. Off by default and after sat_init; 0 or 1, else
 * SAT_ERR_INVALID_ARG.
 * Height 448 (always AUTO) works the same way: the replay happens in the
 * VBlank before the first of the two fields that show the list. */
sat_result_t sat_vdp1_set_swap_commits_vdp2(uint8_t enable);

/* SAT_VDP1_FRAME_ON_SUBMIT: returns once the last submitted list's swap has
 * been asked for (at once if none is outstanding, or in AUTO mode). Height 448
 * waits until the last list is about to be shown instead. Unlike
 * sat_wait_vblank it never waits for a further VBlank. Bounded like the other
 * VDP1 waits. */
sat_result_t sat_vdp1_wait_swap_requested(void);

/* Transaction on the current frame's STAGED WORK-RAM command list only.
 * Capture before a group of scene draws; on any error, rollback discards
 * every command and Gouraud table appended since the checkpoint, while
 * preserving commands emitted earlier in the frame and the HUD reservation.
 * A checkpoint is valid only within the same not-yet-submitted frame, and
 * only while the overlay-pass/reservation state is unchanged. Uploads to
 * VRAM, framebuffer work already submitted, and external VDP2 register
 * changes CANNOT be rolled back by this command-list operation. */
typedef struct sat_vdp1_command_checkpoint {
    uint32_t frame_serial;
    uint16_t used;
    uint16_t gouraud_tables;
    uint16_t overlay_reserved;
    uint8_t overlay_pass;
    uint8_t reserved;
} sat_vdp1_command_checkpoint_t;

sat_result_t sat_vdp1_command_checkpoint(
    sat_vdp1_command_checkpoint_t* out);
sat_result_t sat_vdp1_command_rollback(
    const sat_vdp1_command_checkpoint_t* checkpoint);

/* Appends a user clipping command (one command-list slot): later commands
 * flagged SAT_SPRITE_FLAG_USER_CLIP draw only inside (x0, y0)-(x1, y1),
 * corners included, in screen dots with (0, 0) at the top left -- the VDP1
 * does not apply local coordinates to clipping. The rectangle is cut to the
 * screen; SAT_ERR_INVALID_ARG if nothing of it is left (nothing appended),
 * SAT_ERR_CAPACITY if the list is full. It holds until the next one, and
 * render2d re-sends its own clip (sat_render2d_set_clip) before its next
 * clipped draw. An affine sprite confined to a box, as hardware sprites
 * without a double-size area are, is drawn as a distorted sprite inside it. */
sat_result_t sat_vdp1_set_user_clip(int16_t x0, int16_t y0, int16_t x1, int16_t y1);

/* A rectangle of the screen that is drawn as a screen of its own, for split
 * screen. Between begin and end (0, 0) is the middle of the rectangle for the
 * centre-relative drawing calls, and nothing drawn leaves it, whatever its
 * flags. Takes two command slots at the start and one at the end, which puts
 * the centre back.
 *
 * The rectangle must lie on the screen, its size a multiple of 2
 * (SAT_ERR_INVALID_ARG). Views do not nest (SAT_ERR_BUSY). Inside one, the
 * calls that take coordinates from the top left of the screen are off by the
 * moved centre, and a user clip of your own is replaced by the view's: draw
 * those after the end. Starting a frame ends an open view. */
sat_result_t sat_vdp1_view_begin(uint16_t x, uint16_t y, uint16_t width, uint16_t height);
sat_result_t sat_vdp1_view_end(void);

sat_result_t sat_draw_sprite(const sat_sprite_cmd_t* cmd);

sat_result_t sat_draw_sprite_screen(
    const sat_vdp1_texture_t* texture,
    int16_t screen_x,
    int16_t screen_y,
    uint16_t width,
    uint16_t height,
    uint16_t palette_override
);

sat_result_t sat_draw_sprite_scaled(const sat_scaled_sprite_cmd_t* cmd);

sat_result_t sat_draw_sprite_scaled_screen(
    const sat_vdp1_texture_t* texture,
    int16_t screen_x,
    int16_t screen_y,
    uint16_t draw_width,
    uint16_t draw_height,
    uint16_t palette_override
);

sat_result_t sat_draw_sprite_distorted(const sat_distorted_sprite_cmd_t* cmd);
/* SEGA VDP1 manual 6.3: Mode-1 LUT4 + RGB CLUT, 16-bit framebuffer.
 * Visible CLUT codes must contain RGB colors; code zero may be transparent. */
sat_result_t sat_draw_sprite_distorted_gouraud(
    const sat_distorted_sprite_cmd_t* cmd, const uint16_t gouraud[4]);
sat_result_t sat_vdp1_draw_polygon(const sat_polygon_cmd_t* cmd);

sat_result_t sat_draw_rect_screen(
    int16_t x,
    int16_t y,
    uint16_t width,
    uint16_t height,
    uint16_t color
);

sat_result_t sat_vdp1_draw_polyline(const sat_polygon_cmd_t* cmd);
sat_result_t sat_vdp1_draw_line(const sat_line_cmd_t* cmd);

#define SAT_GOURAUD_NEUTRAL ((uint16_t)0x4210u)

static inline uint16_t sat_gouraud_rgb(int dr, int dg, int db) {
    int r = dr + 16;
    int g = dg + 16;
    int b = db + 16;
    r = (r < 0) ? 0 : ((r > 31) ? 31 : r);
    g = (g < 0) ? 0 : ((g > 31) ? 31 : g);
    b = (b < 0) ? 0 : ((b > 31) ? 31 : b);
    return (uint16_t)((b << 10) | (g << 5) | r);
}

static inline uint16_t sat_gouraud_grey(int d) {
    return sat_gouraud_rgb(d, d, d);
}

sat_result_t sat_vdp1_draw_polygon_gouraud(const sat_polygon_cmd_t* cmd, const uint16_t gouraud[4]);
sat_result_t sat_vdp1_draw_polyline_gouraud(const sat_polygon_cmd_t* cmd, const uint16_t gouraud[4]);
sat_result_t sat_vdp1_draw_line_gouraud(const sat_line_cmd_t* cmd, const uint16_t gouraud[2]);

#ifdef __cplusplus
}
#endif

#endif /* SATURN_VDP1_H */
