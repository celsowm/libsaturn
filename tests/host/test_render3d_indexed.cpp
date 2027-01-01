/* Tests for the renderer-owned INDEX8 solid-geometry path. These stubs
 * exercise submission, validation and painter order without Saturn hardware. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include "saturn/mesh3d_draw.h"
#include "saturn/vdp1_color_calc.h"
#include "src/graphics/3d/scene/capture.hpp"
#include "src/core/runtime/state.hpp"
#include "src/graphics/3d/rendering/logic.hpp"

/* indexed.cpp reads the configured screen to decide whether it may project
 * from the side clipper's own transforms; uninitialized, it never does. */
saturn::core::RuntimeState saturn::core::g_state{};
static sat_quad2_t g_screen_in[16];
static int g_screen_in_count;

#define CHECK(x) do { if (!(x)) { fprintf(stderr,"FAIL %s:%d: %s\n",__FILE__,__LINE__,#x); exit(1); } } while (0)
#define EQ(a,b) CHECK((a)==(b))
#define FX(v) ((sat_fx16_t)((v)*SAT_FX16_ONE))

static int g_near_calls,g_project_calls,g_screen_calls,g_opaque,g_faded;
static int g_clip_mode,g_screen_mode;
static int32_t g_max_projected_x;
static uint8_t g_last_slot;
static uint16_t g_last_sprite_flags;
static uint16_t g_srca[64];
static uint16_t g_x[64];
static int16_t g_sprite_x[64][4],g_sprite_y[64][4];
static sat_result_t g_submit_status=SAT_OK;
static sat_vdp1_texture_t g_texture[2]={{10,8,8,4,1,0},{20,8,8,4,1,0}};
static sat_mat4_t g_matrix={};
static int g_upload_calls;
static uint16_t g_uploaded_palette[16];
static uint16_t g_uploaded_width[16],g_uploaded_height[16];
static uint8_t g_upload_bytes[16][64];
static sat_result_t g_upload_status=SAT_OK;

extern "C" sat_result_t sat_clip_quad_near(
    const sat_quad3_t* quad,const sat_vec3_t*,const sat_vec3_t*,
    sat_fx16_t,sat_quad3_t out[4],uint8_t* count) {
    ++g_near_calls;
    if(g_clip_mode==2) return SAT_ERR_BUSY;
    if(g_clip_mode==3) {
        /* Like a real near clip through the middle of edges 0-1 and 3-2:
         * keeps corners 0 and 3, cuts 1 and 2 halfway. */
        *count=1u;
        out[0]=*quad;
        out[0].v[1].x=(quad->v[0].x+quad->v[1].x)/2;
        out[0].v[1].y=(quad->v[0].y+quad->v[1].y)/2;
        out[0].v[1].z=(quad->v[0].z+quad->v[1].z)/2;
        out[0].v[2].x=(quad->v[3].x+quad->v[2].x)/2;
        out[0].v[2].y=(quad->v[3].y+quad->v[2].y)/2;
        out[0].v[2].z=(quad->v[3].z+quad->v[2].z)/2;
        return SAT_OK;
    }
    *count=(g_clip_mode==1)?0u:1u;
    if(*count!=0u) out[0]=*quad;
    return SAT_OK;
}
extern "C" sat_result_t sat_project_quad(
    const sat_mat4_t*,const sat_quad3_t* q,sat_quad2_t* out) {
    ++g_project_calls;
    for(int i=0;i<4;++i) {
        const int32_t ax=q->v[i].x<0?-q->v[i].x:q->v[i].x;
        if(ax>g_max_projected_x) g_max_projected_x=ax;
        out->x[i]=(int16_t)(q->v[i].x/SAT_FX16_ONE);
        out->y[i]=(int16_t)(q->v[i].y/SAT_FX16_ONE);
    }
    return SAT_OK;
}
extern "C" sat_result_t sat_clip_quad_screen(
    const sat_quad2_t* q,uint16_t,uint16_t,
    sat_quad2_t out[6],uint8_t* count) {
    ++g_screen_calls;
    if(g_screen_in_count<16) g_screen_in[g_screen_in_count++]=*q;
    *count=(g_screen_mode==1)?0u:(g_screen_mode==2)?2u:1u;
    for(uint8_t i=0;i<*count;++i) out[i]=*q;
    return SAT_OK;
}
extern "C" sat_result_t sat_tex_upload_indexed8_pixels(
    sat_vdp1_texture_t* out,const uint8_t* pixels,
    uint16_t width,uint16_t height,uint16_t palette_bank
) {
    const int n=g_upload_calls++;
    if(g_upload_status!=SAT_OK) return g_upload_status;
    CHECK(n<16);
    CHECK(static_cast<uint32_t>(width)*height<=64u);
    g_uploaded_width[n]=width;
    g_uploaded_height[n]=height;
    g_uploaded_palette[n]=palette_bank;
    for(uint32_t i=0u;i<static_cast<uint32_t>(width)*height;++i)
        g_upload_bytes[n][i]=pixels[i];
    *out=(sat_vdp1_texture_t){
        static_cast<uint16_t>(200+n),width,height,palette_bank,1u,0u};
    return SAT_OK;
}
extern "C" sat_result_t sat_draw_sprite_distorted(
    const sat_distorted_sprite_cmd_t* cmd) {
    g_last_sprite_flags=cmd->flags;
    g_srca[g_opaque+g_faded]=cmd->texture->srca;
    g_x[g_opaque+g_faded]=(uint16_t)cmd->x[0];
    for(int i=0;i<4;++i){g_sprite_x[g_opaque+g_faded][i]=cmd->x[i];g_sprite_y[g_opaque+g_faded][i]=cmd->y[i];}
    ++g_opaque;
    return g_submit_status;
}
extern "C" sat_result_t sat_draw_sprite_distorted_color_calc(
    const sat_distorted_sprite_cmd_t* cmd,uint8_t slot) {
    g_last_sprite_flags=cmd->flags;
    g_srca[g_opaque+g_faded]=cmd->texture->srca;
    g_x[g_opaque+g_faded]=(uint16_t)cmd->x[0];
    g_last_slot=slot;
    ++g_faded;
    return g_submit_status;
}

static int g_polygons;
static int g_gouraud_polygons;
static uint16_t g_last_gouraud[4];
static uint16_t g_polygon_color;
static sat_result_t g_polygon_status=SAT_OK;
extern "C" sat_result_t sat_draw_quad2_polygon_effects(
    const sat_quad2_t*,uint16_t color,uint16_t flags) {
    g_last_sprite_flags=flags;
    ++g_polygons;
    g_polygon_color=color;
    return g_polygon_status;
}

extern "C" sat_result_t sat_draw_quad2_polygon_gouraud_effects(
    const sat_quad2_t*,uint16_t color,const uint16_t gouraud[4],uint16_t flags) {
    g_last_sprite_flags=flags;
    ++g_gouraud_polygons;
    g_polygon_color=color;
    for(int i=0;i<4;++i) g_last_gouraud[i]=gouraud[i];
    return g_polygon_status;
}

/* The scene side of sat_scene3d_capture_begin (faces.cpp), recorded. */
static bool g_capturing;
static int g_captured;
static sat_scene3d_material_t g_captured_material;
static sat_result_t g_capture_status=SAT_OK;
namespace saturn::graphics::scene3d {
bool capture_quad(const sat_quad3_t&,const sat_scene3d_material_t& material,
                  sat_result_t* result) {
    if(!g_capturing) return false;
    ++g_captured;
    g_captured_material=material;
    *result=g_capture_status;
    return true;
}
}

