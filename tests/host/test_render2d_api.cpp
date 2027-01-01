#include <cstdio>
#include <cstdlib>

#include "saturn/render2d.h"
#include "saturn/vdp2_color_calc.h"
#include "src/graphics/2d/palette/registry.hpp"
#include "src/graphics/2d/palette/tint.hpp"
#include "src/graphics/2d/rendering/runtime.hpp"
#include "src/core/runtime/state.hpp"
#include "src/graphics/2d/textures/runtime.hpp"
#include "src/hal/vdp1/vdp1.hpp"

#define OK(x) do { if (!(x)) { std::fprintf(stderr, "FAIL %s:%d\n", __FILE__, __LINE__); std::exit(1); } } while (0)

namespace {
uint16_t g_next_srca = 0x2000u;
uint32_t g_palette_uploads = 0u;
uint16_t g_last_palette[256]{};
uint16_t g_last_palette_bank = 0xFFFFu;
uint32_t g_texture_uploads = 0u;
uint32_t g_user_clip_calls = 0u;
uint32_t g_sprite_calls = 0u;
uint32_t g_scaled_calls = 0u;
uint32_t g_distorted_calls = 0u;
uint32_t g_polygon_calls = 0u;
uint32_t g_polyline_calls = 0u;
uint32_t g_line_calls = 0u;
bool g_alpha_configured = false;
uint8_t g_alpha_slot = 4u;
uint8_t g_alpha_requested = 0u;
int g_claimed_mode = -1;
uint32_t g_claims = 0u;
sat_result_t g_claim_result = SAT_OK;
saturn::hal::vdp1::SpriteRequest g_last_sprite{};
saturn::hal::vdp1::ScaledSpriteRequest g_last_scaled{};
saturn::hal::vdp1::DistortedSpriteRequest g_last_distorted{};
saturn::hal::vdp1::PolygonRequest g_last_polygon{};
saturn::hal::vdp1::PolygonRequest g_last_polyline{};
saturn::hal::vdp1::LineRequest g_last_line{};
saturn::hal::vdp1::UserClipRequest g_last_clip{};
}

extern "C" sat_result_t sat_vdp2_sprite_color_calc_alpha_slot(
    uint8_t alpha, uint8_t* out_slot, uint8_t*) {
    if (out_slot == nullptr) return SAT_ERR_INVALID_ARG;
    if (!g_alpha_configured) return SAT_ERR_NOT_INITIALIZED;
    g_alpha_requested = alpha;
    *out_slot = g_alpha_slot;
    return SAT_OK;
}

extern "C" sat_result_t sat_vdp2_sprite_color_calc_claim_mode(
    sat_vdp2_color_calc_mode_t mode) {
    if (!g_alpha_configured) return SAT_ERR_NOT_INITIALIZED;
    ++g_claims;
    if (g_claim_result != SAT_OK) return g_claim_result;
    g_claimed_mode = static_cast<int>(mode);
    return SAT_OK;
}

