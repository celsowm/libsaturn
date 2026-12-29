#ifndef SATURN_HAL_VDP2_HPP
#define SATURN_HAL_VDP2_HPP

#include <stdint.h>

#include "src/hal/vdp2/compose_logic.hpp"
#include "src/hal/vdp2/nbg_logic.hpp"
#include "src/hal/vdp2/rotation_logic.hpp"
#include "src/hal/vdp2/special_logic.hpp"
#include "src/hal/vdp2/sprite_shadow_logic.hpp"

namespace saturn::hal::vdp2 {

// Screen modes (legacy names: both are RGB555 CRAM modes; see set_cram_mode)
enum ScreenMode {
    SCREEN_MODE_RGB555 = 0x0000,  // CRAM mode 0 (1024 colors)
    SCREEN_MODE_RGB888 = 0x1000   // CRAM mode 1 (2048 entries, MSB color-calc bit)
};

// Character sizes for NBG0
enum CharacterSize {
    CHAR_SIZE_1x1 = 0x00,  // 1x1 character (8x8 pixels)
    CHAR_SIZE_2x2 = 0x01   // 2x2 character (16x16 pixels)
};

// Color modes for NBG0
enum ColorMode {
    COLOR_MODE_16 = 0x00,   // 16 colors (4bpp)
    COLOR_MODE_256 = 0x01,  // 256 colors (8bpp)
    COLOR_MODE_2048 = 0x02, // 2048 colors (16bpp)
    COLOR_MODE_32768 = 0x03, // 32768 colors (16bpp)
    COLOR_MODE_16770000 = 0x04 // 16.7M colors (24bpp)
};

// Basic initialization
void init_ntsc_320x224();
uint16_t read_tvstat();
/* Writes TVMD's HRESO/VRESO/LSMD from a validated mode (see
 * src/hal/video_mode_logic.hpp). Caller has checked PAL and interlace rules
 * and must keep VDP1 in the matching mode. */
void set_video_mode(uint16_t width, uint16_t height, uint8_t interlace);
/* The TVMD value last written (register shadow). */
uint16_t read_tvmd();
/* After init: 320, 352, 640 or 704. 640/704 are the hi-res modes whose
 * VDP1 framebuffer is 8 bits/pixel (sprite type C). Keeps the vertical mode
 * and interlace setting unchanged. */
void set_horizontal_resolution(uint16_t width);
bool hires();
/* The VDP1 framebuffer holds 8 bit palette codes (rotation mode): sprite type C, like hi-res. */
void set_sprite_fb8(bool on);
/* Sprites are 8 bit palette codes on one CRAM bank (hi-res or the rotation framebuffer). */
bool sprite_8bit();
uint16_t sprite_type_bits();
/* The 256-colour CRAM bank hi-res sprite codes index (CRAOFB SPCAOS). */
void set_sprite_palette_bank(uint8_t bank);
/* The CRAM bank (0-7) of screen 0-5 (sat_vdp2_screen_t); replayed by commit_layers(). */
void set_cram_bank(uint8_t screen, uint8_t bank);
/* Writes CRAOFA/CRAOFB from the recorded banks (safe in an interrupt handler). */
void write_cram_banks();

// NBG0 configuration
void configure_nbg0_character(CharacterSize char_size, ColorMode color_mode);
void configure_nbg0_text_layout();
void set_nbg0_map_plane_index(uint16_t plane_index);
uint16_t nbg0_map_plane_index();
void set_nbg0_transparent_code_enabled(bool enabled);
void set_nbg0_scroll(uint16_t x_integer, uint16_t x_fraction, 
                     uint16_t y_integer, uint16_t y_fraction);
void enable_nbg0(bool enable);

// Palette management
void upload_palette(const uint16_t* palette_rgb555, uint16_t count, uint16_t offset = 0);
void upload_palette_4(const uint16_t palette_rgb555[4], uint16_t offset = 0);
void upload_palette_16(const uint16_t palette_rgb555[16], uint16_t offset = 0);

// VBlank synchronization
void wait_vblank_start();
void wait_vblank_end();

// Screen control
void set_screen_mode(ScreenMode mode);
/* CRAM mode 0 or 1 (RAMCTL CRMD): written now and kept by every later RAMCTL
 * write, the commit_layers() replays included. sat_init leaves mode 1. */
void set_cram_mode(uint8_t mode);
uint8_t cram_mode();
void set_display_enable(bool enable);

// Map offset configuration
void set_map_offset(uint16_t offset);
void set_backdrop_color(uint16_t rgb555);
void write_vram_words(uint32_t word_offset, const uint16_t* words, uint32_t word_count);
/* CPU read of VDP2 VRAM, for CRC and diagnostics only. Word offsets count
 * 16-bit words in the 512 KiB VRAM. */
void read_vram_words(uint32_t word_offset, uint16_t* out, uint32_t word_count);
void fill_vram_words(uint32_t word_offset, uint16_t value, uint32_t word_count);

/* ------------------------------------------------------------------ */
/* RBG0 (Rotation Background 0) - Infinite plane support              */
/* ------------------------------------------------------------------ */

// Bitmap size modes for RBG0
enum RBG0BitmapSize {
    RBG0_BITMAP_SIZE_256x256 = 0x00,
    RBG0_BITMAP_SIZE_512x256 = 0x01,
    RBG0_BITMAP_SIZE_1024x256 = 0x02,
    RBG0_BITMAP_SIZE_256x512 = 0x04,
    RBG0_BITMAP_SIZE_512x512 = 0x05,
    RBG0_BITMAP_SIZE_1024x512 = 0x06,
    RBG0_BITMAP_SIZE_1024x1024 = 0x07
};

// Rotation parameter mode
enum RBG0ParamMode {
    RBG0_PARAM_MODE_A = 0x00,  /* Use rotation parameter A */
    RBG0_PARAM_MODE_B = 0x01,  /* Use rotation parameter B */
    RBG0_PARAM_MODE_COEFF = 0x02,  /* Switch via coefficient table */
    RBG0_PARAM_MODE_WINDOW = 0x03  /* Switch via rotation window */
};

// RBG0 initialization
void configure_rbg0_bitmap(RBG0BitmapSize bitmap_size, ColorMode color_mode,
                           uint32_t bitmap_base_word, uint32_t rot_param_base_word);
void enable_rbg0(bool enable);
void set_rbg0_transparent_code_enabled(bool enabled);
uint16_t last_rbg0_bgon_written();
uint16_t last_rbg0_ramctl_written();
uint16_t last_rbg0_chctlb_written();
uint16_t last_rbg0_mpofr_written();
uint16_t last_rbg0_rptau_written();
uint16_t last_rbg0_rptal_written();
uint16_t last_rbg0_rprctl_written();
uint16_t last_rbg0_ktctl_written();
uint16_t last_rbg0_rpmd_written();
uint16_t last_rbg0_prir_written();
uint16_t last_rbg0_bmpnb_written();
uint16_t last_rbg0_plsz_written();
void commit_rbg0_config();
void commit_layers();
/* While on, the setters leave NBG scroll and zoom, SCRCTL and the line-scroll,
 * vertical-cell-scroll and live RBG0 table addresses to commit_layers(), even
 * inside a VBlank. Turning it off writes nothing: what is pending still waits
 * for the next commit_layers(). */
void defer_nbg_scroll(bool enable);
void set_rbg0_param_mode(RBG0ParamMode mode);
void set_rbg0_screen_over(uint8_t mode);
void set_rbg0_rotation_read_control(uint16_t rprctl);
void set_rbg0_coefficient_control(uint16_t ktctl);
void set_rbg0_ktaof(uint16_t ktaof);
void set_rbg0_priority(uint8_t priority);
void set_rbg0_sprite_priority(uint8_t priority);
void set_nbg0_supplementary_palette(uint8_t palette);
void set_nbg0_priority(uint8_t priority);
void set_sprite_priority(uint8_t priority);
/* Sprite type 1, palette only, selector s -> priority[s]; nullptr goes back to type 0 + RGB. */
void set_sprite_palette_priorities(const uint8_t* priority);
bool palette_priorities_active();
/* With palette priorities on: dots whose CRAM colour has its MSB set are mixed
 * by ratio[cc bits 12-11] (CCRSA-B); nullptr turns it off. */
void set_sprite_palette_color_calc(const uint8_t* ratio);
bool palette_color_calc_active();
void set_sprite_palette_window(bool enabled);
bool palette_window_active();

/* ---- VDP2 sprite shadows (sprite_shadow_logic.hpp) ------------------ */
enum class SpriteShadowResult : uint8_t { Ok, InvalidArg, Unsupported, Busy };
/* Type-2 palette-only shadow mode: SDCTL targets, SPCTL type 2 and
 * PRISA = base | shadow<<8. Refuses hi-res/8-bit sprites, the palette
 * priority/window/colour-calculation features and the VDP1 sprite
 * colour-calculation module, which own SPCTL/PRISA too. */
SpriteShadowResult set_sprite_shadow(uint8_t mode, uint8_t targets, bool transparent,
                                     uint8_t base_priority, uint8_t shadow_priority);
void disable_sprite_shadow();
bool sprite_shadow_active();
/* Keeps the generic VDP2 VBlank replay's PRISA shadow in sync with the
 * sprite color-calculation selector 0 (ordinary) and selector 1 (faded). */
void set_sprite_priority_pair(uint8_t normal_priority, uint8_t faded_priority);
/* Writes CCCTL and the shadow commit_layers() replays each frame. */
void set_color_calc_control(uint16_t ccctl);
/* Colour offset A (bank 0) or B (bank 1), 9-bit encoded channels, and the
 * per-layer enable/select words; commit_layers() replays all of them. */
void set_color_offset(uint8_t bank, uint16_t r, uint16_t g, uint16_t b);
void set_color_offset_layers(uint16_t clofen, uint16_t clofsl);

/* ---- NBG0..NBG3 layers (nbg_logic.hpp) ------------------------------ */
enum class NbgResult : uint8_t {
    Ok, Busy, BadLayer, BadFormat, BadPlane, BadReduction, NoCyclePattern
};
/* True once any layer was configured; commit_layers() then replays them
 * instead of the legacy NBG0/RBG0 registers. */
bool nbg_active();
/* Validates the layer with the others, plans the VRAM cycle patterns and
 * writes the registers; nothing changes when it fails. Busy while the legacy
 * NBG0 API or RBG0 is in use. */
NbgResult nbg_configure(uint8_t index, const nbg::Layer& layer);
/* Moves a one-plane cell layer's pattern-name ring to `base` for the next
 * commit_layers() VBlank replay. No register is written here. */
NbgResult nbg_set_plane_base(uint8_t index, uint32_t base);
void nbg_release(uint8_t index);
bool nbg_layer(uint8_t index, nbg::Layer* out);
/* Integer parts 11 bits; fractions 8 bits in bits 15-8 (NBG0/NBG1 only use them). */
void nbg_set_scroll(uint8_t index, uint16_t x_int, uint16_t x_frac, uint16_t y_int, uint16_t y_frac);
/* Coordinate increments (NBG0/NBG1): integer 3 bits, fraction 8 bits in bits 15-8. */
void nbg_set_zoom_increment(uint8_t index, uint16_t x_int, uint16_t x_frac, uint16_t y_int,
                            uint16_t y_frac);
/* The cycle pattern registers last planned: A0L A0U A1L A1U B0L B0U B1L B1U. */
uint16_t nbg_cycle_word(uint8_t i);
void commit_nbg_layers();

/* ---- Special priority / special colour calculation (special_logic.hpp) -- */
enum class SpecialResult : uint8_t { Ok, InvalidArg, Unsupported };
/* SFPRMD / SFCCMD; the mode is validated against the configured layer's name
 * size, bitmap flag and colour format. Returns Unsupported for a mode the
 * layer cannot carry (1-word/bitmap auxiliary bits are not exposed; per-dot is
 * prohibited for RGB). */
SpecialResult set_special_priority_mode(uint8_t layer, uint8_t mode);
SpecialResult set_special_color_mode(uint8_t layer, uint8_t mode);
/* SFSEL: 0 selects code A, 1 selects code B. */
SpecialResult set_special_function_select(uint8_t layer, uint8_t select);
/* SFCODE: A in the low byte, B in the high byte. */
void set_special_function_code(uint8_t code_a, uint8_t code_b);
/* Replays the four registers when any of them is owned. */
void commit_special();

/* ---- RBG0 in cell format, beside the NBGs (rotation_logic.hpp) ------- */
/* Takes the layer's banks away from the NBGs (re-planning their cycle
 * patterns) and writes the registers; nothing changes when it fails. */
NbgResult rot_configure(const rot::Layer& layer);
void rot_release();
bool rot_layer(rot::Layer* out);
/* The A+B parameter region the VDP2 reads from the next VBlank on (byte
 * address), with both coefficient table address offsets (KTAOF: A bits 2-0,
 * B bits 10-8, p06_43). */
void rot_set_table(uint32_t table_address, uint8_t ktaof, uint8_t ktaof_b);
/* RBG1: live show / hide. Refuses (returns false) when the rotation
 * parameter mode is not A; rot_configure() already validates that mode 0 is
 * the only legal choice with rbg1.enabled. */
bool rot_set_rbg1_enabled(bool enabled);
bool rot_rbg1_enabled();

/* Per-line raster tables. Word offsets are VDP2 VRAM word addresses; the
 * tables are replayed by commit_layers(). A later set_backdrop_color() goes
 * back to a single back screen colour. */
void set_backdrop_lines(uint32_t table_word_offset);
void set_line_color_screen(uint32_t table_word_offset);
/* LNCLEN: bit n inserts the line colour screen under NBGn (bit 4 RBG0). */
void set_line_color_layers(uint16_t layer_mask);
/* LNCLEN bit 5 (SPLCEN): the line colour screen under the sprite layer. */
void set_line_color_sprite(bool enabled);
/* Hi-res sprite colour calculation, compose::HiresSpriteCc, mixing by `ratio`
 * (CCRSA S0CCRT). Recorded always, written in hi-res, replayed by commit_layers(). */
void set_hires_sprite_color_calc(uint8_t mode, uint8_t ratio);
uint8_t hires_sprite_color_calc();
void commit_raster_tables();

/* Windows W0/W1 (rectangles or per-line tables), per-screen window control,
 * mosaic and per-screen colour calculation. Replayed by commit_layers(). The
 * setters return false for an argument the hardware cannot express. */
bool set_window(uint8_t index, const compose::Window& window);
void clear_window(uint8_t index);
bool window_in_use(uint8_t index);
bool set_screen_window(uint8_t screen, const compose::ScreenWindow& config);
bool set_rotation_window(const compose::ScreenWindow& config);
bool set_mosaic(uint8_t width, uint8_t height, uint8_t screen_mask);
bool mosaic_blocks_vcs(uint8_t layer);
/* Screen 0-3 NBG0-NBG3, 4 RBG0, 5 line colour screen, 6 back screen (ratio only). */
bool set_screen_color_calc(uint8_t screen, bool enabled, uint8_t ratio);
void set_color_calc_add(bool add);
/* Extended colour calculation (EXCCEN) and hardware blur (BOKEN/BOKN): the two
 * mutually exclusive CCCTL extras. Turning one on clears the other, so the
 * register never carries both (manual p12_14: EXCCEN is ignored while BOKEN is
 * 1). EXCCEN requires normal TV mode (p12_12, p12_14) and is legal with the
 * line colour screen inserted (table 12.2). BOKEN requires normal TV mode and
 * CRAM mode 0 and is refused while line colour insert is on (p12_13). */
bool set_extended_color_calc(bool enabled);
/* screen: 0 sprite, 1 RBG0, 2 NBG0/RBG1, 4 NBG1/EXBG, 5 NBG2, 6 NBG3 (3 and 7
 * are setting-prohibited per the manual's BOKN table, p12_14). */
bool set_hardware_blur(uint8_t screen, bool enabled);
/* True while hardware blur owns CCCTL's BOKEN branch: the public line colour
 * insert wrappers (sat_vdp2_layer/sprite_set_line_color_insert) refuse to
 * enable themselves behind it (p12_13). */
bool hardware_blur_active();
void commit_compose();

// Rotation parameter table upload
void upload_rbg0_rotation_params(uint32_t rot_param_word_offset, const uint16_t* params, uint32_t word_count);

// RBG0 scroll via rotation parameters
void set_rbg0_scroll(uint32_t rot_param_word_offset,
                     int32_t xst_int, int32_t xst_frac,
                     int32_t yst_int, int32_t yst_frac);

// Vertical coordinate increments (ΔXst, ΔYst) — per-line Y stepping
void set_rbg0_vertical_increments(uint32_t rot_param_word_offset,
                                   int32_t dxst_int, int32_t dxst_frac,
                                   int32_t dyst_int, int32_t dyst_frac);

// Horizontal coordinate increments (ΔX, ΔY) — per-dot X stepping
void set_rbg0_coordinate_increments(uint32_t rot_param_word_offset,
                                     int32_t dx_int, int32_t dx_frac,
                                     int32_t dy_int, int32_t dy_frac);

// Rotation matrix setup (for perspective/3D effects).
// Angles are interpreted as degrees in X/Y/Z order.
void set_rbg0_rotation_matrix(uint32_t rot_param_word_offset,
                              int32_t angle_x, int32_t angle_y, int32_t angle_z);

// Viewpoint and center coordinates.
// Values are provided as 16.16 fixed-point and written as integer-only fields.
void set_rbg0_viewpoint(uint32_t rot_param_word_offset,
                        int32_t px, int32_t py, int32_t pz);
void set_rbg0_center(uint32_t rot_param_word_offset,
                     int32_t cx, int32_t cy, int32_t cz);

// Scaling coefficients in 16.16 fixed-point.
void set_rbg0_scaling(uint32_t rot_param_word_offset,
                      int32_t kx, int32_t ky);

}  // namespace saturn::hal::vdp2

#endif