static void reset() {
    g_capturing=false;
    g_captured=0;
    g_capture_status=SAT_OK;
    g_polygons=0;
    g_gouraud_polygons=0;
    g_polygon_color=0u;
    g_polygon_status=SAT_OK;
    g_near_calls=g_project_calls=g_screen_calls=g_opaque=g_faded=0;
    g_max_projected_x=0;
    g_screen_in_count=0;
    g_clip_mode=g_screen_mode=0;
    g_last_slot=255u;
    g_submit_status=SAT_OK;
}
static sat_indexed_solid_render3d_t render() {
    sat_indexed_solid_render3d_t p={};
    p.view_proj=&g_matrix;
    p.eye=(sat_vec3_t){0,0,0};
    p.forward=(sat_vec3_t){0,0,SAT_FX16_ONE};
    p.near_depth=FX(8);
    p.width=320u;
    p.height=224u;
    p.color_calc_slot=SAT_INDEXED_SOLID_OPAQUE;
    return p;
}
static sat_quad3_t quad(int x,int z) {
    sat_quad3_t q={};
    q.v[0]=(sat_vec3_t){FX(x),FX(2),FX(z)};
    q.v[1]=(sat_vec3_t){FX(x+2),FX(2),FX(z)};
    q.v[2]=(sat_vec3_t){FX(x+2),0,FX(z)};
    q.v[3]=(sat_vec3_t){FX(x),0,FX(z)};
    return q;
}
static void quad_validates_and_draws_opaque() {
    reset();
    const sat_quad3_t q=quad(3,12);
    sat_indexed_solid_render3d_t p=render();
    EQ(sat_draw_indexed_solid_quad3(&q,&p,&g_texture[0]),SAT_OK);
    EQ(g_near_calls,1);
    EQ(g_project_calls,1);
    EQ(g_screen_calls,1);
    EQ(g_opaque,1);
    EQ(g_faded,0);
    EQ(g_srca[0],10u);
    EQ(g_x[0],3u);
    EQ(sat_draw_indexed_solid_quad3(nullptr,&p,&g_texture[0]),SAT_ERR_INVALID_ARG);
    p.color_calc_slot=8u;
    EQ(sat_draw_indexed_solid_quad3(&q,&p,&g_texture[0]),SAT_ERR_INVALID_ARG);
    EQ(g_near_calls,1);
}
static void faded_quad_and_multiple_screen_triangles() {
    reset();
    sat_quad3_t q=quad(0,12);
    sat_indexed_solid_render3d_t p=render();
    p.color_calc_slot=3u;
    g_screen_mode=2;
    EQ(sat_draw_indexed_solid_quad3(&q,&p,&g_texture[1]),SAT_OK);
    EQ(g_faded,2);
    EQ(g_opaque,0);
    EQ(g_last_slot,3u);
    EQ(g_srca[0],20u);
    EQ(g_srca[1],20u);
}
static void invisible_and_hardware_errors() {
    reset();
    sat_quad3_t q=quad(0,12);
    sat_indexed_solid_render3d_t p=render();
    g_clip_mode=1;
    EQ(sat_draw_indexed_solid_quad3(&q,&p,&g_texture[0]),SAT_OK);
    EQ(g_project_calls,0);
    g_clip_mode=2;
    EQ(sat_draw_indexed_solid_quad3(&q,&p,&g_texture[0]),SAT_ERR_BUSY);
    g_clip_mode=0;
    g_submit_status=SAT_ERR_CAPACITY;
    EQ(sat_draw_indexed_solid_quad3(&q,&p,&g_texture[0]),SAT_ERR_CAPACITY);
    EQ(g_opaque,1);
}
static void rgb_polygon_clips_like_solid_quads() {
    reset();
    sat_quad3_t q=quad(0,12);
    sat_indexed_solid_render3d_t p=render();
    p.color_calc_slot=8u; /* ignored: flat RGB has no fade selector */
    g_screen_mode=2;
    EQ(sat_draw_polygon_quad3(&q,&p,0x801Fu),SAT_OK);
    EQ(g_near_calls,1);
    EQ(g_polygons,2);
    EQ(g_polygon_color,0x801Fu);
    EQ(g_opaque+g_faded,0);
    g_clip_mode=1; /* wholly behind the near plane */
    EQ(sat_draw_polygon_quad3(&q,&p,0x801Fu),SAT_OK);
    EQ(g_polygons,2);
    g_clip_mode=0;
    g_screen_mode=0;
    g_polygon_status=SAT_ERR_CAPACITY;
    EQ(sat_draw_polygon_quad3(&q,&p,0x801Fu),SAT_ERR_CAPACITY);
    EQ(sat_draw_polygon_quad3(nullptr,&p,0x801Fu),SAT_ERR_INVALID_ARG);
    p.near_depth=0;
    EQ(sat_draw_polygon_quad3(&q,&p,0x801Fu),SAT_ERR_INVALID_ARG);
}
/* A near clip halfway along the quad gives the cut corners the colour
 * halfway between their neighbours, per RGB channel; the kept corners
 * keep theirs. */