namespace saturn::hal::vdp1 {

bool g_fb_rotation = false;
bool fb_rotation() { return g_fb_rotation; }

sat_result_t upload_palette(const uint16_t* palette, uint16_t bank) {
    ++g_palette_uploads;
    for (uint16_t i = 0u; i < 256u; ++i) g_last_palette[i] = palette[i];
    g_last_palette_bank = bank;
    return SAT_OK;
}

sat_result_t upload_texture_indexed8_pitched(
    const uint8_t*, uint16_t width, uint16_t height, uint16_t pitch, uint16_t* out_srca
) {
    if (out_srca == nullptr || width == 0u || height == 0u || pitch < width) {
        return SAT_ERR_INVALID_ARG;
    }
    ++g_texture_uploads;
    *out_srca = g_next_srca++;
    return SAT_OK;
}

void release_texture_indexed8(uint16_t, uint16_t, uint16_t) {}
bool wait_draw_end() { return true; }
sat_result_t check_texture_indexed8_update(uint16_t, uint16_t, uint16_t, uint16_t) { return SAT_OK; }
sat_result_t check_texture_indexed8_rect(
    uint16_t, uint16_t, uint16_t, uint16_t, uint16_t, uint16_t, uint16_t, uint16_t) { return SAT_OK; }
sat_result_t update_texture_indexed8_pitched(
    uint16_t, const uint8_t*, uint16_t, uint16_t, uint16_t
) {
    return SAT_OK;
}

sat_result_t update_texture_indexed8_rect(
    uint16_t, const uint8_t* pixels,
    uint16_t texture_width, uint16_t texture_height, uint16_t pitch,
    uint16_t x, uint16_t y, uint16_t width, uint16_t height) {
    return pixels == nullptr || pitch < texture_width || width == 0u ||
        height == 0u ||
        static_cast<uint32_t>(x) + width > texture_width ||
        static_cast<uint32_t>(y) + height > texture_height
        ? SAT_ERR_INVALID_ARG : SAT_OK;
}

sat_result_t view_begin(uint16_t, uint16_t, uint16_t, uint16_t) { return SAT_OK; }
sat_result_t view_end() { return SAT_OK; }
sat_result_t push_user_clip(const UserClipRequest& req) {
    ++g_user_clip_calls;
    g_last_clip = req;
    return SAT_OK;
}

sat_result_t push_sprite(const SpriteRequest& req) {
    ++g_sprite_calls;
    g_last_sprite = req;
    return SAT_OK;
}

sat_result_t push_scaled_sprite(const ScaledSpriteRequest& req) {
    ++g_scaled_calls;
    g_last_scaled = req;
    return SAT_OK;
}

sat_result_t push_distorted_sprite_gouraud(const DistortedSpriteRequest& req,const uint16_t*) { return push_distorted_sprite(req); }
sat_result_t push_distorted_sprite(const DistortedSpriteRequest& req) {
    ++g_distorted_calls;
    g_last_distorted = req;
    return SAT_OK;
}

sat_result_t push_polygon(const PolygonRequest& req) {
    ++g_polygon_calls;
    g_last_polygon = req;
    return SAT_OK;
}

sat_result_t push_polyline(const PolygonRequest& req) {
    ++g_polyline_calls;
    g_last_polyline = req;
    return SAT_OK;
}

sat_result_t push_line(const LineRequest& req) {
    ++g_line_calls;
    g_last_line = req;
    return SAT_OK;
}

}

static void reset_runtime() {
    using namespace saturn::core;
    g_state = {};
    g_state.initialized = true;
    g_state.config.width = 320u;
    g_state.config.height = 224u;
    g_state.config.ntsc = 1u;
    palette_registry_reset(g_palette_registry);
    tint_cache_reset(g_tint_cache);
    texture_registry_reset(g_texture_registry);
    render2d_runtime_reset(g_render2d_runtime);
    g_next_srca = 0x2000u;
    g_palette_uploads = 0u;
    g_texture_uploads = 0u;
    g_user_clip_calls = 0u;
    g_sprite_calls = 0u;
    g_scaled_calls = 0u;
    g_distorted_calls = 0u;
    g_polygon_calls = 0u;
    g_polyline_calls = 0u;
    g_line_calls = 0u;
    g_last_sprite = {};
    g_last_scaled = {};
    g_last_distorted = {};
    g_last_polygon = {};
    g_last_polyline = {};
    g_last_line = {};
    g_last_clip = {};
    g_alpha_configured = false;
    g_alpha_slot = 4u;
    g_alpha_requested = 0u;
    g_claimed_mode = -1;
    g_claims = 0u;
    g_claim_result = SAT_OK;
}