static void gouraud_survives_clipping() {
    reset();
    sat_quad3_t q=quad(0,12);
    sat_indexed_solid_render3d_t p=render();
    /* Red rises 0 -> 30 along edge 0-1, blue 30 -> 0 along edge 3-2. */
    const uint16_t g[4]={0x0000u,0x001Eu,0x0000u,(uint16_t)(30u<<10)};
    EQ(sat_draw_polygon_quad3_gouraud(&q,&p,0x801Fu,g),SAT_OK);
    EQ(g_gouraud_polygons,1);
    EQ(g_last_gouraud[0],g[0]); /* unclipped: exactly the input */
    EQ(g_last_gouraud[1],g[1]);
    g_clip_mode=3;
    EQ(sat_draw_polygon_quad3_gouraud_effects(
        &q,&p,0x801Fu,g,SAT_SPRITE_FLAG_HALF_TRANSPARENT),SAT_OK);
    EQ(g_last_sprite_flags,SAT_SPRITE_FLAG_HALF_TRANSPARENT);
    EQ(g_gouraud_polygons,2);
    EQ(g_polygon_color,0x801Fu);
    EQ(g_last_gouraud[0],0x0000u);
    EQ(g_last_gouraud[1],0x000Fu);           /* red 15 = half of 30 */
    EQ(g_last_gouraud[2],(uint16_t)(15u<<10)); /* blue 15 = half of 30 */
    EQ(g_last_gouraud[3],(uint16_t)(30u<<10));
    g_clip_mode=0;
    EQ(sat_draw_polygon_quad3_gouraud(&q,&p,0x801Fu,nullptr),SAT_ERR_INVALID_ARG);
}
static sat_indexed_solid_mesh3d_draw_t mesh_params(
    const uint16_t* mats,uint16_t* order,uint32_t* depth) {
    sat_indexed_solid_mesh3d_draw_t p={};
    p.render=render();
    p.textures=g_texture;
    p.texture_count=2u;
    p.face_materials=mats;
    p.order=order;
    p.depth=depth;
    return p;
}
static void patterned_texture_draws_only_with_original_four_corners() {
    reset();
    sat_quad3_t q=quad(3,12);
    sat_indexed_solid_render3d_t p=render();
    uint8_t emitted=99u;
    EQ(sat_draw_indexed_textured_quad3(&q,&p,&g_texture[1],&emitted),SAT_OK);
    EQ(emitted,1u);
    EQ(g_opaque,1);
    EQ(g_srca[0],20u);
    EQ(g_x[0],3u);
    EQ(g_near_calls,0);
    EQ(g_screen_calls,0);

    /* One near-plane crossing corner must NOT become a triangle with the
     * original texture stretched across it, even if a clipper says count=1. */
    reset();
    q.v[0].z=FX(7);
    emitted=99u;
    EQ(sat_draw_indexed_textured_quad3(&q,&p,&g_texture[1],&emitted),SAT_OK);
    EQ(emitted,0u);
    EQ(g_project_calls,0);
    EQ(g_opaque,0);
    q.v[0].z=FX(12);

    /* A corner just past the viewport edge is still drawn: the VDP1's system
     * clipping trims the sprite, and refusing it made patterned floors vanish
     * whenever the camera reached the near edge of a platform. */
    reset();
    q.v[1].x=FX(161);
    emitted=99u;
    EQ(sat_draw_indexed_textured_quad3(&q,&p,&g_texture[1],&emitted),SAT_OK);
    EQ(emitted,1u);
    EQ(g_project_calls,1);
    EQ(g_opaque,1);

    /* Far enough out, though, the corner leaves the VDP1 command range once
     * the screen center is added, so the caller's subdivision fallback takes
     * over instead. */
    reset();
    q.v[1].x=FX(900);
    emitted=99u;
    EQ(sat_draw_indexed_textured_quad3(&q,&p,&g_texture[1],&emitted),SAT_OK);
    EQ(emitted,0u);
    EQ(g_project_calls,1);
    EQ(g_opaque,0);
    q.v[1].x=FX(5);

    /* The ordinary and VDP2 faded submission paths share the safety gate. */
    reset();
    p.color_calc_slot=4u;
    EQ(sat_draw_indexed_textured_quad3(&q,&p,&g_texture[0],&emitted),SAT_OK);
    EQ(emitted,1u);
    EQ(g_faded,1);
    EQ(g_last_slot,4u);
}

/* The scene flush fallback draws what the textured attempt followed by
 * sat_draw_polygon_quad3 draws, but projects only once when every corner
 * clears the near plane. */
static void textured_fallback_shares_projection() {
    using saturn::graphics::scene3d::draw_textured_quad_or_solid;
    sat_quad3_t q=quad(3,12);
    sat_indexed_solid_render3d_t p=render();
    reset();
    EQ(draw_textured_quad_or_solid(q,p,&g_texture[1],nullptr,0x8123u),SAT_OK);
    EQ(g_opaque,1);
    EQ(g_polygons,0);

    q.v[1].x=FX(900);
    reset();
    g_screen_mode=2;
    EQ(draw_textured_quad_or_solid(q,p,&g_texture[1],nullptr,0x8123u),SAT_OK);
    EQ(g_opaque,0);
    EQ(g_polygons,2);
    EQ(g_polygon_color,0x8123u);
    EQ(g_project_calls,1);
    EQ(g_near_calls,0);
    EQ(g_screen_calls,1);

    /* The two-step reference: same pieces, repeated near clip and projection. */
    reset();
    g_screen_mode=2;
    uint8_t drawn=99u;
    EQ(sat_draw_indexed_textured_quad3(&q,&p,&g_texture[1],&drawn),SAT_OK);
    EQ(drawn,0u);
    EQ(sat_draw_polygon_quad3(&q,&p,0x8123u),SAT_OK);
    EQ(g_polygons,2);
    EQ(g_project_calls,2);
    EQ(g_near_calls,1);

    reset();
    EQ(draw_textured_quad_or_solid(q,p,&g_texture[1],nullptr,0u),SAT_OK);
    EQ(g_polygons,0);
    EQ(g_screen_calls,0);

    reset();
    g_polygon_status=SAT_ERR_CAPACITY;
    EQ(draw_textured_quad_or_solid(q,p,&g_texture[1],nullptr,0x8123u),SAT_ERR_CAPACITY);
    q.v[1].x=FX(5);

    /* A corner behind the near plane takes the general near-clipped polygon. */
    reset();
    q.v[0].z=FX(7);
    EQ(draw_textured_quad_or_solid(q,p,&g_texture[1],nullptr,0x8123u),SAT_OK);
    EQ(g_opaque,0);
    EQ(g_near_calls,1);
    EQ(g_polygons,1);

    /* Gouraud keeps the public entry's opaque-LUT4 contract. */
    reset();
    const uint16_t gouraud[4]={};
    p.color_calc_slot=4u;
    EQ(draw_textured_quad_or_solid(q,p,&g_texture[1],gouraud,0x8123u),SAT_ERR_INVALID_ARG);
    EQ(g_polygons,0);
}

static void patterned_texture_invalid_input_and_command_failure() {
    reset();
    sat_quad3_t q=quad(0,12);
    sat_indexed_solid_render3d_t p=render();
    uint8_t emitted=99u;
    EQ(sat_draw_indexed_textured_quad3(nullptr,&p,&g_texture[0],&emitted),
       SAT_ERR_INVALID_ARG);
    EQ(emitted,0u);
    p.width=1u;
    EQ(sat_draw_indexed_textured_quad3(&q,&p,&g_texture[0],&emitted),
       SAT_ERR_INVALID_ARG);
    EQ(g_project_calls,0);
    p=render();
    g_submit_status=SAT_ERR_CAPACITY;
    EQ(sat_draw_indexed_textured_quad3(&q,&p,&g_texture[0],&emitted),
       SAT_ERR_CAPACITY);
    EQ(emitted,0u);
    EQ(g_opaque,1);
}

static void quadrant_upload_owns_correct_source_rows_and_palette() {
    reset();
    uint8_t pixels[16u*20u]={0};
    for(uint8_t row=0u;row<16u;++row) for(uint8_t col=0u;col<16u;++col)
        pixels[static_cast<uint32_t>(row)*20u+col]=
            static_cast<uint8_t>(row*16u+col);
    sat_vdp1_texture_t tiles[4]={};
    uint8_t scratch[64]={};
    g_upload_calls=0;
    EQ(sat_upload_indexed8_quadrants(
        pixels,16u,16u,20u,5u,tiles,scratch,sizeof(scratch)),SAT_OK);
    EQ(g_upload_calls,4);
    for(uint8_t tile=0u;tile<4u;++tile) {
        EQ(tiles[tile].width,8u);
        EQ(tiles[tile].height,8u);
        EQ(g_uploaded_palette[tile],5u);
        EQ(g_uploaded_width[tile],8u);
        EQ(g_uploaded_height[tile],8u);
        const uint8_t row=tile/2u,col=tile%2u;
        for(uint8_t y=0u;y<8u;++y) for(uint8_t x=0u;x<8u;++x)
            EQ(g_upload_bytes[tile][y*8u+x],
               pixels[static_cast<uint32_t>(row*8u+y)*20u+col*8u+x]);
    }
}
static void quadrant_upload_rejects_bad_source_and_short_scratch_atomically() {
    reset();
    uint8_t pixels[256]={0},scratch[64]={0};
    sat_vdp1_texture_t tiles[4]={};
    g_upload_calls=0;
    EQ(sat_upload_indexed8_quadrants(
        pixels,16u,16u,16u,4u,tiles,scratch,63u),SAT_ERR_CAPACITY);
    EQ(g_upload_calls,0);
    EQ(sat_upload_indexed8_quadrants(
        pixels,16u,16u,15u,4u,tiles,scratch,64u),SAT_ERR_INVALID_ARG);
    EQ(g_upload_calls,0);
    EQ(sat_upload_indexed8_quadrants(
        pixels,16u,15u,16u,4u,tiles,scratch,64u),SAT_ERR_INVALID_ARG);
    EQ(g_upload_calls,0);
}

static sat_indexed_tiled_quad3_t tiled_regions() {
    static sat_vdp1_texture_t whole={100u,16u,16u,4u,1u,0u};
    static sat_vdp1_texture_t quarter[4]={
        {101u,8u,8u,4u,1u,0u},{102u,8u,8u,4u,1u,0u},
        {103u,8u,8u,4u,1u,0u},{104u,8u,8u,4u,1u,0u}
    };
    sat_indexed_tiled_quad3_t p={};
    p.full=&whole;
    for(uint8_t i=0u;i<4u;++i) p.tiles[i]=&quarter[i];
    return p;
}
static void tiled_texture_fast_path_submits_original_once() {
    reset();
    const sat_quad3_t q=quad(3,12);
    const sat_indexed_solid_render3d_t p=render();
    const sat_indexed_tiled_quad3_t regions=tiled_regions();
    uint8_t submitted=99u;
    EQ(sat_draw_indexed_tiled_quad3(&q,&p,&regions,&submitted),SAT_OK);
    EQ(submitted,1u);
    EQ(g_opaque,1);
    EQ(g_srca[0],100u);
    EQ(g_near_calls,0);
    EQ(g_screen_calls,0);
    EQ(g_project_calls,1);
}
static void tiled_texture_preserves_actual_regions_at_near_boundary() {
    reset();
    sat_quad3_t q=quad(3,12);
    /* The corner at A is behind the 8-unit near guard; only TL touches
     * that corner. All three other 8x8 subregions have safe full UV maps. */
    q.v[0].z=FX(7);
    const sat_indexed_solid_render3d_t p=render();
    const sat_indexed_tiled_quad3_t regions=tiled_regions();
    uint8_t submitted=99u;
    EQ(sat_draw_indexed_tiled_quad3(&q,&p,&regions,&submitted),SAT_OK);
    EQ(submitted,3u);
    EQ(g_opaque,3);
    EQ(g_srca[0],102u); /* top right */
    EQ(g_srca[1],103u); /* bottom left */
    EQ(g_srca[2],104u); /* bottom right */
    EQ(g_near_calls,0);
    EQ(g_project_calls,3);
}
static void tiled_texture_preserves_regions_at_screen_boundary() {
    reset();
    sat_quad3_t q=quad(3,12);
    /* Merely crossing the screen edge no longer costs the pattern: one
     * command goes out whole and the VDP1 clips it. */
    q.v[1].x=FX(162);
    const sat_indexed_solid_render3d_t p=render();
    const sat_indexed_tiled_quad3_t regions=tiled_regions();
    uint8_t submitted=99u;
    EQ(sat_draw_indexed_tiled_quad3(&q,&p,&regions,&submitted),SAT_OK);
    EQ(submitted,1u);
    EQ(g_opaque,1);
    EQ(g_srca[0],100u);

    /* Stretched far enough past the bound, the whole-quad command would be
     * clamped, so the subregions that do fit are drawn with their OWN
     * textures. The original full texture MUST NOT be stretched over them. */
    reset();
    q.v[1].x=FX(900);
    submitted=99u;
    EQ(sat_draw_indexed_tiled_quad3(&q,&p,&regions,&submitted),SAT_OK);
    EQ(submitted,3u);
    EQ(g_opaque,3);
    EQ(g_srca[0],101u); /* top left */
    EQ(g_srca[1],103u); /* bottom left */
    EQ(g_srca[2],104u); /* bottom right */
}
static void tiled_texture_rejects_inconsistent_region_dimensions() {
    reset();
    const sat_quad3_t q=quad(3,12);
    const sat_indexed_solid_render3d_t p=render();
    sat_indexed_tiled_quad3_t regions=tiled_regions();
    sat_vdp1_texture_t bad=*regions.tiles[2];
    bad.width=16u;
    regions.tiles[2]=&bad;
    uint8_t submitted=99u;
    EQ(sat_draw_indexed_tiled_quad3(&q,&p,&regions,&submitted),
       SAT_ERR_INVALID_ARG);
    EQ(submitted,0u);
    EQ(g_project_calls,0);
    regions=tiled_regions();
    bad=*regions.tiles[0];
    bad.palette=7u;
    regions.tiles[0]=&bad;
    EQ(sat_draw_indexed_tiled_quad3(&q,&p,&regions,&submitted),
       SAT_ERR_INVALID_ARG);
    EQ(g_project_calls,0);
}
static void tiled_texture_propagates_capacity_without_faking_success() {
    reset();
    sat_quad3_t q=quad(3,12);
    const sat_indexed_solid_render3d_t p=render();
    const sat_indexed_tiled_quad3_t regions=tiled_regions();
    uint8_t submitted=99u;
    g_submit_status=SAT_ERR_CAPACITY;
    EQ(sat_draw_indexed_tiled_quad3(&q,&p,&regions,&submitted),
       SAT_ERR_CAPACITY);
    EQ(submitted,0u);
    EQ(g_opaque,1);
    reset();
    q.v[0].z=FX(7);
    g_submit_status=SAT_ERR_CAPACITY;
    EQ(sat_draw_indexed_tiled_quad3(&q,&p,&regions,&submitted),
       SAT_ERR_CAPACITY);
    EQ(submitted,0u);
    EQ(g_opaque,1);
}
/* 32x8 source in a 4x4 grid: cell k holds index k+1, except cell 5 (all
 * transparent) and cell 6 (indices 1 and 3 alternating). Palette entry i is
 * red i, blue 31-i. */