int main() {
    using namespace saturn::core;
    reset_runtime();

    uint16_t palette[256]{};
    uint8_t pixels[16u * 8u]{};
    sat_surface_t surface{pixels, 16u, 8u, 16u, SAT_PIXEL_INDEX8, palette, 256u};

    sat_texture_t persistent{};
    OK(sat_texture_create_from_surface(
        &persistent, &surface, SAT_TEXTURE_PERSISTENT_SOURCE) == SAT_OK);
    OK(g_texture_uploads == 1u);

    const sat_rect_t full_dst{10, 20, 16u, 8u};
    OK(sat_draw_texture(persistent, nullptr, &full_dst, nullptr) == SAT_OK);
    OK(g_sprite_calls == 1u);
    OK(g_last_sprite.x == -150 && g_last_sprite.y == -92);
    OK(g_last_sprite.width == 16u && g_last_sprite.height == 8u);

    const sat_rect_t src{8, 0, 8u, 8u};
    const sat_rect_t scaled_dst{30, 40, 16u, 16u};
    OK(sat_draw_texture(persistent, &src, &scaled_dst, nullptr) == SAT_OK);
    OK(g_texture_uploads == 2u);
    OK(g_scaled_calls == 1u);
    OK(g_last_scaled.width == 8u && g_last_scaled.height == 8u);

    OK(sat_draw_texture(persistent, &src, &scaled_dst, nullptr) == SAT_OK);
    OK(g_texture_uploads == 2u);
    OK(g_scaled_calls == 2u);

    sat_texture_t upload_only{};
    OK(sat_texture_create_from_surface(
        &upload_only, &surface, SAT_TEXTURE_UPLOAD_ONLY) == SAT_OK);
    OK(sat_draw_texture(upload_only, &src, &scaled_dst, nullptr) == SAT_ERR_UNSUPPORTED);

    sat_draw_params_t rotated = sat_draw_params_default();
    rotated.flip = SAT_FLIP_X;
    rotated.rotation = static_cast<sat_fx16_t>(90 << 16);
    rotated.center.x = 8;
    rotated.center.y = 8;
    OK(sat_draw_texture(persistent, &src, &scaled_dst, &rotated) == SAT_OK);
    OK(g_distorted_calls == 1u);

    sat_camera2d_t camera = sat_camera2d_default();
    camera.offset_x = static_cast<sat_fx16_t>(160 << 16);
    camera.offset_y = static_cast<sat_fx16_t>(112 << 16);
    camera.target_x = static_cast<sat_fx16_t>(10 << 16);
    camera.target_y = static_cast<sat_fx16_t>(20 << 16);
    OK(sat_render2d_set_camera(&camera) == SAT_OK);

    OK(sat_draw_line(
        sat_point_t{10, 20},
        sat_point_t{17, 23},
        sat_color_rgba(255u, 0u, 0u, 255u)) == SAT_OK);
    OK(g_line_calls == 1u);
    OK(g_last_line.x0 == 0 && g_last_line.y0 == 0);
    OK(g_last_line.x1 == 7 && g_last_line.y1 == 3);
    OK(g_last_line.color == SAT_RGB555(31u, 0u, 0u));

    const sat_rect_t rect{10, 20, 8u, 4u};
    OK(sat_draw_rect(&rect, sat_color_rgba(0u, 255u, 0u, 255u)) == SAT_OK);
    OK(g_polyline_calls == 1u);
    OK(g_last_polyline.xa == 0 && g_last_polyline.ya == 0);
    OK(g_last_polyline.color == SAT_RGB555(0u, 31u, 0u));

    const sat_rect_t clip{4, 6, 20u, 30u};
    OK(sat_render2d_set_clip(&clip) == SAT_OK);
    OK(g_user_clip_calls == 0u);
    OK(sat_fill_rect(&rect, sat_color_rgba(0u, 0u, 255u, 255u)) == SAT_OK);
    OK(g_user_clip_calls == 1u);
    OK(g_last_clip.x0 == 4u && g_last_clip.y0 == 6u);
    OK(g_last_clip.x1 == 23u && g_last_clip.y1 == 35u);
    OK(g_polygon_calls == 1u);
    OK(g_last_polygon.user_clip);
    OK(g_last_polygon.color == SAT_RGB555(0u, 0u, 31u));

    OK(sat_fill_rect(&rect, sat_color_rgba(255u, 255u, 255u, 128u)) == SAT_OK);
    OK(g_polygon_calls == 2u);
    OK(g_last_polygon.flags == SAT_SPRITE_FLAG_HALF_TRANSPARENT);
    OK(g_last_polygon.color == SAT_RGB555(31u, 31u, 31u));
    OK(sat_fill_rect(&rect, sat_color_rgba(255u, 255u, 255u, 0u)) == SAT_OK);
    OK(g_polygon_calls == 2u);
    OK(sat_fill_rect(&rect, sat_color_rgba(255u, 255u, 255u, 127u)) == SAT_ERR_UNSUPPORTED);
    /* The earlier camera test deliberately used a non-identity transform.
     * Restore the normal sprite path before checking mesh and alpha routing. */
    sat_camera2d_t default_camera = sat_camera2d_default();
    OK(sat_render2d_set_camera(&default_camera) == SAT_OK);
    sat_draw_params_t meshed = sat_draw_params_default();
    meshed.flags = SAT_SPRITE_FLAG_MESH;
    OK(sat_draw_texture(persistent, nullptr, &full_dst, &meshed) == SAT_OK);
    OK(g_sprite_calls == 2u && g_last_sprite.flags == SAT_SPRITE_FLAG_MESH);

    sat_draw_params_t alpha = sat_draw_params_default();
    alpha.blend_mode = SAT_BLEND_ALPHA;
    alpha.tint.a = 128u;
    OK(sat_draw_texture(persistent, nullptr, &full_dst, &alpha) == SAT_ERR_NOT_INITIALIZED);
    g_alpha_configured = true;
    OK(sat_draw_texture(persistent, nullptr, &full_dst, &alpha) == SAT_OK);
    OK(g_alpha_requested == 128u);
    OK(g_last_sprite.palette == (0x0040u | (4u << 3u)));
    OK(g_claimed_mode == SAT_VDP2_COLOR_CALC_RATIO);
    const uint32_t sprites_before_skip = g_sprite_calls;
    alpha.tint.a = 0u;
    OK(sat_draw_texture(persistent, nullptr, &full_dst, &alpha) == SAT_OK);
    OK(g_sprite_calls == sprites_before_skip);
    alpha.tint.a = 255u;
    OK(sat_draw_texture(persistent, nullptr, &full_dst, &alpha) == SAT_OK);
    OK(g_last_sprite.palette == 0u);
    alpha.tint.a = 128u;
    OK(sat_draw_texture(persistent, &src, &scaled_dst, &alpha) == SAT_OK);
    OK(g_last_scaled.palette == (0x0040u | (4u << 3u)));
    alpha.rotation = static_cast<sat_fx16_t>(30 << 16);
    OK(sat_draw_texture(persistent, &src, &scaled_dst, &alpha) == SAT_OK);
    OK(g_last_distorted.palette == (0x0040u | (4u << 3u)));

    /* ADD: colour-calc selector with the add mode claimed for the frame. */
    sat_draw_params_t add = sat_draw_params_default();
    add.blend_mode = SAT_BLEND_ADD;
    const uint32_t sprites_before_add = g_sprite_calls;
    OK(sat_draw_texture(persistent, nullptr, &full_dst, &add) == SAT_OK);
    OK(g_sprite_calls == sprites_before_add + 1u);
    OK(g_claimed_mode == SAT_VDP2_COLOR_CALC_ADD);
    OK(g_last_sprite.palette == 0x0040u);
    add.tint.a = 0u;
    const uint32_t claims_before_skip = g_claims;
    OK(sat_draw_texture(persistent, nullptr, &full_dst, &add) == SAT_OK);
    OK(g_sprite_calls == sprites_before_add + 1u);
    OK(g_claims == claims_before_skip);
    /* Partial ADD scales a palette variant by a (checked with tint below). */
    add.tint.a = 100u;
    OK(sat_draw_texture(persistent, nullptr, &full_dst, &add) == SAT_OK);
    OK(sat_render2d_release_tints() == SAT_OK);
    /* A frame already claimed for ratio refuses ADD without drawing. */
    add.tint.a = 255u;
    g_claim_result = SAT_ERR_BUSY;
    OK(sat_draw_texture(persistent, nullptr, &full_dst, &add) == SAT_ERR_BUSY);
    OK(g_sprite_calls == sprites_before_add + 2u);
    alpha.rotation = 0;
    OK(sat_draw_texture(persistent, nullptr, &full_dst, &alpha) == SAT_ERR_BUSY);
    g_claim_result = SAT_OK;
    /* Without colour calculation configured ADD cannot happen. */
    g_alpha_configured = false;
    OK(sat_draw_texture(persistent, nullptr, &full_dst, &add) == SAT_ERR_NOT_INITIALIZED);
    g_alpha_configured = true;

    /* Per-sprite tint: drawn through a variant bank = palette x tint. */
    uint16_t tint_palette[256]{};
    tint_palette[1] = SAT_RGB555(31u, 31u, 31u);
    tint_palette[2] = SAT_RGB555(20u, 10u, 4u);
    sat_surface_t tint_surface{pixels, 16u, 8u, 16u, SAT_PIXEL_INDEX8, tint_palette, 256u};
    sat_texture_t tinted{};
    OK(sat_texture_create_from_surface(&tinted, &tint_surface, SAT_TEXTURE_UPLOAD_ONLY) == SAT_OK);
    sat_texture_info_t tinted_info{};
    OK(sat_texture_info(tinted, &tinted_info) == SAT_OK);
    const uint16_t source_bank = g_last_palette_bank;
    OK(source_bank != 0xFFFFu);
    sat_draw_params_t tint = sat_draw_params_default();
    tint.tint = sat_color_rgba(255u, 128u, 0u, 255u);
    uint32_t uploads = g_palette_uploads;
    OK(sat_draw_texture(tinted, nullptr, &full_dst, &tint) == SAT_OK);
    OK(g_palette_uploads == uploads + 1u);
    const uint16_t orange_bank = g_last_palette_bank;
    OK(orange_bank != source_bank && orange_bank < 8u);
    OK(g_last_sprite.palette == orange_bank);
    OK(g_last_palette[1] == SAT_RGB555(31u, 16u, 0u));
    OK(g_last_palette[2] == SAT_RGB555(20u, 5u, 0u));
    OK(g_last_palette[0] == 0u);
    /* Same texture + tint: the cached variant, no CRAM traffic. */
    OK(sat_draw_texture(tinted, nullptr, &full_dst, &tint) == SAT_OK);
    OK(g_palette_uploads == uploads + 1u);
    OK(g_last_sprite.palette == orange_bank);
    /* The rotation framebuffer takes its bank from CRAOFB for the whole screen: no variant banks. */
    saturn::hal::vdp1::g_fb_rotation = true;
    uploads = g_palette_uploads;
    OK(sat_draw_texture(tinted, nullptr, &full_dst, &tint) == SAT_ERR_UNSUPPORTED);
    OK(g_palette_uploads == uploads);
    sat_draw_params_t untinted = sat_draw_params_default();
    OK(sat_draw_texture(tinted, nullptr, &full_dst, &untinted) == SAT_OK);
    saturn::hal::vdp1::g_fb_rotation = false;
    /* Tint + ALPHA: the variant bank carries the colour-calc slot. */
    tint.blend_mode = SAT_BLEND_ALPHA;
    tint.tint.a = 128u;
    OK(sat_draw_texture(tinted, nullptr, &full_dst, &tint) == SAT_OK);
    OK(g_last_sprite.palette == (0x0040u | (4u << 3u) | orange_bank));
    /* ADD at half alpha: the added colour is the palette scaled by a. */
    sat_draw_params_t half_add = sat_draw_params_default();
    half_add.blend_mode = SAT_BLEND_ADD;
    half_add.tint.a = 128u;
    uploads = g_palette_uploads;
    OK(sat_draw_texture(tinted, nullptr, &full_dst, &half_add) == SAT_OK);
    OK(g_palette_uploads == uploads + 1u);
    OK(g_last_palette[1] == SAT_RGB555(16u, 16u, 16u));
    OK(g_last_sprite.palette == (0x0040u | g_last_palette_bank));
    /* Four variants at most; a fifth distinct tint in the same frame (and
     * the one after: CRAM is read at display) finds no bank to recycle. */
    sat_draw_params_t green = sat_draw_params_default();
    green.tint = sat_color_rgba(0u, 255u, 0u, 255u);
    OK(sat_draw_texture(tinted, nullptr, &full_dst, &green) == SAT_OK);
    sat_draw_params_t blue = sat_draw_params_default();
    blue.tint = sat_color_rgba(0u, 0u, 255u, 255u);
    OK(sat_draw_texture(tinted, nullptr, &full_dst, &blue) == SAT_OK);
    sat_draw_params_t grey = sat_draw_params_default();
    grey.tint = sat_color_rgba(10u, 10u, 10u, 255u);
    OK(sat_draw_texture(tinted, nullptr, &full_dst, &grey) == SAT_ERR_CAPACITY);
    tint_cache_begin_frame(g_tint_cache);
    OK(sat_draw_texture(tinted, nullptr, &full_dst, &blue) == SAT_OK);
    OK(sat_draw_texture(tinted, nullptr, &full_dst, &grey) == SAT_ERR_CAPACITY);
    tint_cache_begin_frame(g_tint_cache);
    /* Two frames on, the least recently used variant (orange) is recycled. */
    OK(sat_draw_texture(tinted, nullptr, &full_dst, &grey) == SAT_OK);
    OK(g_last_palette[1] == SAT_RGB555(1u, 1u, 1u));
    /* The source palette changed: the variant is rebuilt from the new one. */
    uploads = g_palette_uploads;
    g_palette_registry.logical_palettes[source_bank][1] = SAT_RGB555(0u, 31u, 0u);
    ++g_palette_registry.generation[source_bank];
    OK(sat_draw_texture(tinted, nullptr, &full_dst, &blue) == SAT_OK);
    OK(g_palette_uploads == uploads + 1u);
    OK(g_last_palette[1] == SAT_RGB555(0u, 0u, 0u));
    /* Tint rules: NONE needs full alpha; a shadow has no colour to tint;
     * hi-res sprites share one bank. */
    sat_draw_params_t faint = sat_draw_params_default();
    faint.tint.a = 128u;
    OK(sat_draw_texture(tinted, nullptr, &full_dst, &faint) == SAT_ERR_UNSUPPORTED);
    sat_draw_params_t tinted_shadow = sat_draw_params_default();
    tinted_shadow.blend_mode = SAT_BLEND_SUBTRACT;
    tinted_shadow.tint.g = 0u;
    OK(sat_draw_texture(tinted, nullptr, &full_dst, &tinted_shadow) == SAT_ERR_UNSUPPORTED);
    g_state.config.width = 640u;
    OK(sat_draw_texture(tinted, nullptr, &full_dst, &green) == SAT_ERR_UNSUPPORTED);
    g_state.config.width = 320u;
    /* Release hands every variant bank back to the registry. */
    const uint8_t mask_with_variants = g_palette_registry.logical_mask;
    OK(sat_render2d_release_tints() == SAT_OK);
    OK(g_palette_registry.logical_mask ==
       (1u << 0u | 1u << source_bank));
    OK(mask_with_variants != g_palette_registry.logical_mask);

    /* SUBTRACT: VDP1 shadow on the sprite, no colour-calc selector. */
    sat_draw_params_t subtract = sat_draw_params_default();
    subtract.blend_mode = SAT_BLEND_SUBTRACT;
    subtract.flags = SAT_SPRITE_FLAG_MESH;
    const uint32_t claims_before_subtract = g_claims;
    OK(sat_draw_texture(persistent, nullptr, &full_dst, &subtract) == SAT_OK);
    OK(g_last_sprite.flags == (SAT_SPRITE_FLAG_MESH | SAT_SPRITE_FLAG_SHADOW));
    OK(g_last_sprite.palette == 0u);
    OK(g_claims == claims_before_subtract);
    OK(sat_draw_texture(persistent, &src, &scaled_dst, &subtract) == SAT_OK);
    OK((g_last_scaled.flags & SAT_SPRITE_FLAG_SHADOW) != 0u);
    subtract.rotation = static_cast<sat_fx16_t>(30 << 16);
    OK(sat_draw_texture(persistent, &src, &scaled_dst, &subtract) == SAT_OK);
    OK((g_last_distorted.flags & SAT_SPRITE_FLAG_SHADOW) != 0u);
    const uint32_t sprites_before_sub_skip = g_sprite_calls;
    subtract.rotation = 0;
    subtract.tint.a = 0u;
    OK(sat_draw_texture(persistent, nullptr, &full_dst, &subtract) == SAT_OK);
    OK(g_sprite_calls == sprites_before_sub_skip);
    subtract.tint.a = 128u;
    OK(sat_draw_texture(persistent, nullptr, &full_dst, &subtract) == SAT_ERR_UNSUPPORTED);
    /* The shadow flag is the blend's to set, not the caller's. */
    sat_draw_params_t raw_shadow = sat_draw_params_default();
    raw_shadow.flags = SAT_SPRITE_FLAG_SHADOW;
    OK(sat_draw_texture(persistent, nullptr, &full_dst, &raw_shadow) == SAT_ERR_INVALID_ARG);

    /* Draw-time palette override: register a distinct palette, draw the
     * same texture through it, then restore per-texture behaviour. */
    uint16_t override_palette[256]{};
    override_palette[1] = SAT_RGB555(0u, 31u, 0u);
    sat_palette_t override_handle{};
    const uint32_t uploads_before_register = g_palette_uploads;
    OK(sat_palette_register(override_palette, &override_handle) == SAT_OK);
    OK(g_palette_uploads == uploads_before_register + 1u);
    OK(override_handle.generation != 0u);
    OK(override_handle.bank != 0u);
    uint16_t override_bank = 0xFFFFu;
    OK(sat_palette_bank(override_handle, &override_bank) == SAT_OK);
    OK(override_bank == override_handle.bank);
    /* Content dedup: registering the same palette shares the bank. */
    sat_palette_t same_handle{};
    OK(sat_palette_register(override_palette, &same_handle) == SAT_OK);
    OK(same_handle.bank == override_handle.bank);
    OK(same_handle.generation == override_handle.generation);
    OK(sat_palette_unregister(same_handle) == SAT_OK);
    OK(sat_palette_bank(override_handle, &override_bank) == SAT_OK);

    OK(sat_render2d_set_palette(override_handle) == SAT_OK);
    OK(sat_draw_texture(persistent, nullptr, &full_dst, nullptr) == SAT_OK);
    OK(g_last_sprite.palette == override_handle.bank);
    /* Stale handles (bank freed and the override not refreshed) fail the
     * draw instead of resolving to an unrelated palette. */
    OK(sat_palette_unregister(override_handle) == SAT_OK);
    OK(sat_draw_texture(persistent, nullptr, &full_dst, nullptr) == SAT_ERR_INVALID_ARG);
    OK(sat_render2d_set_palette(override_handle) == SAT_ERR_INVALID_ARG);
    /* Render state: push saves the override, pop restores it. */
    OK(sat_palette_register(override_palette, &override_handle) == SAT_OK);
    OK(sat_render2d_set_palette(override_handle) == SAT_OK);
    OK(sat_render2d_push() == SAT_OK);
    OK(sat_render2d_set_palette(sat_palette_none()) == SAT_OK);
    OK(sat_draw_texture(persistent, nullptr, &full_dst, nullptr) == SAT_OK);
    OK(g_last_sprite.palette == 0u);
    OK(sat_render2d_pop() == SAT_OK);
    OK(sat_draw_texture(persistent, nullptr, &full_dst, nullptr) == SAT_OK);
    OK(g_last_sprite.palette == override_handle.bank);
    OK(sat_render2d_set_palette(sat_palette_none()) == SAT_OK);
    OK(sat_draw_texture(persistent, nullptr, &full_dst, nullptr) == SAT_OK);
    OK(g_last_sprite.palette == 0u);
    OK(sat_render2d_reset() == SAT_OK);
    OK(sat_palette_unregister(override_handle) == SAT_OK);

    std::puts("render2d api: OK");
    return 0;
}