static void grid_upload_splits_cells_and_averages_colour() {
    reset();
    uint8_t pixels[32u*8u]={0};
    for(uint8_t y=0u;y<8u;++y) for(uint8_t x=0u;x<32u;++x) {
        const uint8_t cell=static_cast<uint8_t>((y/2u)*4u+x/8u);
        uint8_t v=static_cast<uint8_t>(cell+1u);
        if(cell==5u) v=0u;
        if(cell==6u) v=((x+y)&1u)?3u:1u;
        pixels[y*32u+x]=v;
    }
    uint16_t palette[256]={0};
    for(uint16_t i=0u;i<256u;++i)
        palette[i]=static_cast<uint16_t>((i&31u)|(((31u-(i&31u))&31u)<<10));
    sat_vdp1_texture_t cells[16]={};
    uint16_t colours[16]={0};
    uint8_t scratch[16]={0};
    g_upload_calls=0;
    EQ(sat_upload_indexed8_grid(pixels,32u,8u,32u,6u,4u,cells,scratch,
                                sizeof(scratch),palette,colours),SAT_OK);
    EQ(g_upload_calls,16);
    for(uint8_t cell=0u;cell<16u;++cell) {
        EQ(cells[cell].width,8u);
        EQ(cells[cell].height,2u);
        EQ(g_uploaded_palette[cell],6u);
        const uint8_t row=cell/4u,col=cell%4u;
        for(uint8_t y=0u;y<2u;++y) for(uint8_t x=0u;x<8u;++x)
            EQ(g_upload_bytes[cell][y*8u+x],
               pixels[(row*2u+y)*32u+col*8u+x]);
    }
    EQ(colours[0],(uint16_t)(0x8000u|1u|(30u<<10)));
    EQ(colours[15],(uint16_t)(0x8000u|16u|(15u<<10)));
    EQ(colours[5],0u);                                /* all transparent */
    EQ(colours[6],(uint16_t)(0x8000u|2u|(29u<<10)));  /* mean of 1 and 3 */

    g_upload_calls=0;
    EQ(sat_upload_indexed8_grid(pixels,32u,8u,32u,6u,3u,cells,scratch,
                                sizeof(scratch),palette,colours),SAT_ERR_INVALID_ARG);
    EQ(sat_upload_indexed8_grid(pixels,24u,8u,32u,6u,4u,cells,scratch,
                                sizeof(scratch),palette,colours),SAT_ERR_INVALID_ARG);
    EQ(sat_upload_indexed8_grid(pixels,32u,8u,32u,6u,4u,cells,scratch,
                                sizeof(scratch),nullptr,colours),SAT_ERR_INVALID_ARG);
    EQ(sat_upload_indexed8_grid(pixels,32u,8u,32u,6u,4u,cells,scratch,
                                15u,palette,colours),SAT_ERR_CAPACITY);
    EQ(g_upload_calls,0);
}

static sat_vdp1_texture_t g_grid_cells[16];
static uint16_t g_grid_colours[16];
static sat_indexed_tiled_quad3_t grid_regions() {
    static sat_vdp1_texture_t whole={400u,32u,8u,4u,1u,0u};
    for(uint8_t i=0u;i<16u;++i) {
        g_grid_cells[i]=(sat_vdp1_texture_t){
            static_cast<uint16_t>(300u+i),8u,2u,4u,1u,0u};
        g_grid_colours[i]=static_cast<uint16_t>(0x8000u+i);
    }
    sat_indexed_tiled_quad3_t p={};
    p.full=&whole;
    p.grid=4u;
    p.cells=g_grid_cells;
    return p;
}
static void grid_texture_keeps_every_uncut_cell_and_fills_the_cut_one() {
    reset();
    sat_quad3_t q=quad(3,12);
    const sat_indexed_solid_render3d_t p=render();
    sat_indexed_tiled_quad3_t regions=grid_regions();
    uint8_t submitted=99u;
    /* Whole face safe: the full texture, once. */
    EQ(sat_draw_indexed_tiled_quad3(&q,&p,&regions,&submitted),SAT_OK);
    EQ(submitted,1u);
    EQ(g_srca[0],400u);

    /* Only corner TL behind the near plane: a 2x2 split would lose a
     * quarter of the face, the 4x4 grid loses one cell of sixteen. */
    reset();
    q.v[0].z=FX(7);
    EQ(sat_draw_indexed_tiled_quad3(&q,&p,&regions,&submitted),SAT_OK);
    EQ(submitted,15u);
    EQ(g_opaque,15);
    for(uint8_t i=0u;i<15u;++i) EQ(g_srca[i],(uint16_t)(301u+i));
    EQ(g_polygons,0);  /* no colours: the cut cell stays a hole */

    reset();
    regions.cell_rgb555=g_grid_colours;
    EQ(sat_draw_indexed_tiled_quad3(&q,&p,&regions,&submitted),SAT_OK);
    EQ(submitted,15u);
    EQ(g_polygons,1);
    EQ(g_polygon_color,0x8000u);  /* cell 0's colour */

    reset();
    sat_indexed_solid_render3d_t opaque=render();
    opaque.sprite_flags=SAT_SPRITE_FLAG_OPAQUE|SAT_SPRITE_FLAG_HIGH_SPEED_SHRINK;
    EQ(sat_draw_indexed_tiled_quad3(&q,&opaque,&regions,&submitted),SAT_OK);
    EQ(submitted,15u);
    EQ(g_polygons,1);
    EQ(g_polygon_color,0x8000u);
    reset();
    opaque.sprite_flags|=SAT_SPRITE_FLAG_MESH;
    EQ(sat_draw_indexed_tiled_quad3(&q,&opaque,&regions,&submitted),SAT_OK);
    EQ(g_polygons,0);

    /* Translucent faces never fill: an RGB polygon has no colour-calc slot. */
    reset();
    sat_indexed_solid_render3d_t faded=render();
    faded.color_calc_slot=2u;
    EQ(sat_draw_indexed_tiled_quad3(&q,&faded,&regions,&submitted),SAT_OK);
    EQ(g_faded,15);
    EQ(g_polygons,0);
}
static void grid_texture_projects_shared_corners_once() {
    sat_mat4_t perspective={};
    perspective.m[0]=SAT_FX16_ONE;perspective.m[5]=SAT_FX16_ONE;perspective.m[14]=SAT_FX16_ONE;
    sat_indexed_solid_render3d_t p=render();
    p.view_proj=&perspective;
    sat_indexed_tiled_quad3_t regions=grid_regions();
    regions.cell_rgb555=g_grid_colours;
    saturn::core::g_state.initialized=true;
    saturn::core::g_state.config.width=320u;saturn::core::g_state.config.height=224u;
    reset();
    sat_quad3_t q=quad(3,12);
    q.v[0].z=FX(7);q.v[0].x=FX(-3);q.v[2].y=-FX(1);
    uint8_t submitted=0u;
    EQ(sat_draw_indexed_tiled_quad3(&q,&p,&regions,&submitted),SAT_OK);
    /* Whole-face try projects once; no cell needs the projector. */
    EQ(g_project_calls,0);
    EQ(submitted,15u);EQ(g_opaque,15);EQ(g_polygons,1);EQ(g_polygon_color,0x8000u);
    /* Each sprite has the projection of its own bilinear cell corners. */
    auto point=[&](int col,int row,int axis) {
        auto c=[&](int k){return (int64_t)(axis==0?q.v[k].x:axis==1?q.v[k].y:q.v[k].z);};
        const int64_t top=c(0)*(4-col)+c(1)*col,bottom=c(3)*(4-col)+c(2)*col;
        return (sat_fx16_t)((top*(4-row)+bottom*row)/16);
    };
    for(int cell=1,drawn=0;cell<16;++cell,++drawn) {
        const int row=cell/4,col=cell%4;
        const int cc[4][2]={{col,row},{col+1,row},{col+1,row+1},{col,row+1}};
        sat_quad3_t corners={};
        for(int k=0;k<4;++k)
            corners.v[k]=(sat_vec3_t){point(cc[k][0],cc[k][1],0),point(cc[k][0],cc[k][1],1),point(cc[k][0],cc[k][1],2)};
        sat_quad2_t expected={};
        CHECK(saturn::core::render3d::project_quad(perspective.m,&corners,320,224,&expected));
        EQ(g_srca[drawn],(uint16_t)(300u+cell));
        for(int k=0;k<4;++k){EQ(g_sprite_x[drawn][k],expected.x[k]);EQ(g_sprite_y[drawn][k],expected.y[k]);}
    }
    saturn::core::g_state=saturn::core::RuntimeState{};
}
static void tiled_grid_skips_offscreen_panels_before_splitting() {
    sat_mat4_t perspective={};
    perspective.m[0]=SAT_FX16_ONE;perspective.m[5]=SAT_FX16_ONE;perspective.m[14]=SAT_FX16_ONE;
    sat_indexed_solid_render3d_t p=render();
    p.view_proj=&perspective;
    sat_indexed_tiled_quad3_t regions=grid_regions();
    regions.cell_rgb555=g_grid_colours;
    saturn::core::g_state.initialized=true;
    saturn::core::g_state.config.width=p.width;
    saturn::core::g_state.config.height=p.height;
    reset();
    sat_quad3_t q=quad(20,12);
    q.v[0].z=q.v[3].z=FX(7);
    uint8_t submitted=99u;
    EQ(sat_draw_indexed_tiled_quad3(&q,&p,&regions,&submitted),SAT_OK);
    EQ(submitted,0u);
    EQ(g_near_calls,0);
    EQ(g_polygons,0);
    EQ(g_opaque,0);
    saturn::core::g_state=saturn::core::RuntimeState{};
}
static void tiled_quadrants_fill_a_cut_quadrant_with_its_colour() {
    reset();
    sat_quad3_t q=quad(3,12);
    q.v[0].z=FX(7);
    const sat_indexed_solid_render3d_t p=render();
    sat_indexed_tiled_quad3_t regions=tiled_regions();
    static const uint16_t colours[4]={0x8011u,0x8012u,0x8013u,0x8014u};
    regions.cell_rgb555=colours;
    uint8_t submitted=99u;
    EQ(sat_draw_indexed_tiled_quad3(&q,&p,&regions,&submitted),SAT_OK);
    EQ(submitted,3u);
    EQ(g_srca[0],102u);
    EQ(g_polygons,1);
    EQ(g_polygon_color,0x8011u);
}
static void grid_texture_rejects_bad_descriptors() {
    reset();
    const sat_quad3_t q=quad(3,12);
    const sat_indexed_solid_render3d_t p=render();
    uint8_t submitted=99u;
    sat_indexed_tiled_quad3_t regions=grid_regions();
    regions.grid=3u;
    EQ(sat_draw_indexed_tiled_quad3(&q,&p,&regions,&submitted),SAT_ERR_INVALID_ARG);
    regions=grid_regions();
    regions.cells=nullptr;
    EQ(sat_draw_indexed_tiled_quad3(&q,&p,&regions,&submitted),SAT_ERR_INVALID_ARG);
    regions=grid_regions();
    g_grid_cells[9].width=16u;
    EQ(sat_draw_indexed_tiled_quad3(&q,&p,&regions,&submitted),SAT_ERR_INVALID_ARG);
    regions=grid_regions();
    g_grid_cells[9].palette=5u;
    EQ(sat_draw_indexed_tiled_quad3(&q,&p,&regions,&submitted),SAT_ERR_INVALID_ARG);
    EQ(g_project_calls,0);
}
/* Inside a capture every world-quad draw queues its quad with the material
 * it would have drawn, and draws nothing itself. */
static void direct_draws_queue_into_an_open_capture() {
    reset();
    const sat_quad3_t q=quad(3,12);
    sat_indexed_solid_render3d_t p=render();
    p.color_calc_slot=3u;
    const uint16_t g[4]={1u,2u,3u,4u};
    const sat_indexed_tiled_quad3_t regions=tiled_regions();
    uint8_t out=0u;
    g_capturing=true;

    EQ(sat_draw_polygon_quad3(&q,&p,0x8123u),SAT_OK);
    EQ(g_captured_material.kind,SAT_SCENE3D_RGB);
    EQ(g_captured_material.rgb555,0x8123u);
    EQ(g_captured_material.color_calc_slot,SAT_INDEXED_SOLID_OPAQUE);
    CHECK(g_captured_material.vertex_gouraud==nullptr);
    EQ(sat_draw_polygon_quad3_gouraud(&q,&p,0x8124u,g),SAT_OK);
    CHECK(g_captured_material.vertex_gouraud==g);
    EQ(sat_draw_indexed_solid_quad3(&q,&p,&g_texture[1]),SAT_OK);
    EQ(g_captured_material.kind,SAT_SCENE3D_INDEXED_SOLID);
    CHECK(g_captured_material.texture==&g_texture[1]);
    EQ(g_captured_material.color_calc_slot,3u);
    /* The flags a scene material may carry, so its near-clipped faces
     * (drawn through here) keep them. */
    p.sprite_flags=SAT_SPRITE_FLAG_MESH|SAT_SPRITE_FLAG_HIGH_SPEED_SHRINK;
    EQ(sat_draw_indexed_textured_quad3(&q,&p,&g_texture[0],&out),SAT_OK);
    EQ(out,1u);
    EQ(g_captured_material.kind,SAT_SCENE3D_INDEXED_TEXTURED);
    EQ(g_captured_material.sprite_flags,SAT_SPRITE_FLAG_MESH|SAT_SPRITE_FLAG_HIGH_SPEED_SHRINK);
    p.sprite_flags=SAT_SPRITE_FLAG_MESH;
    out=0u;
    EQ(sat_draw_indexed_tiled_quad3(&q,&p,&regions,&out),SAT_OK);
    EQ(out,1u);
    EQ(g_captured_material.kind,SAT_SCENE3D_INDEXED_TILED);
    CHECK(g_captured_material.tiled==&regions);
    EQ(g_captured,5);
    EQ(g_polygons+g_gouraud_polygons+g_opaque+g_faded,0);
    EQ(g_near_calls+g_project_calls,0);

    /* Invalid input is still refused before any queueing. */
    EQ(sat_draw_polygon_quad3(nullptr,&p,0x8123u),SAT_ERR_INVALID_ARG);
    EQ(g_captured,5);
    /* A full queue is the draw's result; nothing counts as drawn. */
    g_capture_status=SAT_ERR_CAPACITY;
    out=0u;
    EQ(sat_draw_indexed_textured_quad3(&q,&p,&g_texture[0],&out),SAT_ERR_CAPACITY);
    EQ(out,0u);
    /* Closed capture: straight to the VDP1 again. */
    g_capturing=false;
    EQ(sat_draw_indexed_solid_quad3(&q,&p,&g_texture[1]),SAT_OK);
    EQ(g_faded,1);
    EQ(g_last_sprite_flags,SAT_SPRITE_FLAG_MESH);
}
static void mesh_uses_immutable_geometry_and_sorts_depth() {
    reset();
    sat_vec3_t vertices[8];
    uint16_t indices[8]={0,1,2,3,4,5,6,7};
    const sat_quad3_t far=quad(5,20),near=quad(2,10);
    for(int v=0;v<4;++v) { vertices[v]=far.v[v];vertices[v+4]=near.v[v]; }
    sat_mesh_t mesh={vertices,indices,8u,8u,2u,2u};
    uint16_t mats[2]={1u,0u},order[2]={0,0};
    uint32_t depths[2]={0,0};
    sat_indexed_solid_mesh3d_draw_t p=mesh_params(mats,order,depths);
    p.position=(sat_vec3_t){FX(7),0,0};
    const sat_vec3_t unchanged=vertices[0];
    EQ(sat_draw_indexed_solid_mesh3(&mesh,&p),SAT_OK);
    EQ(g_opaque,2);
    EQ(g_srca[0],20u);
    EQ(g_srca[1],10u);
    EQ(g_x[0],12u);
    EQ(g_x[1],9u);
    EQ(order[0],0u);
    EQ(order[1],1u);
    EQ(vertices[0].x,unchanged.x);
    EQ(vertices[0].z,unchanged.z);
}
static void mesh_bucket_painter_keeps_equal_depth_source_order() {
    reset();
    sat_vec3_t vertices[12]={};
    uint16_t indices[12]={
        0u,1u,2u,3u,4u,5u,6u,7u,8u,9u,10u,11u};
    const sat_quad3_t a=quad(1,20),b=quad(5,20),c=quad(9,20);
    for(int v=0;v<4;++v) {
        vertices[v]=a.v[v];
        vertices[v+4]=b.v[v];
        vertices[v+8]=c.v[v];
    }
    sat_mesh_t mesh={vertices,indices,12u,12u,3u,3u};
    uint16_t mats[3]={0u,1u,0u},order[3]={99u,99u,99u};
    uint32_t depths[3]={0u,0u,0u};
    sat_indexed_solid_mesh3d_draw_t p=mesh_params(mats,order,depths);
    EQ(sat_draw_indexed_solid_mesh3(&mesh,&p),SAT_OK);
    EQ(g_opaque,3);
    EQ(order[0],0u);
    EQ(order[1],1u);
    EQ(order[2],2u);
    EQ(g_x[0],1u);
    EQ(g_x[1],5u);
    EQ(g_x[2],9u);
    /* Equal depths collapse into one bucket; depth[] is documented scratch. */
    EQ(depths[0],depths[1]);
    EQ(depths[1],depths[2]);
}
static void mesh_invalid_face_or_material_is_atomic() {
    reset();
    sat_vec3_t vertices[8]={};
    uint16_t indices[8]={0,1,2,3,4,5,6,7};
    uint16_t mats[2]={0u,3u},order[2]={0,0};
    uint32_t depths[2]={0,0};
    sat_mesh_t mesh={vertices,indices,8u,8u,2u,2u};
    sat_indexed_solid_mesh3d_draw_t p=mesh_params(mats,order,depths);
    EQ(sat_draw_indexed_solid_mesh3(&mesh,&p),SAT_ERR_INVALID_ARG);
    EQ(g_near_calls,0);
    mats[1]=1u;
    indices[7]=8u;
    EQ(sat_draw_indexed_solid_mesh3(&mesh,&p),SAT_ERR_INVALID_ARG);
    EQ(g_near_calls,0);
    indices[7]=7u;
    p.order=nullptr;
    EQ(sat_draw_indexed_solid_mesh3(&mesh,&p),SAT_ERR_INVALID_ARG);
    EQ(g_near_calls,0);
}
static sat_indexed_box3_t box3() {
    sat_indexed_box3_t b={};
    b.top_center=(sat_vec3_t){FX(4),FX(4),FX(18)};
    b.half_extents=(sat_vec3_t){FX(2),FX(2),FX(3)};
    b.top_material=&g_texture[0];
    b.x_material=&g_texture[1];
    b.z_material=&g_texture[0];
    return b;
}
static void indexed_box_owns_visibility_winding_and_material_selection() {
    reset();
    const sat_indexed_box3_t b=box3();
    sat_indexed_solid_render3d_t p=render();
    p.eye=(sat_vec3_t){FX(20),FX(30),FX(40)};
    EQ(sat_draw_indexed_box3(&b,&p),SAT_OK);
    EQ(g_near_calls,3);
    EQ(g_opaque,3);
    EQ(g_srca[0],20u); /* camera-facing +X wall */
    EQ(g_srca[1],10u); /* camera-facing +Z wall */
    EQ(g_srca[2],10u); /* top */
    EQ(g_x[0],6u);
    EQ(g_x[1],6u);
    EQ(g_x[2],2u);

    reset();
    p.eye=(sat_vec3_t){FX(-20),FX(1),FX(0)};
    EQ(sat_draw_indexed_box3(&b,&p),SAT_OK);
    EQ(g_near_calls,2); /* no false lid below the platform top */
    EQ(g_opaque,2);
    EQ(g_x[0],2u); /* camera-facing -X wall */
    EQ(g_x[1],2u); /* camera-facing -Z wall */
}
static void indexed_box_rejects_bad_geometry_before_emitting() {
    reset();
    sat_indexed_box3_t b=box3();
    sat_indexed_solid_render3d_t p=render();
    b.half_extents.x=0;
    EQ(sat_draw_indexed_box3(&b,&p),SAT_ERR_INVALID_ARG);
    b=box3(); b.top_center.z=INT32_MAX;
    EQ(sat_draw_indexed_box3(&b,&p),SAT_ERR_INVALID_ARG);
    b=box3(); b.top_material=nullptr;
    EQ(sat_draw_indexed_box3(&b,&p),SAT_ERR_INVALID_ARG);
    b=box3();
    EQ(sat_draw_indexed_box3(nullptr,&p),SAT_ERR_INVALID_ARG);
    EQ(g_near_calls,0);
    EQ(g_opaque,0);
}
static void indexed_box_propagates_capacity_without_attempting_other_faces() {
    reset();
    const sat_indexed_box3_t b=box3();
    sat_indexed_solid_render3d_t p=render();
    g_submit_status=SAT_ERR_CAPACITY;
    EQ(sat_draw_indexed_box3(&b,&p),SAT_ERR_CAPACITY);
    EQ(g_opaque,1);
    EQ(g_near_calls,1);
}
static void rgb_clut_gouraud_preserves_texture_and_corners() {
    reset();
    sat_quad3_t q=quad(3,12);
    sat_indexed_solid_render3d_t p=render();
    sat_vdp1_texture_t texture=g_texture[0];texture.format=SAT_VDP1_TEXTURE_LUT4;
    const uint16_t g[4]={0x4210,0x421f,0x7e10,0x43f0};
    uint8_t drawn=0;
    EQ(sat_draw_indexed_textured_quad3_gouraud(&q,&p,&texture,g,&drawn),SAT_OK);
    EQ(drawn,1);EQ(g_srca[0],texture.srca);
    for(int i=0;i<4;++i)EQ(g_last_gouraud[i],g[i]);
    texture.format=SAT_VDP1_TEXTURE_INDEXED8;
    EQ(sat_draw_indexed_textured_quad3_gouraud(&q,&p,&texture,g,&drawn),SAT_ERR_INVALID_ARG);
    EQ(drawn,0);
    texture.format=SAT_VDP1_TEXTURE_LUT4;
    g_capturing=true;
    EQ(sat_draw_indexed_textured_quad3_gouraud(&q,&p,&texture,g,&drawn),SAT_OK);
    EQ(g_captured_material.kind,SAT_SCENE3D_INDEXED_TEXTURED);
    CHECK(g_captured_material.vertex_gouraud==g);
    g_capturing=false;
}
static void wide_face_is_cut_to_a_box_before_projection() {
    reset();
    sat_mat4_t perspective={};
    perspective.m[0]=SAT_FX16_ONE;   /* clip x = x */
    perspective.m[5]=SAT_FX16_ONE;   /* clip y = y */
    perspective.m[14]=SAT_FX16_ONE;  /* clip w = z */
    sat_indexed_solid_render3d_t p=render();
    p.view_proj=&perspective;
    /* A wall at depth 10 that runs 5000 units to the right: its far corners
     * would project far past the +/-2047 clamp, which bends its edges. */
    sat_quad3_t wall={};
    wall.v[0]=(sat_vec3_t){FX(-1),FX(1),FX(10)};
    wall.v[1]=(sat_vec3_t){FX(5000),FX(1),FX(10)};
    wall.v[2]=(sat_vec3_t){FX(5000),FX(-1),FX(10)};
    wall.v[3]=(sat_vec3_t){FX(-1),FX(-1),FX(10)};
    EQ(sat_draw_polygon_quad3(&wall,&p,0x8421u),SAT_OK);
    /* x*320/(2*10) <= 1024 holds up to x = 64. */
    CHECK(g_max_projected_x<=FX(64)+SAT_FX16_ONE);
    CHECK(g_project_calls>=1);
    /* A face already inside the box is left whole. */
    reset();
    sat_quad3_t small=quad(-1,10);
    EQ(sat_draw_polygon_quad3(&small,&p,0x8421u),SAT_OK);
    EQ(g_project_calls,1);
}
static void configured_screen_reuses_side_clip_transforms() {
    sat_mat4_t perspective={};
    perspective.m[0]=SAT_FX16_ONE;perspective.m[5]=SAT_FX16_ONE;perspective.m[14]=SAT_FX16_ONE;
    sat_indexed_solid_render3d_t p=render();
    p.view_proj=&perspective;
    saturn::core::g_state.initialized=true;
    saturn::core::g_state.config.width=320u;saturn::core::g_state.config.height=224u;
    /* A face inside the box projects exactly as the full projector would. */
    reset();
    const sat_quad3_t small=quad(-1,10);
    EQ(sat_draw_polygon_quad3(&small,&p,0x8421u),SAT_OK);
    EQ(g_project_calls,0);EQ(g_screen_in_count,1);
    sat_quad2_t expected={};
    CHECK(saturn::core::render3d::project_quad(perspective.m,&small,320,224,&expected));
    for(int i=0;i<4;++i){EQ(g_screen_in[0].x[i],expected.x[i]);EQ(g_screen_in[0].y[i],expected.y[i]);}
    /* A cut face's pieces stay inside the unclamped range. */
    reset();
    sat_quad3_t wall={};
    wall.v[0]=(sat_vec3_t){FX(-1),FX(1),FX(10)};
    wall.v[1]=(sat_vec3_t){FX(5000),FX(1),FX(10)};
    wall.v[2]=(sat_vec3_t){FX(5000),FX(-1),FX(10)};
    wall.v[3]=(sat_vec3_t){FX(-1),FX(-1),FX(10)};
    EQ(sat_draw_polygon_quad3(&wall,&p,0x8421u),SAT_OK);
    EQ(g_project_calls,0);CHECK(g_screen_in_count>=1);
    for(int n=0;n<g_screen_in_count;++n)
        for(int i=0;i<4;++i) CHECK(g_screen_in[n].x[i]<=1025 && g_screen_in[n].x[i]>=-1025);
    /* A view smaller than the screen projects for its own size. */
    reset();
    p.height=112u;
    EQ(sat_draw_polygon_quad3(&small,&p,0x8421u),SAT_OK);
    EQ(g_project_calls,0);EQ(g_screen_in_count,1);
    CHECK(saturn::core::render3d::project_quad(perspective.m,&small,320,112,&expected));
    for(int i=0;i<4;++i){EQ(g_screen_in[0].x[i],expected.x[i]);EQ(g_screen_in[0].y[i],expected.y[i]);}
    saturn::core::g_state=saturn::core::RuntimeState{};
}
static void offscreen_scale_is_configurable_and_validated() {
    EQ(sat_render3d_offscreen_scale(),6u);
    EQ(sat_render3d_set_offscreen_scale(0u),SAT_ERR_INVALID_ARG);
    EQ(sat_render3d_set_offscreen_scale(7u),SAT_ERR_INVALID_ARG);
    EQ(sat_render3d_offscreen_scale(),6u);

    /* A corner 2.5 viewports out: drawn whole under the default 6 ... */
    sat_quad3_t q=quad(3,12);
    sat_indexed_solid_render3d_t p=render();
    q.v[1].x=FX(400);
    reset();
    uint8_t emitted=99u;
    EQ(sat_draw_indexed_textured_quad3(&q,&p,&g_texture[1],&emitted),SAT_OK);
    EQ(emitted,1u);

    /* ... but handed to the caller's fallback once the bound is 2, while a
     * corner just past the edge still goes to the VDP1. */
    EQ(sat_render3d_set_offscreen_scale(2u),SAT_OK);
    EQ(sat_render3d_offscreen_scale(),2u);
    reset();
    emitted=99u;
    EQ(sat_draw_indexed_textured_quad3(&q,&p,&g_texture[1],&emitted),SAT_OK);
    EQ(emitted,0u);
    EQ(g_opaque,0);
    q.v[1].x=FX(161);
    reset();
    emitted=99u;
    EQ(sat_draw_indexed_textured_quad3(&q,&p,&g_texture[1],&emitted),SAT_OK);
    EQ(emitted,1u);
    EQ(sat_render3d_set_offscreen_scale(6u),SAT_OK);
}

int main() {
    wide_face_is_cut_to_a_box_before_projection();
    configured_screen_reuses_side_clip_transforms();
    rgb_clut_gouraud_preserves_texture_and_corners();
    quad_validates_and_draws_opaque();
    faded_quad_and_multiple_screen_triangles();
    invisible_and_hardware_errors();
    rgb_polygon_clips_like_solid_quads();
    gouraud_survives_clipping();
    patterned_texture_draws_only_with_original_four_corners();
    textured_fallback_shares_projection();
    patterned_texture_invalid_input_and_command_failure();
    quadrant_upload_owns_correct_source_rows_and_palette();
    quadrant_upload_rejects_bad_source_and_short_scratch_atomically();
    tiled_texture_fast_path_submits_original_once();
    tiled_texture_preserves_actual_regions_at_near_boundary();
    tiled_texture_preserves_regions_at_screen_boundary();
    tiled_texture_rejects_inconsistent_region_dimensions();
    tiled_texture_propagates_capacity_without_faking_success();
    grid_upload_splits_cells_and_averages_colour();
    grid_texture_keeps_every_uncut_cell_and_fills_the_cut_one();
    grid_texture_projects_shared_corners_once();
    tiled_grid_skips_offscreen_panels_before_splitting();
    tiled_quadrants_fill_a_cut_quadrant_with_its_colour();
    grid_texture_rejects_bad_descriptors();
    direct_draws_queue_into_an_open_capture();
    mesh_uses_immutable_geometry_and_sorts_depth();
    mesh_bucket_painter_keeps_equal_depth_source_order();
    mesh_invalid_face_or_material_is_atomic();
    indexed_box_owns_visibility_winding_and_material_selection();
    indexed_box_rejects_bad_geometry_before_emitting();
    indexed_box_propagates_capacity_without_attempting_other_faces();
    offscreen_scale_is_configurable_and_validated();
    puts("test_render3d_indexed: 29 tests passed");
    return 0;
}

extern "C" sat_result_t sat_draw_sprite_distorted_gouraud(const sat_distorted_sprite_cmd_t* cmd,const uint16_t* g) { for(int i=0;i<4;++i)g_last_gouraud[i]=g[i]; return sat_draw_sprite_distorted(cmd); }
