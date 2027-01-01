#include <array>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <stdint.h>
#include "saturn/scene3d_faces.h"
#include "src/graphics/vdp1/projected.hpp"
#include "src/graphics/3d/scene/capture.hpp"

static uint16_t emitted[64]={};
/* The slot each emission carried, so an instance-wide override can be checked
 * face by face rather than only "it drew something". */
static uint8_t emitted_slot[64]={};
static uint16_t emitted_count=0;
static uint16_t last_sprite_flags=0;
static uint16_t project_calls=0;
static uint16_t project_fail_call=0u;
static uint16_t projected_vertices=0;
static uint16_t clipped_count=0;
static sat_result_t distorted_draw_status=SAT_OK;
static uint16_t last_polygon_flags;
static sat_result_t polygon_draw_status=SAT_OK;
/* 0: the textured-quad stub reports the sprite as not drawable (a corner
 * behind the near plane), the case a fallback colour exists for. */
static uint8_t textured_drawable=1u;

static bool same_texture(const sat_vdp1_texture_t* a,
                         const sat_vdp1_texture_t* b) {
    if (a == nullptr || b == nullptr) return a == b;
    return a->srca == b->srca && a->width == b->width &&
           a->height == b->height && a->palette == b->palette &&
           a->valid == b->valid;
}

static bool same_tiled(const sat_indexed_tiled_quad3_t* a,
                       const sat_indexed_tiled_quad3_t* b) {
    if (a == nullptr || b == nullptr) return a == b;
    if (!same_texture(a->full,b->full)) return false;
    for (uint8_t i=0u;i<4u;++i)
        if (!same_texture(a->tiles[i],b->tiles[i])) return false;
    return true;
}

static bool same_face(const sat_scene3d_face_t& a,
                      const sat_scene3d_face_t& b) {
    if (a.projected_safe != b.projected_safe ||
        a.cached_projected != b.cached_projected ||
        a.gouraud_valid != b.gouraud_valid ||
        a.material.kind != b.material.kind ||
        a.material.rgb555 != b.material.rgb555 ||
        a.material.color_calc_slot != b.material.color_calc_slot ||
        a.material.sprite_flags != b.material.sprite_flags ||
        a.material.vertex_gouraud != nullptr ||
        b.material.vertex_gouraud != nullptr ||
        !same_texture(a.material.texture, b.material.texture) ||
        !same_tiled(a.material.tiled, b.material.tiled)) return false;
    for (uint8_t i=0u;i<4u;++i) {
        // world is carried only for the clipping fallback.
        if ((!a.projected_safe &&
             (a.world.v[i].x != b.world.v[i].x ||
              a.world.v[i].y != b.world.v[i].y ||
              a.world.v[i].z != b.world.v[i].z)) ||
            a.projected.x[i] != b.projected.x[i] ||
            a.projected.y[i] != b.projected.y[i] ||
            (a.gouraud_valid != 0u && a.gouraud[i] != b.gouraud[i])) return false;
    }
    return true;
}

extern "C" void sat_vec3_normalize(sat_vec3_t* out,const sat_vec3_t* in) {
    *out=*in;
    if (in->z>0 && !in->x && !in->y) out->z=SAT_FX16_ONE;
    else if (in->z<0 && !in->x && !in->y) out->z=-SAT_FX16_ONE;
}
extern "C" sat_result_t sat_mat4_transform_vec4(
    const sat_mat4_t* matrix,const sat_vec4_t* v,sat_vec4_t* out) {
    *out=*v;
    out->x+=matrix->m[3];out->y+=matrix->m[7];out->z+=matrix->m[11];
    return SAT_OK;
}
extern "C" sat_result_t sat_project_vertices(
    const sat_mat4_t* vp, const sat_vec3_t* points,
    uint16_t count, sat_projected_vertex_t* out) {
    ++project_calls;
    if(project_fail_call && project_calls==project_fail_call)
        return SAT_ERR_UNSUPPORTED;
    projected_vertices=static_cast<uint16_t>(projected_vertices+count);
    for (uint16_t i=0;i<count;++i) {
        out[i].x=static_cast<int16_t>(points[i].x>>16);
        out[i].y=static_cast<int16_t>(points[i].y>>16);
        out[i].w=vp->m[0]<0 ? -points[i].z : points[i].z;
    }
    return SAT_OK;
}
extern "C" sat_result_t sat_draw_sprite_distorted(
    const sat_distorted_sprite_cmd_t* cmd) {
    last_sprite_flags=cmd->flags;
    if (distorted_draw_status!=SAT_OK) return distorted_draw_status;
    emitted_slot[emitted_count]=SAT_INDEXED_SOLID_OPAQUE;
    emitted[emitted_count++]=cmd->texture->srca;
    return SAT_OK;
}
extern "C" sat_result_t sat_draw_sprite_distorted_color_calc(
    const sat_distorted_sprite_cmd_t* cmd,uint8_t slot) {
    last_sprite_flags=cmd->flags;
    assert(slot<8u);
    emitted_slot[emitted_count]=slot;
    emitted[emitted_count++]=cmd->texture->srca;
    return SAT_OK;
}
extern "C" sat_result_t sat_draw_quad2_polygon(
    const sat_quad2_t*,uint16_t color) {
    if (polygon_draw_status!=SAT_OK) return polygon_draw_status;
    emitted[emitted_count++]=color;
    return SAT_OK;
}
extern "C" sat_result_t sat_draw_quad2_polygon_effects(
    const sat_quad2_t* quad, uint16_t color, uint16_t flags) {
    last_polygon_flags=flags;
    return sat_draw_quad2_polygon(quad,color);
}
extern "C" sat_result_t sat_draw_quad2_polygon_gouraud_effects(
    const sat_quad2_t*, uint16_t color, const uint16_t[4], uint16_t flags) {
    last_polygon_flags=flags;
    emitted[emitted_count++]=color;
    return SAT_OK;
}
extern "C" sat_result_t sat_draw_indexed_solid_quad3(
    const sat_quad3_t*,const sat_indexed_solid_render3d_t*,
    const sat_vdp1_texture_t* tex) {
    ++clipped_count;
    emitted[emitted_count++]=tex->srca;
    return SAT_OK;
}
extern "C" sat_result_t sat_draw_polygon_quad3(
    const sat_quad3_t*,const sat_indexed_solid_render3d_t*,uint16_t rgb555) {
    ++clipped_count;
    emitted[emitted_count++]=rgb555;
    return SAT_OK;
}
extern "C" sat_result_t sat_draw_polygon_quad3_effects(
    const sat_quad3_t* quad,const sat_indexed_solid_render3d_t* p,
    uint16_t rgb555,uint16_t flags) {
    last_polygon_flags=flags;
    return sat_draw_polygon_quad3(quad,p,rgb555);
}
extern "C" sat_result_t sat_draw_polygon_quad3_gouraud_effects(
    const sat_quad3_t*,const sat_indexed_solid_render3d_t*,uint16_t rgb555,
    const uint16_t*,uint16_t flags) {
    last_polygon_flags=flags;
    ++clipped_count;
    emitted[emitted_count++]=rgb555;
    return SAT_OK;
}
extern "C" sat_result_t sat_draw_indexed_textured_quad3(
    const sat_quad3_t*,const sat_indexed_solid_render3d_t*,
    const sat_vdp1_texture_t* tex,uint8_t* drawn) {
    if(drawn) *drawn=textured_drawable;
    if(textured_drawable) emitted[emitted_count++]=tex->srca;
    return SAT_OK;
}
extern "C" sat_result_t sat_draw_indexed_tiled_quad3(
    const sat_quad3_t*,const sat_indexed_solid_render3d_t*,
    const sat_indexed_tiled_quad3_t* tiled,uint8_t* drawn) {
    if(drawn) *drawn=1u;
    emitted[emitted_count++]=tiled->full->srca;
    return SAT_OK;
}
extern "C" sat_result_t sat_indexed_box3_faces(
    const sat_indexed_box3_t* box,const sat_vec3_t*,
    sat_quad3_t faces[3],const sat_vdp1_texture_t* tex[3],uint8_t* count) {
    assert(box && faces && tex && count);
    *count=2u;
    for(uint8_t i=0;i<2u;++i) {
        tex[i]=i?box->z_material:box->x_material;
        for(uint8_t v=0;v<4u;++v) faces[i].v[v]=(sat_vec3_t){0,0,10*SAT_FX16_ONE};
    }
    return SAT_OK;
}
static sat_quad3_t quad(int32_t z) {
    const sat_fx16_t depth=static_cast<sat_fx16_t>(z*SAT_FX16_ONE);
    const sat_fx16_t unit=SAT_FX16_ONE;
    const sat_quad3_t q={{{-unit,-unit,depth},
                          {unit,-unit,depth},
                          {unit,unit,depth},
                          {-unit,unit,depth}}};
    return q;
}
static uint16_t verified_owner_generation=0u;
static sat_result_t validate_owner_for_test(
    void*,uint16_t slot,uint16_t generation,
    const sat_vdp1_texture_t* expected) {
    return slot==0u && generation==verified_owner_generation &&
           expected && expected->valid ? SAT_OK:SAT_ERR_INVALID_ARG;
}

static sat_vec3_t v3(double x,double y,double z) {
    return sat_vec3_t{static_cast<sat_fx16_t>(x*SAT_FX16_ONE),
                      static_cast<sat_fx16_t>(y*SAT_FX16_ONE),
                      static_cast<sat_fx16_t>(z*SAT_FX16_ONE)};
}

/* sat_scene3d_faces_submit_quad_split with the real near clipper. The stub
 * projection puts a point's depth in w = z. */
static void split_faces_sort_by_their_own_depth() {
    sat_scene3d_faces_t scene={};
    sat_scene3d_face_t storage[24]={};
    uint32_t keys[24]={};
    uint16_t order[24]={};
    sat_mat4_t vp={};
    vp.m[0]=SAT_FX16_ONE;
    const sat_vec3_t eye={0,0,0};
    const sat_vec3_t forward={0,0,SAT_FX16_ONE};
    sat_vdp1_texture_t actor_tex={};
    actor_tex.valid=1u;
    actor_tex.srca=30u;
    const sat_scene3d_material_t actor_mat={
        SAT_SCENE3D_INDEXED_SOLID,0u,&actor_tex,nullptr,
        SAT_INDEXED_SOLID_OPAQUE,nullptr};
    const sat_scene3d_material_t deck_mat={
        SAT_SCENE3D_RGB,0x8111u,nullptr,nullptr,SAT_INDEXED_SOLID_OPAQUE,nullptr};
    /* A deck running from z=2 to z=20 under an actor standing at z=16. */
    const sat_quad3_t deck={{v3(-1,-1,2),v3(1,-1,2),v3(1,-1,20),v3(-1,-1,20)}};
    const sat_quad3_t actor={{v3(-1,-1,16),v3(1,-1,16),v3(1,1,16),v3(-1,1,16)}};
    const sat_plane3_t actor_front={v3(0,0,15),v3(0,0,1)};

    /* Whole, the deck sorts by its centre (z=11) and paints over the actor. */
    assert(sat_scene3d_faces_init(&scene,storage,keys,order,24u)==SAT_OK);
    assert(sat_scene3d_faces_begin(&scene,&vp,&eye,&forward,
        SAT_FX16_ONE,320u,224u)==SAT_OK);
    emitted_count=0u;
    assert(sat_scene3d_faces_submit_quad(&scene,&deck,&deck_mat,0u)==SAT_OK);
    assert(sat_scene3d_faces_submit_quad(&scene,&actor,&actor_mat,0u)==SAT_OK);
    assert(sat_scene3d_faces_flush(&scene)==SAT_OK);
    assert(emitted_count==2u && emitted[0]==30u && emitted[1]==0x8111u);

    /* Cut at the actor's front: the far piece paints first, then the
     * actor, then the near piece. One quad per side, no triangles. */
    assert(sat_scene3d_faces_begin(&scene,&vp,&eye,&forward,
        SAT_FX16_ONE,320u,224u)==SAT_OK);
    emitted_count=0u;
    assert(sat_scene3d_faces_submit_quad_split(
        &scene,&deck,&deck_mat,0u,&actor_front,1u)==SAT_OK);
    assert(scene.count==2u);
    assert(sat_scene3d_faces_submit_quad(&scene,&actor,&actor_mat,0u)==SAT_OK);
    assert(sat_scene3d_faces_flush(&scene)==SAT_OK);
    assert(emitted_count==3u && emitted[0]==0x8111u &&
           emitted[1]==30u && emitted[2]==0x8111u);

    assert(sat_scene3d_faces_begin(&scene,&vp,&eye,&forward,
        SAT_FX16_ONE,320u,224u)==SAT_OK);
    /* A plane the face does not cross keeps it whole and unchanged. */
    const sat_plane3_t beyond={v3(0,0,30),v3(0,0,1)};
    assert(sat_scene3d_faces_submit_quad_split(
        &scene,&deck,&deck_mat,0u,&beyond,1u)==SAT_OK);
    assert(scene.count==1u);
    assert(storage[0].projected.x[2]==1 && storage[0].projected.y[2]==-1);
    /* Cutting a corner off: a triangle one side, a pentagon (quad plus
     * triangle) the other. */
    const sat_quad3_t wall={{v3(-1,-1,10),v3(1,-1,10),v3(1,1,10),v3(-1,1,10)}};
    const sat_plane3_t corner={v3(0.5,0.5,0),v3(0.70710678,0.70710678,0)};
    assert(sat_scene3d_faces_submit_quad_split(
        &scene,&wall,&deck_mat,0u,&corner,1u)==SAT_OK);
    assert(scene.count==1u+3u);
    /* Four planes: three columns cuts and one row cut make a 4x2 grid. */
    const sat_plane3_t grid[4]={
        {v3(-0.5,0,0),v3(1,0,0)},{v3(0,0,0),v3(1,0,0)},
        {v3(0.5,0,0),v3(1,0,0)},{v3(0,0,0),v3(0,1,0)}};
    assert(sat_scene3d_faces_submit_quad_split(
        &scene,&wall,&deck_mat,0u,grid,4u)==SAT_OK);
    assert(scene.count==4u+8u);

    /* The cut drops UVs and per-vertex shading: refuse, don't smear. */
    sat_scene3d_material_t textured=actor_mat;
    textured.kind=SAT_SCENE3D_INDEXED_TEXTURED;
    assert(sat_scene3d_faces_submit_quad_split(
        &scene,&wall,&textured,0u,&corner,1u)==SAT_ERR_UNSUPPORTED);
    const uint16_t gouraud[4]={0u,0u,0u,0u};
    sat_scene3d_material_t shaded=deck_mat;
    shaded.vertex_gouraud=gouraud;
    assert(sat_scene3d_faces_submit_quad_split(
        &scene,&wall,&shaded,0u,&corner,1u)==SAT_ERR_UNSUPPORTED);
    const sat_plane3_t flat={v3(0,0,0),v3(0,0,0)};
    assert(sat_scene3d_faces_submit_quad_split(
        &scene,&wall,&deck_mat,0u,&flat,1u)==SAT_ERR_INVALID_ARG);
    const sat_plane3_t five[5]={grid[0],grid[1],grid[2],grid[3],corner};
    assert(sat_scene3d_faces_submit_quad_split(
        &scene,&wall,&deck_mat,0u,five,5u)==SAT_ERR_INVALID_ARG);
    assert(scene.count==12u);

    /* Pieces beyond the queue: nothing is queued at all. */
    for (uint16_t i=scene.count;i<23u;++i)
        assert(sat_scene3d_faces_submit_quad(&scene,&wall,&deck_mat,0u)==SAT_OK);
    assert(sat_scene3d_faces_submit_quad_split(
        &scene,&deck,&deck_mat,0u,&actor_front,1u)==SAT_ERR_CAPACITY);
    assert(scene.count==23u);
    assert(sat_scene3d_faces_flush(&scene)==SAT_OK);
    emitted_count=0u;
}

/* A capture queues what the direct draws hand it at the capture's pass, and
 * the scene cannot flush (its own draws would be captured) until it ends. */
static void capture_queues_draws_at_its_pass() {
    using saturn::graphics::scene3d::capture_quad;
    sat_scene3d_faces_t scene={};
    sat_scene3d_face_t storage[4]={};
    uint32_t keys[4]={};
    uint16_t order[4]={};
    sat_mat4_t vp={};
    vp.m[0]=SAT_FX16_ONE;
    const sat_vec3_t eye={0,0,0};
    const sat_vec3_t forward={0,0,SAT_FX16_ONE};
    const sat_scene3d_material_t hud={
        SAT_SCENE3D_RGB,0x8222u,nullptr,nullptr,SAT_INDEXED_SOLID_OPAQUE,nullptr};
    const sat_scene3d_material_t world={
        SAT_SCENE3D_RGB,0x8333u,nullptr,nullptr,SAT_INDEXED_SOLID_OPAQUE,nullptr};
    const sat_quad3_t near_q=quad(2),far_q=quad(10);
    sat_result_t result=SAT_ERR_BUSY;

    assert(sat_scene3d_faces_init(&scene,storage,keys,order,4u)==SAT_OK);
    assert(!capture_quad(near_q,hud,&result));  /* nothing open */
    assert(sat_scene3d_capture_begin(&scene,3u)==SAT_ERR_INVALID_ARG); /* not begun */
    assert(sat_scene3d_faces_begin(&scene,&vp,&eye,&forward,
        SAT_FX16_ONE,320u,224u)==SAT_OK);
    assert(sat_scene3d_capture_begin(&scene,SAT_SCENE3D_PASS_MAX+1u)==SAT_ERR_INVALID_ARG);
    assert(sat_scene3d_faces_submit_quad(&scene,&far_q,&world,0u)==SAT_OK);
    assert(sat_scene3d_capture_begin(&scene,3u)==SAT_OK);
    assert(sat_scene3d_capture_begin(&scene,3u)==SAT_ERR_BUSY);
    assert(capture_quad(near_q,hud,&result) && result==SAT_OK);
    assert(scene.count==2u);
    assert(sat_scene3d_faces_flush(&scene)==SAT_ERR_BUSY);
    assert(scene.active);
    uint16_t captured=0u;
    assert(sat_scene3d_capture_end(&scene,&captured)==SAT_OK && captured==1u);
    assert(sat_scene3d_capture_end(&scene,&captured)==SAT_ERR_INVALID_ARG);
    assert(!capture_quad(near_q,hud,&result));
    emitted_count=0u;
    assert(sat_scene3d_faces_flush(&scene)==SAT_OK);
    /* Captured at pass 3: after the pass-0 face even though it is nearer
     * the camera only because of the pass, and with its own colour. */
    assert(emitted_count==2u && emitted[0]==0x8333u && emitted[1]==0x8222u);

    /* A full queue is reported to the draw. */
    assert(sat_scene3d_faces_begin(&scene,&vp,&eye,&forward,
        SAT_FX16_ONE,320u,224u)==SAT_OK);
    assert(sat_scene3d_capture_begin(&scene,0u)==SAT_OK);
    for (int i=0;i<4;++i) assert(capture_quad(far_q,world,&result) && result==SAT_OK);
    assert(capture_quad(far_q,world,&result) && result==SAT_ERR_CAPACITY);
    assert(sat_scene3d_capture_end(&scene,&captured)==SAT_OK && captured==4u);
    assert(sat_scene3d_faces_flush(&scene)==SAT_OK);
    emitted_count=0u;
}

static void lut4_gouraud_corners_are_owned_by_scene() {
    sat_scene3d_face_t entries[4]={};uint32_t keys[4]={};uint16_t order[4]={};
    sat_scene3d_faces_t scene={};
    assert(sat_scene3d_faces_init(&scene,entries,keys,order,4)==SAT_OK);
    sat_mat4_t vp={};vp.m[0]=SAT_FX16_ONE;
    sat_vec3_t eye={0,0,0},forward={0,0,SAT_FX16_ONE};
    assert(sat_scene3d_faces_begin(&scene,&vp,&eye,&forward,SAT_FX16_ONE,320,224)==SAT_OK);
    sat_vdp1_texture_t texture={};texture.valid=1;texture.format=SAT_VDP1_TEXTURE_LUT4;texture.srca=72;
    uint16_t corners[4]={0x4210,0x421f,0x7e10,0x43f0};
    sat_scene3d_material_t material={};material.kind=SAT_SCENE3D_INDEXED_TEXTURED;
    material.texture=&texture;material.vertex_gouraud=corners;material.color_calc_slot=SAT_INDEXED_SOLID_OPAQUE;
    const sat_quad3_t q=quad(10);
    assert(sat_scene3d_faces_submit_quad(&scene,&q,&material,0)==SAT_OK);
    assert(scene.count==1 && entries[0].gouraud_valid);
    for(int i=0;i<4;++i)assert(entries[0].gouraud[i]==corners[i]);
    corners[0]=0;
    assert(entries[0].gouraud[0]==0x4210 && entries[0].material.vertex_gouraud==nullptr);
    assert(sat_scene3d_faces_flush(&scene)==SAT_OK);
    texture.format=SAT_VDP1_TEXTURE_INDEXED8;
    assert(sat_scene3d_faces_begin(&scene,&vp,&eye,&forward,SAT_FX16_ONE,320,224)==SAT_OK);
    assert(sat_scene3d_faces_submit_quad(&scene,&q,&material,0)==SAT_ERR_INVALID_ARG);
    assert(scene.count==0);
}
static void instance_projection_proof_matches_individual_faces() {
    sat_scene3d_face_t fast_faces[16]={},reference_faces[16]={};
    uint32_t fast_keys[16]={},reference_keys[16]={};
    uint16_t fast_order[16]={},reference_order[16]={};
    sat_scene3d_faces_t fast={},reference={};
    assert(sat_scene3d_faces_init(&fast,fast_faces,fast_keys,fast_order,16)==SAT_OK);
    assert(sat_scene3d_faces_init(&reference,reference_faces,reference_keys,reference_order,16)==SAT_OK);
    sat_mat4_t vp={};vp.m[0]=SAT_FX16_ONE;
    const sat_vec3_t eye={0,0,0},forward={0,0,SAT_FX16_ONE};
    sat_vdp1_texture_t texture={};texture.valid=1;texture.srca=33;
    uint16_t indices[64]={},materials[16]={};
    for(unsigned i=0;i<64;++i)indices[i]=(uint16_t)(i%4);
    const int positions[]={-1025,-640,-5,0,620,863,864,1024};
    // Include positive sums beyond int32 and painter saturation, as well as
    // the exact near plane. The proven path must match individual admission.
    const int32_t depths[]={SAT_FX16_ONE,2*SAT_FX16_ONE,1073741695,INT32_MAX};
    for(int x:positions)for(int kind=0;kind<2;++kind)for(int mode=0;mode<3;++mode)
        for(int32_t depth:depths) {
        sat_vec3_t vertices[5]={
            {x*SAT_FX16_ONE,0,depth},
            {(x+4)*SAT_FX16_ONE,0,depth},
            {(x+4)*SAT_FX16_ONE,4*SAT_FX16_ONE,depth},
            {x*SAT_FX16_ONE,4*SAT_FX16_ONE,depth},
            {0,0,depth}};
        if(mode==1)vertices[0].z=SAT_FX16_ONE/2;
        if(mode==2)vertices[4]={3000*SAT_FX16_ONE,0,-SAT_FX16_ONE}; // unused vertex cannot cull valid faces
        sat_mesh_t mesh={};mesh.vertices=vertices;mesh.indices=indices;
        mesh.vertex_cap=mesh.vertex_count=5;mesh.face_cap=mesh.face_count=16;
        sat_scene3d_material_t material={};material.kind=kind?SAT_SCENE3D_INDEXED_SOLID:SAT_SCENE3D_RGB;
        material.texture=&texture;material.rgb555=0x8123;material.color_calc_slot=SAT_INDEXED_SOLID_OPAQUE;
        sat_scene3d_instance_t instance={};instance.mesh=&mesh;instance.materials=&material;
        instance.material_count=1;instance.face_materials=materials;
        sat_projected_vertex_t screen[5]={};
        assert(sat_scene3d_faces_begin(&fast,&vp,&eye,&forward,SAT_FX16_ONE,320,224)==SAT_OK);
        assert(sat_scene3d_faces_begin(&reference,&vp,&eye,&forward,SAT_FX16_ONE,320,224)==SAT_OK);
        assert(sat_scene3d_faces_submit_instance(&fast,&instance,SAT_SCENE3D_SLOT_INHERIT,screen,nullptr)==SAT_OK);
        sat_quad3_t quad={{vertices[0],vertices[1],vertices[2],vertices[3]}};
        for(unsigned f=0;f<16;++f)assert(sat_scene3d_faces_submit_quad(&reference,&quad,&material,0)==SAT_OK);
        assert(fast.count==reference.count && fast.culled_faces==reference.culled_faces && fast.clipped_faces==reference.clipped_faces);
        for(unsigned f=0;f<fast.count;++f) {
            assert(same_face(fast_faces[f],reference_faces[f]));assert(fast_keys[f]==reference_keys[f]);
        }
        emitted_count=0;
        assert(sat_scene3d_faces_flush(&fast)==SAT_OK);
        assert(sat_scene3d_faces_flush(&reference)==SAT_OK);
    }
    emitted_count=0;
}

static void compiled_materials_preserve_emission_and_residency() {
    sat_vdp1_texture_t texture[2]={};
    sat_scene3d_material_t materials[2]={};
    for(unsigned i=0;i<2;++i) {
        texture[i].valid=1;texture[i].width=8;texture[i].height=8;
        texture[i].format=SAT_VDP1_TEXTURE_LUT4;texture[i].palette=0x180u+i;
        texture[i].srca=31u+i;
        materials[i].kind=SAT_SCENE3D_INDEXED_TEXTURED;
        materials[i].color_calc_slot=SAT_INDEXED_SOLID_OPAQUE;
        materials[i].texture=&texture[i];
    }
    materials[1].sprite_flags=SAT_SPRITE_FLAG_MESH;
    sat_scene3d_material_programs_t table={};
    sat_scene3d_material_program_t programs[2]={};
    assert(sat_scene3d_material_programs_init(&table,materials,2,programs,1)==SAT_ERR_CAPACITY);
    assert(!table.valid);
    assert(sat_scene3d_material_programs_init(&table,materials,2,programs,2)==SAT_OK);
    assert(table.valid && table.all_compiled);
    assert(programs[1].command[0]==2 && programs[1].command[1]==0x018C); // the shaded form of command[2]
    assert(programs[1].command[2]==0x0188 && programs[1].command[3]==0x181);
    assert(programs[1].command[4]==32 && programs[1].command[5]==0x0108);
    sat_quad3_t world=quad(2);
    uint16_t indices[64],map[16];
    for(unsigned i=0;i<64;++i)indices[i]=i%4;
    for(unsigned i=0;i<16;++i)map[i]=i%2;
    sat_mesh_t mesh={};mesh.vertices=world.v;mesh.indices=indices;
    mesh.vertex_count=mesh.vertex_cap=4;mesh.face_count=mesh.face_cap=16;
    sat_scene3d_instance_binding_t binding={};
    assert(sat_scene3d_instance_binding_init(&binding,&mesh,materials,2,map)==SAT_OK);
    binding.programs=&table;
    sat_scene3d_instance_t instance={};instance.mesh=&mesh;instance.materials=materials;
    instance.material_count=2;instance.face_materials=map;instance.validated_binding=&binding;
    sat_scene3d_face_t entries[3][16]={};uint32_t keys[3][16]={};uint16_t order[3][16]={};
    sat_scene3d_faces_t scene[3]={};sat_projected_vertex_t screen[4]={};
    sat_mat4_t vp={};vp.m[0]=SAT_FX16_ONE;
    const sat_vec3_t eye={},forward={0,0,SAT_FX16_ONE};
    for(unsigned i=0;i<3;++i) {
        assert(sat_scene3d_faces_init(&scene[i],entries[i],keys[i],order[i],16)==SAT_OK);
        assert(sat_scene3d_faces_begin(&scene[i],&vp,&eye,&forward,SAT_FX16_ONE,320,224)==SAT_OK);
    }
    assert(sat_scene3d_faces_submit_instance(&scene[0],&instance,SAT_SCENE3D_SLOT_INHERIT,screen,nullptr)==SAT_OK);
    auto reference=instance;reference.validated_binding=nullptr;
    assert(sat_scene3d_faces_submit_instance(&scene[1],&reference,SAT_SCENE3D_SLOT_INHERIT,screen,nullptr)==SAT_OK);
    sat_scene3d_prepare_batch_t batch={};batch.faces=entries[0];batch.keys=keys[0];
    batch.capacity=16;batch.metrics.prepared_faces=16;
    assert(sat_scene3d_faces_merge_prepared(&scene[2],&batch)==SAT_OK);
    for(unsigned i=0;i<16;++i) {
        assert(entries[0][i].program_valid && entries[2][i].program_valid);
        assert(entries[0][i].program==&programs[map[i]] && entries[2][i].program==entries[0][i].program);
        assert(!entries[1][i].program_valid && keys[0][i]==keys[1][i]);
        for(unsigned c=0;c<4;++c) {
            assert(entries[0][i].projected.x[c]==entries[1][i].projected.x[c]);
            assert(entries[0][i].projected.y[c]==entries[1][i].projected.y[c]);
        }
    }
    emitted_count=0;
    for(auto& s:scene)assert(sat_scene3d_faces_flush(&s)==SAT_OK);
    assert(emitted_count==48);
    for(unsigned i=0;i<16;++i)assert(emitted[i]==emitted[16+i] && emitted[i]==emitted[32+i]);
    assert(sat_scene3d_faces_begin(&scene[0],&vp,&eye,&forward,SAT_FX16_ONE,320,224)==SAT_OK);
    assert(sat_scene3d_faces_submit_instance(&scene[0],&instance,SAT_SCENE3D_SLOT_INHERIT,screen,nullptr)==SAT_OK);
    // An instance-wide color slot keeps general dispatch even when every
    // underlying immutable material has a compiled opaque entry.
    scene[0].count=0;
    assert(sat_scene3d_faces_submit_instance(&scene[0],&instance,2u,screen,nullptr)==SAT_OK);
    for(const auto& entry:entries[0])assert(!entry.program_valid && entry.material.color_calc_slot==2u);
    emitted_count=0;assert(sat_scene3d_faces_flush(&scene[0])==SAT_OK);
    for(unsigned i=0;i<16;++i)assert(emitted_slot[i]==2u);
    assert(sat_scene3d_faces_begin(&scene[0],&vp,&eye,&forward,SAT_FX16_ONE,320,224)==SAT_OK);
    assert(sat_scene3d_faces_submit_instance(&scene[0],&instance,SAT_SCENE3D_SLOT_INHERIT,screen,nullptr)==SAT_OK);
    texture[1].valid=0;emitted_count=0;
    assert(sat_scene3d_faces_flush(&scene[0])==SAT_ERR_INVALID_ARG && emitted_count==0);
    texture[1].valid=1;
    assert(sat_scene3d_faces_begin(&scene[0],&vp,&eye,&forward,SAT_FX16_ONE,320,224)==SAT_OK);
    table.count=1;
    assert(sat_scene3d_faces_submit_instance(&scene[0],&instance,SAT_SCENE3D_SLOT_INHERIT,screen,nullptr)==SAT_ERR_INVALID_ARG);
    table.count=2;
    const uint16_t shades[4]={1,2,3,4};materials[1].vertex_gouraud=shades;
    assert(sat_scene3d_instance_binding_init(&binding,&mesh,materials,2,map)==SAT_OK);
    binding.programs=&table;
    assert(sat_scene3d_material_programs_init(&table,materials,2,programs,2)==SAT_OK);
    assert(!table.all_compiled && !programs[1].texture);
    assert(sat_scene3d_faces_submit_instance(&scene[0],&instance,SAT_SCENE3D_SLOT_INHERIT,screen,nullptr)==SAT_OK);
    assert(entries[0][0].program_valid && !entries[0][1].program_valid && entries[0][1].gouraud_valid);
    emitted_count=0;assert(sat_scene3d_faces_flush(&scene[0])==SAT_OK);emitted_count=0;
    world.v[0].z=SAT_FX16_ONE/2;
    assert(sat_scene3d_faces_begin(&scene[0],&vp,&eye,&forward,SAT_FX16_ONE,320,224)==SAT_OK);
    assert(sat_scene3d_faces_submit_instance(&scene[0],&instance,SAT_SCENE3D_SLOT_INHERIT,screen,nullptr)==SAT_OK);
    for(const auto& entry:entries[0])assert(!entry.program_valid);
    assert(scene[0].clipped_faces==16);
    assert(sat_scene3d_faces_flush(&scene[0])==SAT_OK);emitted_count=0;
    world.v[0].z=2*SAT_FX16_ONE;
    sat_scene3d_owner_span_t spans[1]={};
    assert(sat_scene3d_faces_bind_owner_validator(&scene[0],validate_owner_for_test,nullptr,spans,1)==SAT_OK);
    assert(sat_scene3d_faces_begin(&scene[0],&vp,&eye,&forward,SAT_FX16_ONE,320,224)==SAT_OK);
    assert(sat_scene3d_faces_submit_instance(&scene[0],&instance,SAT_SCENE3D_SLOT_INHERIT,screen,nullptr)==SAT_OK);
    assert(entries[0][0].program_valid);
    assert(sat_scene3d_faces_mark_owner(&scene[0],0,1,0,7,&texture[0])==SAT_OK);
    verified_owner_generation=8;
    assert(sat_scene3d_faces_flush(&scene[0])==SAT_ERR_INVALID_ARG && emitted_count==0);
    texture[0].width=7;
    assert(sat_scene3d_material_programs_init(&table,materials,2,programs,2)==SAT_ERR_INVALID_ARG && !table.valid);
    texture[0].width=8;
    materials[0].kind=SAT_SCENE3D_RGB;
    assert(sat_scene3d_material_programs_init(&table,materials,2,programs,2)==SAT_OK && !programs[0].texture);
    materials[0].kind=SAT_SCENE3D_INDEXED_TEXTURED;materials[0].color_calc_slot=2;
    assert(sat_scene3d_material_programs_init(&table,materials,2,programs,2)==SAT_OK && !programs[0].texture);
    materials[0].color_calc_slot=SAT_INDEXED_SOLID_OPAQUE;
    sat_indexed_tiled_quad3_t tiled={};tiled.full=&texture[0];
    materials[0].kind=SAT_SCENE3D_INDEXED_TILED;materials[0].tiled=&tiled;
    assert(sat_scene3d_material_programs_init(&table,materials,2,programs,2)==SAT_OK);
    assert(programs[0].texture==&texture[0] && programs[0].command[4]==texture[0].srca);
}

static void pre_projected_instance_matches_world_submission() {
    constexpr unsigned capacity=32;
    sat_scene3d_face_t storage[2][capacity]={};
    uint32_t keys[2][capacity]={};uint16_t order[2][capacity]={};
    sat_scene3d_faces_t scenes[2]={};
    sat_mat4_t vp={};vp.m[0]=vp.m[5]=vp.m[14]=SAT_FX16_ONE;
    const sat_vec3_t eye={},forward={0,0,SAT_FX16_ONE};
    for(unsigned i=0;i<2;++i)
        assert(sat_scene3d_faces_init(&scenes[i],storage[i],keys[i],order[i],capacity)==SAT_OK);
    sat_vdp1_texture_t texture={};texture.valid=1;texture.width=texture.height=8;
    texture.format=SAT_VDP1_TEXTURE_LUT4;texture.srca=81;
    sat_scene3d_material_t material={};material.kind=SAT_SCENE3D_INDEXED_TEXTURED;
    material.texture=&texture;material.color_calc_slot=SAT_INDEXED_SOLID_OPAQUE;
    sat_scene3d_material_program_t program[1]={};sat_scene3d_material_programs_t table={};
    assert(sat_scene3d_material_programs_init(&table,&material,1,program,1)==SAT_OK);
    sat_quad3_t world=quad(3);uint16_t indices[64],map[16]={};
    uint8_t double_sided[16]={};double_sided[1]=1;
    // Alternate the winding so the screen cull keeps half the faces.
    for(unsigned i=0;i<64;++i)indices[i]=(i/4)%2 ? 3-i%4 : i%4;
    sat_mesh_t mesh={};mesh.vertices=world.v;mesh.indices=indices;
    mesh.vertex_count=mesh.vertex_cap=4;mesh.face_count=mesh.face_cap=16;
    sat_scene3d_instance_binding_t binding={};
    assert(sat_scene3d_instance_binding_init(&binding,&mesh,&material,1,map)==SAT_OK);
    binding.programs=&table;
    sat_scene3d_instance_t instance={};instance.mesh=&mesh;instance.materials=&material;
    instance.material_count=1;instance.face_materials=map;instance.validated_binding=&binding;
    instance.cull_backfaces=SAT_SCENE3D_CULL_SCREEN;
    instance.double_sided_faces=double_sided;
    sat_projected_vertex_t screen[2][4]={};
    assert(sat_scene3d_faces_begin(&scenes[0],&vp,&eye,&forward,SAT_FX16_ONE,320,224)==SAT_OK);
    assert(sat_scene3d_faces_submit_instance(&scenes[0],&instance,SAT_SCENE3D_SLOT_INHERIT,screen[0],nullptr)==SAT_OK);
    assert(scenes[0].count==9 && scenes[0].culled_faces==7);
    // The mesh vertices are never read once the caller has projected.
    for(auto& screen_vertex:screen[1])screen_vertex=screen[0][&screen_vertex-screen[1]];
    sat_quad3_t garbage=quad(-7);mesh.vertices=garbage.v;
    instance.pre_projected=1;
    auto& scene=scenes[1];
    assert(sat_scene3d_faces_begin(&scene,&vp,&eye,&forward,SAT_FX16_ONE,320,224)==SAT_OK);
    assert(sat_scene3d_faces_submit_instance(&scene,&instance,SAT_SCENE3D_SLOT_INHERIT,screen[1],nullptr)==SAT_OK);
    assert(scene.count==scenes[0].count && scene.culled_faces==scenes[0].culled_faces);
    for(unsigned i=0;i<scene.count;++i) {
        sat_scene3d_face_t a={},b={};
        assert(sat_scene3d_faces_get(&scenes[0],i,&a)==SAT_OK);
        assert(sat_scene3d_faces_get(&scene,i,&b)==SAT_OK);
        assert(a.program_valid && b.program_valid && a.program==b.program);
        assert(std::memcmp(&a.projected,&b.projected,sizeof(a.projected))==0);
        assert(keys[0][i]==keys[1][i]);
    }
    // A world matrix contradicts projected vertices.
    sat_mat4_t identity={};identity.m[0]=identity.m[5]=identity.m[10]=identity.m[15]=SAT_FX16_ONE;
    instance.world=&identity;
    sat_vec3_t world_scratch[4]={};
    assert(sat_scene3d_faces_submit_instance(&scene,&instance,SAT_SCENE3D_SLOT_INHERIT,screen[1],world_scratch)==SAT_ERR_INVALID_ARG);
    instance.world=nullptr;
    // Off the fast path (world culling, or a corner behind the camera) the
    // caller must submit world vertices: nothing is appended.
    const uint16_t count=scene.count,culled=scene.culled_faces;
    instance.cull_backfaces=1u;
    assert(sat_scene3d_faces_submit_instance(&scene,&instance,SAT_SCENE3D_SLOT_INHERIT,screen[1],nullptr)==SAT_ERR_UNSUPPORTED);
    instance.cull_backfaces=SAT_SCENE3D_CULL_SCREEN;
    screen[1][2].w=0;
    assert(sat_scene3d_faces_submit_instance(&scene,&instance,SAT_SCENE3D_SLOT_INHERIT,screen[1],nullptr)==SAT_ERR_UNSUPPORTED);
    assert(scene.count==count && scene.culled_faces==culled);
}

static void projected_hot_queue_matches_general_and_owns_fallbacks() {
    constexpr unsigned capacity=32;
    sat_scene3d_face_t storage[2][capacity]={};
    sat_scene3d_projected_face_t hot[capacity]={};
    uint32_t keys[2][capacity]={};uint16_t order[2][capacity]={};
    sat_scene3d_faces_t scenes[2]={};
    sat_mat4_t vp={};vp.m[0]=SAT_FX16_ONE;
    const sat_vec3_t eye={},forward={0,0,SAT_FX16_ONE};
    for(unsigned i=0;i<2;++i)
        assert(sat_scene3d_faces_init(&scenes[i],storage[i],keys[i],order[i],capacity)==SAT_OK);
    assert(sat_scene3d_faces_use_projected_storage(&scenes[1],hot,capacity-1)==SAT_ERR_INVALID_ARG);
    assert(sat_scene3d_faces_use_projected_storage(&scenes[1],hot,capacity)==SAT_OK);
    sat_vdp1_texture_t texture={};texture.valid=1;texture.width=texture.height=8;
    texture.format=SAT_VDP1_TEXTURE_LUT4;texture.srca=81;
    sat_scene3d_material_t material={};material.kind=SAT_SCENE3D_INDEXED_TEXTURED;
    material.texture=&texture;material.color_calc_slot=SAT_INDEXED_SOLID_OPAQUE;
    sat_scene3d_material_program_t program[1]={};sat_scene3d_material_programs_t table={};
    assert(sat_scene3d_material_programs_init(&table,&material,1,program,1)==SAT_OK);
    sat_quad3_t world=quad(3);uint16_t indices[64],map[16]={};
    for(unsigned i=0;i<64;++i)indices[i]=i%4;
    sat_mesh_t mesh={};mesh.vertices=world.v;mesh.indices=indices;
    mesh.vertex_count=mesh.vertex_cap=4;mesh.face_count=mesh.face_cap=16;
    sat_scene3d_instance_binding_t binding={};
    assert(sat_scene3d_instance_binding_init(&binding,&mesh,&material,1,map)==SAT_OK);
    binding.programs=&table;
    sat_scene3d_instance_t instance={};instance.mesh=&mesh;instance.materials=&material;
    instance.material_count=1;instance.face_materials=map;instance.validated_binding=&binding;
    sat_projected_vertex_t screen[4]={};
    for(unsigned i=0;i<2;++i) {
        auto& scene=scenes[i];
        assert(sat_scene3d_faces_begin(&scene,&vp,&eye,&forward,SAT_FX16_ONE,320,224)==SAT_OK);
        assert(sat_scene3d_faces_submit_instance(&scene,&instance,SAT_SCENE3D_SLOT_INHERIT,screen,nullptr)==SAT_OK);
        sat_scene3d_material_t rgb={};rgb.kind=SAT_SCENE3D_RGB;
        rgb.rgb555=0x8123;rgb.color_calc_slot=SAT_INDEXED_SOLID_OPAQUE;
        const auto floor=quad(5);
        assert(sat_scene3d_faces_submit_quad(&scene,&floor,&rgb,0)==SAT_OK);
        uint16_t shades[4]={1,2,3,4};auto shaded=material;shaded.vertex_gouraud=shades;
        assert(sat_scene3d_faces_submit_quad(&scene,&world,&shaded,0)==SAT_OK);
        shades[0]=99;
        auto clipped=quad(2);clipped.v[0].z=SAT_FX16_ONE/2;
        assert(sat_scene3d_faces_submit_quad(&scene,&clipped,&material,0)==SAT_OK);
        sat_scene3d_face_t copied={};
        assert(sat_scene3d_faces_get(&scene,17,&copied)==SAT_OK && copied.gouraud[0]==1);
        assert(sat_scene3d_faces_get(&scene,19,&copied)==SAT_ERR_INVALID_ARG);
    }
    assert(scenes[1].cold_count==2 && hot[0].kind==SAT_SCENE3D_PROJECTED_PROGRAM &&
        hot[16].kind==SAT_SCENE3D_PROJECTED_RGB && hot[17].kind==SAT_SCENE3D_PROJECTED_COLD);
    for(unsigned i=0;i<19;++i) {
        sat_scene3d_face_t a={},b={};
        assert(sat_scene3d_faces_get(&scenes[0],i,&a)==SAT_OK);
        assert(sat_scene3d_faces_get(&scenes[1],i,&b)==SAT_OK);
        assert(a.program_valid==b.program_valid && a.projected_safe==b.projected_safe);
        if(a.program_valid)assert(a.program==b.program);
        else assert(same_face(a,b));
        assert(keys[0][i]==keys[1][i]);
    }
    // In-place access: full records only, hot entries report NULL.
    for(unsigned i=0;i<19;++i) {
        const sat_scene3d_face_t* full0=sat_scene3d_faces_full(&scenes[0],i);
        assert(full0==&scenes[0].entries[i]);
        const sat_scene3d_face_t* full1=sat_scene3d_faces_full(&scenes[1],i);
        assert((full1!=nullptr)==(hot[i].kind==SAT_SCENE3D_PROJECTED_COLD));
        if(full1)assert(full1==hot[i].cold && same_face(*full0,*full1));
    }
    assert(sat_scene3d_faces_full(&scenes[1],19)==nullptr && sat_scene3d_faces_full(nullptr,0)==nullptr);
    emitted_count=0;
    assert(sat_scene3d_faces_flush(&scenes[0])==SAT_OK);
    const unsigned count=emitted_count;
    assert(sat_scene3d_faces_flush(&scenes[1])==SAT_OK && emitted_count==2*count);
    for(unsigned i=0;i<count;++i)assert(emitted[i]==emitted[count+i]);
    // Cold copies survive release/reuse of a worker's original face storage.
    auto& scene=scenes[1];
    assert(sat_scene3d_faces_begin(&scene,&vp,&eye,&forward,SAT_FX16_ONE,320,224)==SAT_OK);
    sat_scene3d_prepare_batch_t batch={};batch.faces=storage[0];batch.keys=keys[0];
    batch.capacity=capacity;batch.metrics.prepared_faces=19;
    assert(sat_scene3d_faces_merge_prepared(&scene,&batch)==SAT_OK && scene.cold_count==2);
    storage[0][17].gouraud[0]=99;
    sat_scene3d_face_t copied={};
    assert(sat_scene3d_faces_get(&scene,17,&copied)==SAT_OK && copied.gouraud[0]==1);
    texture.valid=0;emitted_count=0;
    assert(sat_scene3d_faces_flush(&scene)==SAT_ERR_INVALID_ARG && emitted_count==0);
    assert(sat_scene3d_faces_use_projected_storage(&scene,nullptr,0)==SAT_OK);
}

static void offscreen_corner_keeps_other_faces_out_of_the_cold_store() {
    constexpr uint16_t capacity=8,faces=5;
    sat_scene3d_face_t cold[1]{};
    sat_scene3d_projected_face_t hot[capacity]{};
    uint32_t keys[capacity]{};uint16_t order[capacity]{};
    sat_scene3d_faces_t scene{};
    assert(sat_scene3d_faces_init(&scene,cold,keys,order,capacity)==SAT_OK);
    assert(sat_scene3d_faces_use_projected_storage(&scene,hot,capacity)==SAT_OK);
    scene.cold_capacity=1;
    sat_mat4_t vp{};vp.m[0]=vp.m[5]=vp.m[14]=SAT_FX16_ONE;
    const sat_vec3_t eye{},forward{0,0,SAT_FX16_ONE};
    sat_vdp1_texture_t texture{};texture.valid=1;texture.width=texture.height=8;
    texture.format=SAT_VDP1_TEXTURE_LUT4;texture.srca=81;
    sat_scene3d_material_t material{};material.kind=SAT_SCENE3D_INDEXED_TEXTURED;
    material.texture=&texture;material.color_calc_slot=SAT_INDEXED_SOLID_OPAQUE;
    sat_scene3d_material_program_t program[1]{};sat_scene3d_material_programs_t table{};
    assert(sat_scene3d_material_programs_init(&table,&material,1,program,1)==SAT_OK);
    const sat_quad3_t near_centre=quad(3);
    sat_vec3_t vertices[8];
    for(unsigned i=0;i<4;++i){
        vertices[i]=near_centre.v[i];
        vertices[4+i]=near_centre.v[i];
    }
    // Past the projection bound, in front of the camera: only this corner's face needs a cold record.
    vertices[7].x=SAT_FX16_ONE*1200;
    // The last face is the unsafe one, so the store is free until then: a mesh that spent it on every face
    // before reaching this one would skip the rest.
    uint16_t indices[faces*4],map[faces]{};
    for(unsigned i=0;i<faces*4u;++i)indices[i]=static_cast<uint16_t>(i%4u);
    for(unsigned i=0;i<4;++i)indices[4*4+i]=static_cast<uint16_t>(4u+i);
    sat_mesh_t mesh{};mesh.vertices=vertices;mesh.indices=indices;
    mesh.vertex_count=mesh.vertex_cap=8;mesh.face_count=mesh.face_cap=faces;
    sat_scene3d_instance_binding_t binding{};
    assert(sat_scene3d_instance_binding_init(&binding,&mesh,&material,1,map)==SAT_OK);
    binding.programs=&table;
    sat_scene3d_instance_t instance{};instance.mesh=&mesh;instance.materials=&material;
    instance.material_count=1;instance.face_materials=map;instance.validated_binding=&binding;
    sat_projected_vertex_t screen[8]{};
    assert(sat_scene3d_faces_begin(&scene,&vp,&eye,&forward,SAT_FX16_ONE,320,224)==SAT_OK);
    assert(sat_scene3d_faces_submit_instance(&scene,&instance,SAT_SCENE3D_SLOT_INHERIT,screen,nullptr)==SAT_OK);
    assert(scene.count==faces && scene.skipped_faces==0 && scene.cold_count==1);
    for(unsigned i=0;i<4u;++i)assert(hot[i].kind==SAT_SCENE3D_PROJECTED_PROGRAM);
    assert(hot[4].kind==SAT_SCENE3D_PROJECTED_COLD);
}

static void bounded_cold_store_skips_and_counts_overflow() {
    constexpr uint16_t capacity=4;
    sat_scene3d_face_t cold[1]{};
    sat_scene3d_projected_face_t hot[capacity]{};
    uint32_t keys[capacity]{};uint16_t order[capacity]{};
    sat_scene3d_faces_t scene{};
    assert(sat_scene3d_faces_init(&scene,cold,keys,order,capacity)==SAT_OK);
    assert(sat_scene3d_faces_use_projected_storage(&scene,hot,capacity)==SAT_OK);
    scene.cold_capacity=1;
    sat_mat4_t vp{};vp.m[0]=SAT_FX16_ONE;
    const sat_vec3_t eye{},forward{0,0,SAT_FX16_ONE};
    sat_scene3d_material_t material{};material.kind=SAT_SCENE3D_RGB;
    material.rgb555=0x8123;material.color_calc_slot=SAT_INDEXED_SOLID_OPAQUE;
    auto plain=quad(3),clipped=quad(2);clipped.v[0].z=SAT_FX16_ONE/2;
    assert(sat_scene3d_faces_begin(&scene,&vp,&eye,&forward,SAT_FX16_ONE,320,224)==SAT_OK);
    assert(sat_scene3d_faces_submit_quad(&scene,&clipped,&material,0)==SAT_OK);
    assert(sat_scene3d_faces_submit_quad(&scene,&clipped,&material,0)==SAT_OK);
    assert(sat_scene3d_faces_submit_quad(&scene,&plain,&material,0)==SAT_OK);
    assert(scene.count==2 && scene.cold_count==1 && scene.skipped_faces==1);
    assert(hot[0].kind==SAT_SCENE3D_PROJECTED_COLD && hot[1].kind==SAT_SCENE3D_PROJECTED_RGB);
    // A bounded scene grants a direct batch only the cold records left.
    sat_scene3d_prepare_batch_t batch{};uint32_t worker_keys[2]{};
    assert(sat_scene3d_prepare_batch_init(&batch,nullptr,0,cold,worker_keys,2)==SAT_OK);
    batch.cold_capacity=1;
    uint16_t indices[capacity]{};
    assert(sat_scene3d_faces_flush(&scene)==SAT_OK);
    assert(sat_scene3d_faces_use_projected_indices(&scene,indices,capacity)==SAT_OK);
    assert(sat_scene3d_faces_begin(&scene,&vp,&eye,&forward,SAT_FX16_ONE,320,224)==SAT_OK);
    assert(sat_scene3d_faces_reserve_batch(&scene,&batch)==SAT_OK &&
        scene.cold_count==1 && batch.cold_capacity==1);
    assert(sat_scene3d_faces_cancel_batch(&scene,&batch)==SAT_OK);
    sat_scene3d_prepare_batch_t more{};
    assert(sat_scene3d_prepare_batch_init(&more,nullptr,0,cold,worker_keys,2)==SAT_OK);
    assert(sat_scene3d_faces_reserve_batch(&scene,&more)==SAT_OK && more.cold_capacity==0);
    // A zero grant drops the batch's clipped face but keeps its plain one.
    sat_mesh_t mesh{};uint16_t corners[8]={0,1,2,3,4,5,6,7},map[2]={};
    sat_vec3_t vertices[8];
    for(unsigned i=0;i<4;++i){vertices[i]=clipped.v[i];vertices[4+i]=plain.v[i];}
    mesh.vertices=vertices;mesh.indices=corners;mesh.vertex_count=mesh.vertex_cap=8;
    mesh.face_count=mesh.face_cap=2;
    sat_scene3d_instance_t instance{};instance.mesh=&mesh;instance.materials=&material;
    instance.material_count=1;instance.cull_backfaces=0;instance.face_materials=map;
    sat_projected_vertex_t screen[8]{};
    sat_scene3d_prepare_item_t item{};item.instance=&instance;item.screen_scratch=screen;
    item.color_calc_slot=SAT_SCENE3D_SLOT_INHERIT;
    more.items=&item;more.item_count=1;
    more.view_proj=vp;more.eye=eye;more.forward=forward;more.near_depth=SAT_FX16_ONE;
    more.width=320;more.height=224;
    assert(sat_scene3d_prepare_batch_execute(&more)==SAT_OK);
    assert(more.metrics.prepared_faces==1 && more.metrics.skipped_faces==1);
    assert(sat_scene3d_faces_merge_prepared(&scene,&more)==SAT_OK);
    assert(scene.count==1 && scene.skipped_faces==1 && scene.cold_count==1);
    assert(sat_scene3d_faces_flush(&scene)==SAT_OK);
}

static void direct_spans_preserve_order_and_cold_lifetimes() {
    constexpr uint16_t capacity=10;
    sat_scene3d_face_t cold[capacity]{},ordinary[capacity]{};
    sat_scene3d_projected_face_t hot[capacity]{};
    uint32_t keys[capacity]{},reference_keys[capacity]{},worker_keys[4]{};
    uint16_t order[capacity]{},reference_order[capacity]{},indices[capacity]{};
    sat_scene3d_faces_t scene{},reference{};
    assert(sat_scene3d_faces_init(&scene,cold,keys,order,capacity)==SAT_OK);
    assert(sat_scene3d_faces_init(&reference,ordinary,reference_keys,reference_order,capacity)==SAT_OK);
    assert(sat_scene3d_faces_use_projected_indices(&scene,indices,capacity)==SAT_ERR_INVALID_ARG);
    assert(sat_scene3d_faces_use_projected_storage(&scene,hot,capacity)==SAT_OK);
    assert(sat_scene3d_faces_use_projected_indices(&scene,indices,capacity-1)==SAT_ERR_INVALID_ARG);
    assert(sat_scene3d_faces_use_projected_indices(&scene,indices,capacity)==SAT_OK);
    sat_mat4_t vp{};vp.m[0]=SAT_FX16_ONE;
    sat_vec3_t eye{},forward{0,0,SAT_FX16_ONE};
    auto first=quad(3),clipped=quad(2),hidden=quad(-3);
    clipped.v[0].z=SAT_FX16_ONE/2;
    sat_scene3d_material_t material{};material.kind=SAT_SCENE3D_RGB;
    material.rgb555=0x8123;material.color_calc_slot=SAT_INDEXED_SOLID_OPAQUE;
    uint16_t corners[4]={0,1,2,3},material_map[1]={0};
    sat_mesh_t meshes[3]{};sat_scene3d_instance_t instances[3]{};
    sat_projected_vertex_t screen[3][4]{};sat_scene3d_prepare_item_t items[3]{};
    for(unsigned i=0;i<3;++i) {
        auto& mesh=meshes[i];mesh.vertices=i==0?first.v:i==1?clipped.v:hidden.v;
        mesh.indices=corners;mesh.vertex_count=mesh.vertex_cap=4;mesh.face_count=mesh.face_cap=1;
        instances[i].mesh=&mesh;instances[i].materials=&material;instances[i].material_count=1;
        instances[i].cull_backfaces=0;instances[i].face_materials=material_map;
        items[i].instance=&instances[i];items[i].screen_scratch=screen[i];
        items[i].color_calc_slot=SAT_SCENE3D_SLOT_INHERIT;
    }
    assert(sat_scene3d_faces_begin(&scene,&vp,&eye,&forward,SAT_FX16_ONE,320,224)==SAT_OK);
    assert(sat_scene3d_faces_begin(&reference,&vp,&eye,&forward,SAT_FX16_ONE,320,224)==SAT_OK);
    auto prefix=material;prefix.rgb555=0x8111;
    auto master=material;master.rgb555=0x8222;
    for(auto* queue : std::array<sat_scene3d_faces_t*,2>{&scene,&reference})assert(sat_scene3d_faces_submit_quad(queue,&first,&prefix,0)==SAT_OK);
    sat_scene3d_prepare_batch_t batch{},other{};
    assert(sat_scene3d_prepare_batch_init(&batch,items,3,cold,worker_keys,4)==SAT_OK);
    assert(sat_scene3d_faces_reserve_batch(&scene,&batch)==SAT_OK);
    other=batch;other.direct_owner=nullptr;other.projected_faces=nullptr;
    assert(sat_scene3d_faces_reserve_batch(&scene,&other)==SAT_ERR_BUSY);
    assert(sat_scene3d_faces_flush(&scene)==SAT_ERR_BUSY && scene.active && scene.count==1);
    for(auto* queue : std::array<sat_scene3d_faces_t*,2>{&scene,&reference})assert(sat_scene3d_faces_submit_quad(queue,&first,&master,0)==SAT_OK);
    batch.view_proj=vp;batch.eye=eye;batch.forward=forward;batch.near_depth=SAT_FX16_ONE;
    batch.width=320;batch.height=224;
    uint16_t item_faces[3]={9,9,9};batch.item_faces=item_faces;
    assert(sat_scene3d_prepare_batch_execute(&batch)==SAT_OK);
    assert(batch.metrics.prepared_faces==2 && batch.metrics.culled_faces==1);
    assert(item_faces[0]==1 && item_faces[1]==1 && item_faces[2]==0);
    assert(batch.projected_faces==hot+1 && batch.projected_faces[1].cold==cold);
    const auto saved0=hot[1],saved1=hot[2];
    assert(sat_scene3d_faces_merge_prepared(&scene,&batch)==SAT_OK);
    assert(scene.count==4 && indices[0]==0 && indices[1]==5 && indices[2]==1 && indices[3]==2);
    assert(hot[1].rgb555==saved0.rgb555 && hot[2].cold==saved1.cold);
    assert(sat_scene3d_faces_merge_prepared(&scene,&batch)==SAT_ERR_INVALID_ARG);
    for(unsigned i=0;i<3;++i)
        assert(sat_scene3d_faces_submit_instance(&reference,&instances[i],SAT_SCENE3D_SLOT_INHERIT,screen[i],nullptr)==SAT_OK);
    for(auto* queue : std::array<sat_scene3d_faces_t*,2>{&scene,&reference})assert(sat_scene3d_faces_submit_quad(queue,&first,&master,0)==SAT_OK);
    assert(indices[4]==6);
    for(uint16_t i=0;i<scene.count;++i) {
        sat_scene3d_face_t actual{},expected{};
        assert(sat_scene3d_faces_get(&scene,i,&actual)==SAT_OK);
        assert(sat_scene3d_faces_get(&reference,i,&expected)==SAT_OK);
        assert(same_face(actual,expected) && keys[i]==reference_keys[i]);
    }
    emitted_count=0;assert(sat_scene3d_faces_flush(&reference)==SAT_OK);
    const auto count=emitted_count;
    assert(sat_scene3d_faces_flush(&scene)==SAT_OK && emitted_count==count*2);
    for(unsigned i=0;i<count;++i)assert(emitted[i]==emitted[count+i]);
    // Reservations consume their worst case, reset only at begin. Cancellation
    // cannot release a span while its producer still owns it.
    assert(sat_scene3d_faces_begin(&scene,&vp,&eye,&forward,SAT_FX16_ONE,320,224)==SAT_OK);
    assert(!scene.projected_gap && !scene.cold_count);
    assert(sat_scene3d_prepare_batch_init(&batch,nullptr,0,cold,worker_keys,4)==SAT_OK);
    assert(sat_scene3d_faces_reserve_batch(&scene,&batch)==SAT_OK);
    batch.pending=1;
    assert(sat_scene3d_faces_cancel_batch(&scene,&batch)==SAT_ERR_BUSY);
    batch.pending=0;
    assert(sat_scene3d_faces_cancel_batch(&scene,&batch)==SAT_OK);
    assert(sat_scene3d_faces_flush(&scene)==SAT_OK);
    assert(sat_scene3d_faces_begin(&scene,&vp,&eye,&forward,SAT_FX16_ONE,320,224)==SAT_OK);
    assert(sat_scene3d_prepare_batch_init(&batch,nullptr,0,cold,worker_keys,4)==SAT_OK);
    assert(sat_scene3d_faces_reserve_batch(&scene,&batch)==SAT_OK);
    batch.view_proj=vp;batch.eye=eye;batch.forward=forward;batch.near_depth=SAT_FX16_ONE;
    batch.width=320;batch.height=224;
    assert(sat_scene3d_prepare_batch_execute(&batch)==SAT_OK);
    assert(sat_scene3d_faces_merge_prepared(&scene,&batch)==SAT_OK);
    assert(scene.count==0 && scene.reserved_batch==nullptr);
    assert(sat_scene3d_prepare_batch_init(&other,nullptr,0,cold,worker_keys,7)==SAT_OK);
    assert(sat_scene3d_faces_reserve_batch(&scene,&other)==SAT_ERR_CAPACITY && !other.direct_owner);
    assert(sat_scene3d_faces_flush(&scene)==SAT_OK);
}

/* The mock projection is orthographic (screen = world x, y), so a quad
 * tilted away from the eye keeps a front screen winding while its world
 * normal faces away. Screen culling draws it; the default culls it. A corner
 * behind the camera leaves the screen test out, and then both modes use the
 * world normal. */
static void screen_culling_skips_only_the_world_test() {
    constexpr sat_fx16_t one=SAT_FX16_ONE;
    const sat_vec3_t tilted[4]={{0,10*one,10*one},{4*one,10*one,10*one},
                                {4*one,14*one,60*one},{0,14*one,60*one}};
    auto behind=quad(3);
    std::swap(behind.v[1],behind.v[3]); // back-facing in both tests
    behind.v[0].z=-one;
    sat_mat4_t vp{};vp.m[0]=one;
    const sat_vec3_t eye{},forward{0,0,one};
    sat_scene3d_material_t material{};material.kind=SAT_SCENE3D_RGB;
    material.rgb555=0x8123;material.color_calc_slot=SAT_INDEXED_SOLID_OPAQUE;
    uint16_t corners[4]={0,1,2,3},map[1]={};
    for(int shape=0;shape<2;++shape)for(uint8_t mode : {uint8_t{1},uint8_t{SAT_SCENE3D_CULL_SCREEN}}) {
        sat_scene3d_face_t faces[2]{};uint32_t keys[2]{};uint16_t order[2]{};
        sat_scene3d_faces_t scene{};
        assert(sat_scene3d_faces_init(&scene,faces,keys,order,2)==SAT_OK);
        sat_vec3_t vertices[4];
        for(unsigned i=0;i<4;++i)vertices[i]=shape?behind.v[i]:tilted[i];
        sat_mesh_t mesh{};mesh.vertices=vertices;mesh.indices=corners;
        mesh.vertex_count=mesh.vertex_cap=4;mesh.face_count=mesh.face_cap=1;
        sat_scene3d_instance_t instance{};instance.mesh=&mesh;instance.materials=&material;
        instance.material_count=1;instance.face_materials=map;instance.cull_backfaces=mode;
        sat_projected_vertex_t screen[4]{};
        assert(sat_scene3d_faces_begin(&scene,&vp,&eye,&forward,one,320,224)==SAT_OK);
        assert(sat_scene3d_faces_submit_instance(&scene,&instance,SAT_SCENE3D_SLOT_INHERIT,screen,nullptr)==SAT_OK);
        const bool drawn=shape==0 && mode==SAT_SCENE3D_CULL_SCREEN;
        assert(scene.count==(drawn?1u:0u) && scene.culled_faces==(drawn?0u:1u));
        emitted_count=0;
        assert(sat_scene3d_faces_flush(&scene)==SAT_OK);
    }
    emitted_count=0;
}

/* Projection clamps a corner almost level with the eye to +-2047, one axis at
 * a time, which can turn the winding of the projected quad over. The area of
 * such a face proves nothing, so the world normal decides in both modes. The
 * quad here winds backwards on the screen and faces the eye in the world. */
static void clamped_corners_leave_culling_to_the_world_normal() {
    constexpr sat_fx16_t one=SAT_FX16_ONE;
    sat_mat4_t vp{};vp.m[0]=one;
    const sat_vec3_t eye{},forward{0,0,one};
    sat_scene3d_material_t material{};material.kind=SAT_SCENE3D_RGB;
    material.rgb555=0x8123;material.color_calc_slot=SAT_INDEXED_SOLID_OPAQUE;
    // One face, and enough copies of it to take the projected-bounds pass.
    for(uint16_t copies : {uint16_t{1},uint16_t{16}})
    for(uint8_t mode : {uint8_t{1},uint8_t{SAT_SCENE3D_CULL_SCREEN}})
    for(int flip=0;flip<2;++flip)for(int32_t reach : {2046,2047}) {
        sat_vec3_t vertices[4]={{-reach*one,10*one,10*one},{-reach*one,14*one,60*one},
                                {4*one,14*one,60*one},{4*one,10*one,10*one}};
        if(flip)std::swap(vertices[1],vertices[3]);
        uint16_t corners[64],map[16]={};
        for(unsigned i=0;i<64;++i)corners[i]=i%4;
        sat_scene3d_face_t faces[16]{};uint32_t keys[16]{};uint16_t order[16]{};
        sat_scene3d_faces_t scene{};
        assert(sat_scene3d_faces_init(&scene,faces,keys,order,16)==SAT_OK);
        sat_mesh_t mesh{};mesh.vertices=vertices;mesh.indices=corners;
        mesh.vertex_count=mesh.vertex_cap=4;mesh.face_count=mesh.face_cap=copies;
        sat_scene3d_instance_t instance{};instance.mesh=&mesh;instance.materials=&material;
        instance.material_count=1;instance.face_materials=map;instance.cull_backfaces=mode;
        sat_projected_vertex_t screen[4]{};
        assert(sat_scene3d_faces_begin(&scene,&vp,&eye,&forward,one,320,224)==SAT_OK);
        assert(sat_scene3d_faces_submit_instance(&scene,&instance,SAT_SCENE3D_SLOT_INHERIT,screen,nullptr)==SAT_OK);
        const bool clamped=reach==2047;
        const bool drawn=clamped ? !flip : flip && mode==SAT_SCENE3D_CULL_SCREEN;
        assert(scene.count==(drawn?copies:0u) && scene.culled_faces==(drawn?0u:copies));
        // Wholly past the left edge: dropped before the clipping fallback.
        if(!clamped || flip)continue;
        vertices[2].x=vertices[3].x=-161*one;
        assert(sat_scene3d_faces_flush(&scene)==SAT_OK);
        assert(sat_scene3d_faces_begin(&scene,&vp,&eye,&forward,one,320,224)==SAT_OK);
        assert(sat_scene3d_faces_submit_instance(&scene,&instance,SAT_SCENE3D_SLOT_INHERIT,screen,nullptr)==SAT_OK);
        assert(scene.count==0 && scene.culled_faces==copies);
        vertices[2].x=vertices[3].x=-160*one;
        assert(sat_scene3d_faces_flush(&scene)==SAT_OK);
        assert(sat_scene3d_faces_begin(&scene,&vp,&eye,&forward,one,320,224)==SAT_OK);
        assert(sat_scene3d_faces_submit_instance(&scene,&instance,SAT_SCENE3D_SLOT_INHERIT,screen,nullptr)==SAT_OK);
        assert(scene.count==copies && scene.culled_faces==0);
    }
    emitted_count=0;
}

int main() {
    screen_culling_skips_only_the_world_test();
    clamped_corners_leave_culling_to_the_world_normal();
    pre_projected_instance_matches_world_submission();
    bounded_cold_store_skips_and_counts_overflow();
    offscreen_corner_keeps_other_faces_out_of_the_cold_store();
    direct_spans_preserve_order_and_cold_lifetimes();
    projected_hot_queue_matches_general_and_owns_fallbacks();
    compiled_materials_preserve_emission_and_residency();
    instance_projection_proof_matches_individual_faces();
    lut4_gouraud_corners_are_owned_by_scene();
    split_faces_sort_by_their_own_depth();
    capture_queues_draws_at_its_pass();
    sat_scene3d_faces_t scene={};
    sat_scene3d_face_t storage[8]={};
    uint32_t keys[8]={};
    uint16_t order[8]={};
    sat_mat4_t vp={};
    const sat_vec3_t eye={0,0,0};
    const sat_vec3_t forward={0,0,SAT_FX16_ONE};
    vp.m[0]=SAT_FX16_ONE;
    sat_vdp1_texture_t far_tex={};
    sat_vdp1_texture_t near_tex={};
    sat_vdp1_texture_t actor_tex={};
    far_tex.valid=near_tex.valid=actor_tex.valid=1u;
    far_tex.srca=10u;near_tex.srca=20u;actor_tex.srca=30u;
    const sat_scene3d_material_t far_mat={
        SAT_SCENE3D_INDEXED_SOLID,0u,&far_tex,nullptr,
        SAT_INDEXED_SOLID_OPAQUE,nullptr};
    const sat_scene3d_material_t near_mat={
        SAT_SCENE3D_INDEXED_SOLID,0u,&near_tex,nullptr,
        SAT_INDEXED_SOLID_OPAQUE,nullptr};
    const sat_scene3d_material_t actor_mat={
        SAT_SCENE3D_INDEXED_SOLID,0u,&actor_tex,nullptr,
        SAT_INDEXED_SOLID_OPAQUE,nullptr};
    assert(sat_scene3d_faces_init(&scene,storage,keys,order,8u)==SAT_OK);
    assert(sat_scene3d_faces_init(&scene,storage,nullptr,order,8u)==
           SAT_ERR_INVALID_ARG);
    assert(sat_scene3d_faces_init(&scene,storage,keys,nullptr,8u)==
           SAT_ERR_INVALID_ARG);
    assert(sat_scene3d_faces_init(&scene,storage,keys,order,8u)==SAT_OK);
    assert(sat_scene3d_faces_begin(&scene,&vp,&eye,&forward,
        SAT_FX16_ONE,320u,224u)==SAT_OK);
    assert(sat_scene3d_faces_begin(&scene,&vp,&eye,&forward,
        SAT_FX16_ONE,320u,224u)==SAT_ERR_INVALID_ARG);
    const sat_quad3_t far=quad(10),near=quad(2),actor=quad(6);
    // Two platform faces bracket a character; all share the SAME pass.
    assert(sat_scene3d_faces_submit_quad(&scene,&near,&near_mat,0u)==SAT_OK);
    assert(sat_scene3d_faces_submit_quad(&scene,&actor,&actor_mat,0u)==SAT_OK);
    assert(sat_scene3d_faces_submit_quad(&scene,&far,&far_mat,0u)==SAT_OK);
    sat_fx16_t world_depth=0;
    const sat_vec3_t depth_point={0,0,10*SAT_FX16_ONE};
    assert(sat_scene3d_faces_depth(&scene,&depth_point,&world_depth)==SAT_OK);
    assert(world_depth==10*SAT_FX16_ONE);
    assert(sat_scene3d_faces_flush(&scene)==SAT_OK);
    assert(sat_scene3d_faces_depth(&scene,&depth_point,&world_depth)==SAT_ERR_INVALID_ARG);
    assert(emitted_count==3u && emitted[0]==10u &&
           emitted[1]==30u && emitted[2]==20u);

    assert(sat_scene3d_faces_flush(&scene)==SAT_ERR_INVALID_ARG);

    // Cached RGB quads and dynamic world faces enter the SAME ordered
    // painter list; the supplied linear depth is in the same 16.16 space
    // as world-face projected W (not the cache's arbitrary bake sort key).
    emitted_count=0u;
    assert(sat_scene3d_faces_begin(&scene,&vp,&eye,&forward,
        SAT_FX16_ONE,320u,224u)==SAT_OK);
    const sat_quad2_t cached_quad{{-5,5,5,-5},{-5,-5,5,5}};
    assert(sat_scene3d_faces_submit_quad(
        &scene,&near,&near_mat,0u)==SAT_OK);
    assert(sat_scene3d_faces_submit_projected_rgb(
        &scene,&cached_quad,8*SAT_FX16_ONE,0x8ABCu,0u)==SAT_OK);
    assert(sat_scene3d_faces_submit_quad(
        &scene,&actor,&actor_mat,0u)==SAT_OK);
    assert(sat_scene3d_faces_submit_quad(
        &scene,&far,&far_mat,0u)==SAT_OK);
    assert(scene.count==4u);
    assert(sat_scene3d_faces_flush(&scene)==SAT_OK);
    assert(emitted_count==4u && emitted[0]==10u &&
           emitted[1]==0x8ABCu && emitted[2]==30u &&
           emitted[3]==20u);
    assert(scene.emitted_faces==3u && scene.emitted_cached==1u);
    assert(scene.fallback_faces==0u && scene.skipped_faces==0u);

    // A preprojected indexed sprite occupies the SAME painter depth interval
    // as dynamic world actors, with no redundant projection at flush.
    emitted_count=0u;
    project_calls=0u;
    assert(sat_scene3d_faces_begin(&scene,&vp,&eye,&forward,
        SAT_FX16_ONE,320u,224u)==SAT_OK);
    sat_scene3d_material_t cached_mat=actor_mat;
    cached_mat.kind=SAT_SCENE3D_INDEXED_TEXTURED;
    cached_mat.color_calc_slot=2u;
    const uint16_t cached_texture_srca=actor_tex.srca;
    assert(sat_scene3d_faces_submit_quad(
        &scene,&near,&near_mat,0u)==SAT_OK);
    assert(sat_scene3d_faces_submit_projected_material(
        &scene,&cached_quad,8*SAT_FX16_ONE,&cached_mat,0u)==SAT_OK);
    cached_mat.texture=nullptr; // the queued descriptor was copied
    assert(sat_scene3d_faces_submit_quad(
        &scene,&actor,&actor_mat,0u)==SAT_OK);
    assert(sat_scene3d_faces_submit_quad(
        &scene,&far,&far_mat,0u)==SAT_OK);
    assert(project_calls==3u);
    assert(sat_scene3d_faces_flush(&scene)==SAT_OK);
    assert(project_calls==3u);
    assert(emitted_count==4u && emitted[0]==10u &&
           emitted[1]==cached_texture_srca &&
           emitted[2]==30u && emitted[3]==20u);
    assert(emitted_slot[1]==2u && emitted_slot[2]==SAT_INDEXED_SOLID_OPAQUE);
    assert(scene.emitted_faces==3u && scene.emitted_cached==1u);

    // The same cached quad can draw the preuploaded full image of a tiled
    // material; it never performs projected-UV re-clipping.
    emitted_count=0u;
    assert(sat_scene3d_faces_begin(&scene,&vp,&eye,&forward,
        SAT_FX16_ONE,320u,224u)==SAT_OK);
    sat_indexed_tiled_quad3_t tiled{};
    tiled.full=&near_tex;
    const sat_scene3d_material_t tiled_material={
        SAT_SCENE3D_INDEXED_TILED,0u,nullptr,&tiled,3u,nullptr};
    assert(sat_scene3d_faces_submit_projected_material(
        &scene,&cached_quad,3*SAT_FX16_ONE,&tiled_material,0u)==SAT_OK);
    assert(scene.entries[0].material.kind==SAT_SCENE3D_INDEXED_TEXTURED);
    assert(scene.entries[0].material.texture==&near_tex);
    assert(scene.entries[0].material.tiled==nullptr);
    /* The original tiled descriptor may be reused before flush. Its copied
     * full texture is still valid, so the queued sprite must draw unchanged. */
    tiled.full=nullptr;
    assert(sat_scene3d_faces_flush(&scene)==SAT_OK);
    assert(emitted_count==1u && emitted[0]==near_tex.srca);
    assert(emitted_slot[0]==3u && scene.emitted_cached==1u);

    // A cached texture can be evicted AFTER submission. Preflight must
    // reject the entire frame before drawing even the valid farther wall,
    // not issue one hardware command and then discover stale residency.
    emitted_count=0u;
    assert(sat_scene3d_faces_begin(&scene,&vp,&eye,&forward,
        SAT_FX16_ONE,320u,224u)==SAT_OK);
    assert(sat_scene3d_faces_submit_quad(
        &scene,&far,&far_mat,0u)==SAT_OK);
    assert(sat_scene3d_faces_submit_projected_material(
        &scene,&cached_quad,3*SAT_FX16_ONE,&actor_mat,0u)==SAT_OK);
    actor_tex.valid=0u;
    assert(sat_scene3d_faces_flush(&scene)==SAT_ERR_INVALID_ARG);
    assert(emitted_count==0u && scene.emitted_faces==0u &&
           scene.emitted_cached==0u && scene.count==0u && !scene.active);
    actor_tex.valid=1u;

    // Projected tiled material was normalized at submit. Its full texture
    // is still borrowed and must remain resident until the queued flush.
    assert(sat_scene3d_faces_begin(&scene,&vp,&eye,&forward,
        SAT_FX16_ONE,320u,224u)==SAT_OK);
    tiled.full=&near_tex;
    assert(sat_scene3d_faces_submit_projected_material(
        &scene,&cached_quad,3*SAT_FX16_ONE,&tiled_material,0u)==SAT_OK);
    tiled.full=nullptr;
    near_tex.valid=0u;
    assert(sat_scene3d_faces_flush(&scene)==SAT_ERR_INVALID_ARG);
    assert(emitted_count==0u && scene.emitted_cached==0u);
    near_tex.valid=1u;

    // Prepared/world faces use the SAME material validity gate.
    assert(sat_scene3d_faces_begin(&scene,&vp,&eye,&forward,
        SAT_FX16_ONE,320u,224u)==SAT_OK);
    assert(sat_scene3d_faces_submit_quad(
        &scene,&far,&far_mat,0u)==SAT_OK);
    far_tex.valid=0u;
    assert(sat_scene3d_faces_flush(&scene)==SAT_ERR_INVALID_ARG);
    assert(emitted_count==0u && scene.emitted_faces==0u);
    far_tex.valid=1u;

    // Invalid texture/slot/Gouraud descriptors never enter cache storage.
    assert(sat_scene3d_faces_begin(&scene,&vp,&eye,&forward,
        SAT_FX16_ONE,320u,224u)==SAT_OK);
    cached_mat=actor_mat;
    cached_mat.texture=nullptr;
    assert(sat_scene3d_faces_submit_projected_material(
        &scene,&cached_quad,SAT_FX16_ONE,&cached_mat,0u)==SAT_ERR_INVALID_ARG);
    cached_mat=actor_mat;
    cached_mat.color_calc_slot=8u;
    assert(sat_scene3d_faces_submit_projected_material(
        &scene,&cached_quad,SAT_FX16_ONE,&cached_mat,0u)==SAT_ERR_INVALID_ARG);
    cached_mat=actor_mat;
    uint16_t gouraud[4]={1u,2u,3u,4u};
    cached_mat.vertex_gouraud=gouraud;
    assert(sat_scene3d_faces_submit_projected_material(
        &scene,&cached_quad,SAT_FX16_ONE,&cached_mat,0u)==SAT_ERR_INVALID_ARG);
    assert(sat_scene3d_faces_submit_projected_material(
        &scene,&cached_quad,SAT_FX16_ONE,nullptr,0u)==SAT_ERR_INVALID_ARG);
    assert(scene.count==0u);
    assert(sat_scene3d_faces_flush(&scene)==SAT_OK);

    // Equal-depth ties remain stable in original submission order.
    emitted_count=0u;
    assert(sat_scene3d_faces_begin(&scene,&vp,&eye,&forward,
        SAT_FX16_ONE,320u,224u)==SAT_OK);
    assert(sat_scene3d_faces_submit_projected_rgb(
        &scene,&cached_quad,6*SAT_FX16_ONE,0x8001u,0u)==SAT_OK);
    assert(sat_scene3d_faces_submit_quad(
        &scene,&actor,&actor_mat,0u)==SAT_OK);
    assert(sat_scene3d_faces_submit_projected_rgb(
        &scene,&cached_quad,6*SAT_FX16_ONE,0x8002u,0u)==SAT_OK);
    assert(sat_scene3d_faces_flush(&scene)==SAT_OK);
    assert(emitted_count==3u && emitted[0]==0x8001u &&
           emitted[1]==30u && emitted[2]==0x8002u);
    assert(scene.emitted_faces==1u && scene.emitted_cached==2u);

    // Invalid cached requests cannot consume face capacity. A failed
    // polygon emission must not be counted as a successful cache replay.
    assert(sat_scene3d_faces_begin(&scene,&vp,&eye,&forward,
        SAT_FX16_ONE,320u,224u)==SAT_OK);
    assert(sat_scene3d_faces_submit_projected_rgb(
        &scene,nullptr,SAT_FX16_ONE,3u,0u)==SAT_ERR_INVALID_ARG);
    assert(sat_scene3d_faces_submit_projected_rgb(
        &scene,&cached_quad,-1,3u,0u)==SAT_ERR_INVALID_ARG);
    assert(sat_scene3d_faces_submit_projected_rgb(
        &scene,&cached_quad,SAT_FX16_ONE,3u,
        SAT_SCENE3D_PASS_MAX+1u)==SAT_ERR_INVALID_ARG);
    assert(scene.count==0u);
    for (uint16_t i=0u;i<8u;++i)
        assert(sat_scene3d_faces_submit_projected_rgb(
            &scene,&cached_quad,SAT_FX16_ONE,i,0u)==SAT_OK);
    assert(sat_scene3d_faces_submit_projected_rgb(
        &scene,&cached_quad,SAT_FX16_ONE,9u,0u)==SAT_ERR_CAPACITY);
    polygon_draw_status=SAT_ERR_CAPACITY;
    assert(sat_scene3d_faces_flush(&scene)==SAT_ERR_CAPACITY);
    assert(scene.emitted_cached==0u && scene.emitted_faces==0u);
    polygon_draw_status=SAT_OK;

    // Physical rejection of a cached indexed sprite does not count it as
    // emitted; no RGB fallback may falsely turn the failure into success.
    emitted_count=0u;
    assert(sat_scene3d_faces_begin(&scene,&vp,&eye,&forward,
        SAT_FX16_ONE,320u,224u)==SAT_OK);
    assert(sat_scene3d_faces_submit_projected_material(
        &scene,&cached_quad,3*SAT_FX16_ONE,&actor_mat,0u)==SAT_OK);
    distorted_draw_status=SAT_ERR_CAPACITY;
    assert(sat_scene3d_faces_flush(&scene)==SAT_ERR_CAPACITY);
    assert(scene.emitted_cached==0u && scene.emitted_faces==0u);
    assert(emitted_count==0u);
    distorted_draw_status=SAT_OK;

    // An indexed face outside the safe projected range takes the bounded
    // renderer fallback rather than silently pretending the clamped sprite
    // is equivalent. The diagnostic distinguishes that path from culling.
    emitted_count=0;
    clipped_count=0;
    assert(sat_scene3d_faces_begin(&scene,&vp,&eye,&forward,
        SAT_FX16_ONE,320u,224u)==SAT_OK);
    sat_quad3_t oversized=quad(2);
    for (uint8_t i=0u;i<4u;++i) oversized.v[i].x=4000*SAT_FX16_ONE;
    assert(sat_scene3d_faces_submit_quad(
        &scene,&oversized,&near_mat,0u)==SAT_OK);
    assert(scene.count==1u && scene.clipped_faces==1u);
    assert(sat_scene3d_faces_flush(&scene)==SAT_OK);
    assert(scene.fallback_faces==1u && clipped_count==1u);

    // RGB can use VDP1 system clipping beyond the texture-stretch guard.
    // Test signed command bounds AND the screen-center translation boundary.
    const int16_t native_cases[][3]={
        {500,500,1},{863,911,1},{864,0,0},{0,912,0},
        {-1024,-1024,1},{-1025,0,0},{0,-1025,0},{2047,0,0}};
    const sat_scene3d_material_t rgb_mat={SAT_SCENE3D_RGB,0x8421u,nullptr,
        nullptr,SAT_INDEXED_SOLID_OPAQUE,nullptr};
    for(const auto& sample:native_cases) {
        emitted_count=clipped_count=0;
        assert(sat_scene3d_faces_begin(&scene,&vp,&eye,&forward,
            SAT_FX16_ONE,320u,224u)==SAT_OK);
        sat_quad3_t solid=quad(2);
        solid.v[0].x=static_cast<int32_t>(sample[0])*SAT_FX16_ONE;
        solid.v[0].y=static_cast<int32_t>(sample[1])*SAT_FX16_ONE;
        assert(sat_scene3d_faces_submit_quad(&scene,&solid,&rgb_mat,0u)==SAT_OK);
        assert(scene.count==1 && scene.entries[0].projected_safe==sample[2]);
        assert(sat_scene3d_faces_flush(&scene)==SAT_OK);
        assert(clipped_count==(sample[2]?0:1));
    }

    // A textured face the sprite path cannot draw whole (a corner behind the
    // near plane) is dropped without a fallback colour, and drawn as a
    // clipped solid polygon of that colour with one.
    {
        sat_vdp1_texture_t wall_tex={};
        wall_tex.valid=1u;wall_tex.srca=77u;
        sat_scene3d_material_t wall_mat={
            SAT_SCENE3D_INDEXED_TEXTURED,0u,&wall_tex,nullptr,
            SAT_INDEXED_SOLID_OPAQUE,nullptr};
        textured_drawable=0u;
        for (uint16_t fallback=0u;fallback<2u;++fallback) {
            wall_mat.rgb555=fallback ? 0x8123u : 0u;
            emitted_count=0;
            clipped_count=0;
            assert(sat_scene3d_faces_begin(&scene,&vp,&eye,&forward,
                SAT_FX16_ONE,320u,224u)==SAT_OK);
            assert(sat_scene3d_faces_submit_quad(
                &scene,&oversized,&wall_mat,0u)==SAT_OK);
            assert(sat_scene3d_faces_flush(&scene)==SAT_OK);
            if (fallback) assert(emitted_count==1u && emitted[0]==0x8123u && clipped_count==1u);
            else assert(emitted_count==0u && clipped_count==0u);
        }
        // A drawable textured face ignores the fallback colour.
        textured_drawable=1u;
        emitted_count=0;
        assert(sat_scene3d_faces_begin(&scene,&vp,&eye,&forward,
            SAT_FX16_ONE,320u,224u)==SAT_OK);
        assert(sat_scene3d_faces_submit_quad(
            &scene,&oversized,&wall_mat,0u)==SAT_OK);
        assert(sat_scene3d_faces_flush(&scene)==SAT_OK);
        assert(emitted_count==1u && emitted[0]==77u);
    }

    // A fully hidden face is counted as culled and never enters storage.
    assert(sat_scene3d_faces_begin(&scene,&vp,&eye,&forward,
        SAT_FX16_ONE,320u,224u)==SAT_OK);
    const sat_quad3_t hidden=quad(-2);
    assert(sat_scene3d_faces_submit_quad(
        &scene,&hidden,&near_mat,0u)==SAT_OK);
    assert(scene.count==0u && scene.culled_faces==1u);
    assert(sat_scene3d_faces_flush(&scene)==SAT_OK);

    emitted_count=0;
    assert(sat_scene3d_faces_begin(&scene,&vp,&eye,&forward,
        SAT_FX16_ONE,320u,224u)==SAT_OK);
    sat_vec3_t local[8]={
        {-SAT_FX16_ONE,-SAT_FX16_ONE,0},
        {SAT_FX16_ONE,-SAT_FX16_ONE,0},
        {SAT_FX16_ONE,SAT_FX16_ONE,0},
        {-SAT_FX16_ONE,SAT_FX16_ONE,0},
        {-SAT_FX16_ONE,-SAT_FX16_ONE,4*SAT_FX16_ONE},
        {SAT_FX16_ONE,-SAT_FX16_ONE,4*SAT_FX16_ONE},
        {SAT_FX16_ONE,SAT_FX16_ONE,4*SAT_FX16_ONE},
        {-SAT_FX16_ONE,SAT_FX16_ONE,4*SAT_FX16_ONE}};
    uint16_t indices[8]={0u,1u,2u,3u,4u,5u,6u,7u};
    sat_mesh_t mesh={local,indices,8u,8u,2u,2u};
    const sat_scene3d_material_t materials[2]={near_mat,far_mat};
    const uint16_t per_face[2]={0u,1u};
    sat_projected_vertex_t screen[8]={};
    sat_vec3_t world[8]={};
    sat_mat4_t translation={};
    translation.m[0]=translation.m[5]=translation.m[10]=translation.m[15]=SAT_FX16_ONE;
    translation.m[11]=3*SAT_FX16_ONE;
    const sat_scene3d_instance_t instance={
        &mesh,materials,2u,per_face,&translation,0u,0u};
    const uint16_t calls_before=project_calls;
    assert(sat_scene3d_faces_submit_instance(
        &scene,&instance,SAT_SCENE3D_SLOT_INHERIT,screen,world)==SAT_OK);
    assert(project_calls==calls_before+1u);
    assert(local[0].z==0);
    assert(scene.count==2u);
    // Projected-safe faces keep only screen corners: the caller's world
    // scratch is free to change after submission.
    assert(scene.entries[0].projected_safe==1u);
    world[0].z=99*SAT_FX16_ONE;
    assert(sat_scene3d_faces_flush(&scene)==SAT_OK);
    assert(emitted_count==2u && emitted[0]==10u && emitted[1]==20u);
    // INHERIT left both materials on their own opaque slot.
    assert(emitted_slot[0]==SAT_INDEXED_SOLID_OPAQUE &&
           emitted_slot[1]==SAT_INDEXED_SOLID_OPAQUE);

    // A horizontal split sends only faces wholly below split_y to split_pass
    // (an actor's submerged faces, drawn before the water surface).
    {
        // The key stores PASS_MAX-pass above 24 bits of depth.
        const auto key_pass=[](uint32_t key){return SAT_SCENE3D_PASS_MAX-(key>>24);};
        sat_vec3_t split_local[8];
        for(unsigned v=0;v<8u;++v) split_local[v]=local[v];
        // Face 1 lies at y in [-3,-2]; face 0 keeps y in [-1,1].
        for(unsigned v=4;v<8u;++v) split_local[v].y-=2*SAT_FX16_ONE;
        sat_mesh_t split_mesh={split_local,indices,8u,8u,2u,2u};
        auto split_instance=instance;
        split_instance.mesh=&split_mesh;
        split_instance.pass=3u;
        split_instance.split_pass=1u;
        split_instance.split_y=-SAT_FX16_ONE/2;
        assert(sat_scene3d_faces_begin(&scene,&vp,&eye,&forward,
            SAT_FX16_ONE,320u,224u)==SAT_OK);
        assert(sat_scene3d_faces_submit_instance(&scene,&split_instance,
            SAT_SCENE3D_SLOT_INHERIT,screen,world)==SAT_OK);
        assert(scene.count==2u);
        assert(key_pass(scene.keys[0])==3u);   // crosses the plane: stays in pass
        assert(key_pass(scene.keys[1])==1u);   // wholly below: split_pass
        // A plane above everything moves both; split_pass 0 disables it.
        split_instance.split_y=8*SAT_FX16_ONE;
        emitted_count=0;
        assert(sat_scene3d_faces_flush(&scene)==SAT_OK);
        assert(sat_scene3d_faces_begin(&scene,&vp,&eye,&forward,
            SAT_FX16_ONE,320u,224u)==SAT_OK);
        assert(sat_scene3d_faces_submit_instance(&scene,&split_instance,
            SAT_SCENE3D_SLOT_INHERIT,screen,world)==SAT_OK);
        assert(key_pass(scene.keys[0])==1u && key_pass(scene.keys[1])==1u);
        split_instance.split_pass=0u;
        emitted_count=0;
        assert(sat_scene3d_faces_flush(&scene)==SAT_OK);
        assert(sat_scene3d_faces_begin(&scene,&vp,&eye,&forward,
            SAT_FX16_ONE,320u,224u)==SAT_OK);
        assert(sat_scene3d_faces_submit_instance(&scene,&split_instance,
            SAT_SCENE3D_SLOT_INHERIT,screen,world)==SAT_OK);
        assert(key_pass(scene.keys[0])==3u && key_pass(scene.keys[1])==3u);
        // Pre-projected corners carry no world position to split on.
        split_instance.split_pass=1u;
        split_instance.world=nullptr;
        split_instance.pre_projected=1u;
        assert(sat_scene3d_faces_submit_instance(&scene,&split_instance,
            SAT_SCENE3D_SLOT_INHERIT,screen,nullptr)==SAT_ERR_INVALID_ARG);
        emitted_count=0;
        assert(sat_scene3d_faces_flush(&scene)==SAT_OK);
        emitted_count=0;
    }

    // Fractional, negative and non-affine matrices retain the public transform's
    // XYZ semantics: each product rounds before summation, output w is unused.
    constexpr unsigned kCardinalCases=48,kTransformCases=kCardinalCases+64;
    const uint8_t permutations[6][3]={{0,1,2},{0,2,1},{1,0,2},{1,2,0},{2,0,1},{2,1,0}};
    uint32_t transform_seed=0x51A2u;
    for(unsigned sample=0;sample<kTransformCases;++sample) {
        sat_mat4_t matrix={};
        for(unsigned element=0;element<16;++element) {
            transform_seed=transform_seed*1664525u+1013904223u;
            matrix.m[element]=(int32_t)(transform_seed%262144u)-131072;
        }
        if(sample<kCardinalCases) {
            for(unsigned row=0;row<3;++row) {
                for(unsigned axis=0;axis<3;++axis)matrix.m[row*4+axis]=0;
                matrix.m[row*4+permutations[sample/8][row]]=
                    (sample&(1u<<row))?-SAT_FX16_ONE:SAT_FX16_ONE;
            }
            matrix.m[12]=matrix.m[13]=matrix.m[14]=0;
            matrix.m[15]=SAT_FX16_ONE;
        }
        matrix.m[11]=20*SAT_FX16_ONE;
        auto transformed_instance=instance;transformed_instance.world=&matrix;
        assert(sat_scene3d_faces_begin(&scene,&vp,&eye,&forward,
            SAT_FX16_ONE,320u,224u)==SAT_OK);
        assert(sat_scene3d_faces_submit_instance(&scene,&transformed_instance,
            SAT_SCENE3D_SLOT_INHERIT,screen,world)==SAT_OK);
        for(unsigned vertex=0;vertex<mesh.vertex_count;++vertex) {
            const int32_t position[3]={local[vertex].x,local[vertex].y,local[vertex].z};
            const int32_t actual[3]={world[vertex].x,world[vertex].y,world[vertex].z};
            for(unsigned row=0;row<3;++row) {
                int64_t expected=matrix.m[row*4+3];
                for(unsigned axis=0;axis<3;++axis)
                    expected+=((int64_t)matrix.m[row*4+axis]*position[axis])>>16;
                assert(actual[row]==expected);
            }
        }
        emitted_count=0;
        assert(sat_scene3d_faces_flush(&scene)==SAT_OK);
    }

    // Optional bounds reject a whole instance before the O(V+F) path. The
    // local AABB encloses this mesh; VP scales it into clip space. Moving it
    // far right puts all eight corners outside the same right plane, so no
    // vertex projection or face admission occurs.
    emitted_count=0u;
    sat_mat4_t bounds_vp={};
    bounds_vp.m[0]=SAT_FX16_ONE/4;
    bounds_vp.m[5]=SAT_FX16_ONE/4;
    bounds_vp.m[10]=SAT_FX16_ONE/16;
    bounds_vp.m[15]=SAT_FX16_ONE;
    assert(sat_scene3d_faces_begin(&scene,&bounds_vp,&eye,&forward,
        SAT_FX16_ONE,320u,224u)==SAT_OK);
    const sat_aabb3_t local_bounds={
        {0,0,2*SAT_FX16_ONE},
        {SAT_FX16_ONE,SAT_FX16_ONE,2*SAT_FX16_ONE}};
    sat_mat4_t bounded_world={};
    bounded_world.m[0]=SAT_FX16_ONE;
    bounded_world.m[5]=SAT_FX16_ONE;
    bounded_world.m[10]=SAT_FX16_ONE;
    bounded_world.m[15]=SAT_FX16_ONE;
    bounded_world.m[3]=20*SAT_FX16_ONE;
    bounded_world.m[11]=3*SAT_FX16_ONE;
    sat_scene3d_instance_t bounded_instance=instance;
    bounded_instance.world=&bounded_world;
    bounded_instance.bounds=&local_bounds;
    const uint16_t bounded_calls=project_calls;
    assert(sat_scene3d_faces_submit_instance(
        &scene,&bounded_instance,SAT_SCENE3D_SLOT_INHERIT,
        screen,world)==SAT_OK);
    assert(project_calls==bounded_calls);
    assert(scene.count==0u && scene.culled_faces==mesh.face_count);
    assert(sat_scene3d_faces_flush(&scene)==SAT_OK);

    // The same bound intersecting the frustum falls through to the existing
    // exact vertex/face path and therefore projects the mesh once.
    assert(sat_scene3d_faces_begin(&scene,&bounds_vp,&eye,&forward,
        SAT_FX16_ONE,320u,224u)==SAT_OK);
    bounded_world.m[3]=0;
    const uint16_t visible_calls=project_calls;
    assert(sat_scene3d_faces_submit_instance(
        &scene,&bounded_instance,SAT_SCENE3D_SLOT_INHERIT,
        screen,world)==SAT_OK);
    assert(project_calls==visible_calls+1u && scene.count==2u);
    assert(sat_scene3d_faces_flush(&scene)==SAT_OK);

    // Invalid bounds fail before touching projection/storage.
    assert(sat_scene3d_faces_begin(&scene,&bounds_vp,&eye,&forward,
        SAT_FX16_ONE,320u,224u)==SAT_OK);
    sat_aabb3_t invalid_bounds=local_bounds;
    invalid_bounds.half.x=-1;
    bounded_instance.bounds=&invalid_bounds;
    const uint16_t invalid_bound_calls=project_calls;
    assert(sat_scene3d_faces_submit_instance(
        &scene,&bounded_instance,SAT_SCENE3D_SLOT_INHERIT,
        screen,world)==SAT_ERR_INVALID_ARG);
    assert(project_calls==invalid_bound_calls && scene.count==0u);
    assert(sat_scene3d_faces_flush(&scene)==SAT_OK);

    // Immutable topology can pay the full O(F) validation once and carry an
    // O(1) identity snapshot on subsequent submissions.
    sat_scene3d_instance_binding_t validated_binding={};
    assert(sat_scene3d_instance_binding_init(
        &validated_binding,&mesh,materials,2u,per_face)==SAT_OK);
    assert(validated_binding.valid && !validated_binding.has_rgb);
    assert(sat_scene3d_faces_begin(&scene,&vp,&eye,&forward,
        SAT_FX16_ONE,320u,224u)==SAT_OK);
    sat_scene3d_instance_t validated_instance=instance;
    validated_instance.validated_binding=&validated_binding;
    assert(sat_scene3d_faces_submit_instance(
        &scene,&validated_instance,SAT_SCENE3D_SLOT_INHERIT,
        screen,world)==SAT_OK);
    assert(scene.count==2u);
    assert(sat_scene3d_faces_flush(&scene)==SAT_OK);

    // A distinct descriptor and alternating vertex buffers share one topology.
    sat_mesh_t rebound_mesh=mesh;
    sat_vec3_t alternate_vertices[16]={};
    assert(mesh.vertex_count<=16u);
    for(uint16_t v=0;v<mesh.vertex_count;++v) alternate_vertices[v]=mesh.vertices[v];
    alternate_vertices[0].x+=SAT_FX16_ONE;
    rebound_mesh.vertices=alternate_vertices;
    rebound_mesh.vertex_cap=16u;
    validated_instance.mesh=&rebound_mesh;
    assert(sat_scene3d_faces_begin(&scene,&vp,&eye,&forward,
        SAT_FX16_ONE,320u,224u)==SAT_OK);
    assert(sat_scene3d_faces_submit_instance(
        &scene,&validated_instance,SAT_SCENE3D_SLOT_INHERIT,
        screen,world)==SAT_OK);
    assert(scene.count==2u);
    assert(screen[0].x==(alternate_vertices[0].x>>16));
    assert(screen[0].x!=(mesh.vertices[0].x>>16));
    assert(sat_scene3d_faces_flush(&scene)==SAT_OK);

    // Changed topology/counts, null pose buffers and insufficient current
    // capacities still reject atomically before projection.
    uint16_t alternate_indices[8]={};
    for(unsigned variant=0;variant<6u;++variant) {
        rebound_mesh=mesh;
        if(variant==0u) rebound_mesh.indices=alternate_indices;
        if(variant==1u) --rebound_mesh.vertex_count;
        if(variant==2u) --rebound_mesh.face_count;
        if(variant==3u) rebound_mesh.vertices=nullptr;
        if(variant==4u) rebound_mesh.vertex_cap=mesh.vertex_count-1u;
        if(variant==5u) rebound_mesh.face_cap=mesh.face_count-1u;
        assert(sat_scene3d_faces_begin(&scene,&vp,&eye,&forward,
            SAT_FX16_ONE,320u,224u)==SAT_OK);
        const uint16_t stale_binding_calls=project_calls;
        assert(sat_scene3d_faces_submit_instance(
            &scene,&validated_instance,SAT_SCENE3D_SLOT_INHERIT,
            screen,world)==SAT_ERR_INVALID_ARG);
        assert(project_calls==stale_binding_calls && scene.count==0u);
        assert(sat_scene3d_faces_flush(&scene)==SAT_OK);
    }

    // A distance-faded object fades WHOLE: one slot reaches every face of the
    // instance, without the shared material table needing a copy per slot.
    emitted_count=0;
    assert(sat_scene3d_faces_begin(&scene,&vp,&eye,&forward,
        SAT_FX16_ONE,320u,224u)==SAT_OK);
    assert(sat_scene3d_faces_submit_instance(
        &scene,&instance,3u,screen,world)==SAT_OK);
    assert(scene.count==2u);
    assert(sat_scene3d_faces_flush(&scene)==SAT_OK);
    assert(emitted_count==2u);
    assert(emitted_slot[0]==3u && emitted_slot[1]==3u);
    // The caller's material table is untouched by the override.
    assert(materials[0].color_calc_slot==SAT_INDEXED_SOLID_OPAQUE &&
           materials[1].color_calc_slot==SAT_INDEXED_SOLID_OPAQUE);

    // An RGB material has no indexed palette to blend, so a slot override on
    // one is rejected up front rather than reaching the hardware path, and
    // rejection stays atomic: nothing is queued.
    emitted_count=0;
    assert(sat_scene3d_faces_begin(&scene,&vp,&eye,&forward,
        SAT_FX16_ONE,320u,224u)==SAT_OK);
    const sat_scene3d_material_t rgb_materials[2]={
        {SAT_SCENE3D_RGB,0x1234u,nullptr,nullptr,SAT_INDEXED_SOLID_OPAQUE,nullptr},
        {SAT_SCENE3D_RGB,0x1234u,nullptr,nullptr,SAT_INDEXED_SOLID_OPAQUE,nullptr}};
    sat_scene3d_instance_t rgb_instance=instance;
    rgb_instance.materials=rgb_materials;
    assert(sat_scene3d_faces_submit_instance(
        &scene,&rgb_instance,3u,screen,world)==SAT_ERR_INVALID_ARG);
    assert(scene.count==0u);
    // The same instance is legal while it keeps its own opaque slot.
    assert(sat_scene3d_faces_submit_instance(
        &scene,&rgb_instance,SAT_SCENE3D_SLOT_INHERIT,screen,world)==SAT_OK);
    assert(scene.count==2u);
    assert(sat_scene3d_faces_flush(&scene)==SAT_OK);

    // RGB capability is captured by the validated binding so a non-opaque
    // submission-wide indexed slot stays rejected without a per-face walk.
    sat_scene3d_instance_binding_t rgb_binding={};
    assert(sat_scene3d_instance_binding_init(
        &rgb_binding,&mesh,rgb_materials,2u,per_face)==SAT_OK);
    assert(rgb_binding.has_rgb);
    assert(sat_scene3d_faces_begin(&scene,&vp,&eye,&forward,
        SAT_FX16_ONE,320u,224u)==SAT_OK);
    rgb_instance.validated_binding=&rgb_binding;
    assert(sat_scene3d_faces_submit_instance(
        &scene,&rgb_instance,3u,screen,world)==SAT_ERR_INVALID_ARG);
    assert(scene.count==0u);
    assert(sat_scene3d_faces_flush(&scene)==SAT_OK);

    emitted_count=0;
    assert(sat_scene3d_faces_begin(&scene,&vp,&eye,&forward,
        SAT_FX16_ONE,320u,224u)==SAT_OK);
    const uint16_t bad_indices[2]={0u,2u};
    sat_scene3d_instance_t invalid_instance=instance;
    invalid_instance.face_materials=bad_indices;
    assert(sat_scene3d_faces_submit_instance(
        &scene,&invalid_instance,SAT_SCENE3D_SLOT_INHERIT,
        screen,world)==SAT_ERR_INVALID_ARG);
    assert(scene.count==0u);
    sat_mesh_t malformed_mesh=mesh;
    sat_scene3d_instance_t malformed_instance=instance;
    malformed_instance.mesh=&malformed_mesh;
    malformed_mesh.vertex_cap=7u;
    assert(sat_scene3d_faces_submit_instance(
        &scene,&malformed_instance,SAT_SCENE3D_SLOT_INHERIT,
        screen,world)==SAT_ERR_INVALID_ARG);
    malformed_mesh=mesh;malformed_mesh.face_cap=1u;
    assert(sat_scene3d_faces_submit_instance(
        &scene,&malformed_instance,SAT_SCENE3D_SLOT_INHERIT,
        screen,world)==SAT_ERR_INVALID_ARG);
    malformed_mesh=mesh;malformed_mesh.vertex_count=0u;
    assert(sat_scene3d_faces_submit_instance(
        &scene,&malformed_instance,SAT_SCENE3D_SLOT_INHERIT,
        screen,world)==SAT_ERR_INVALID_ARG);
    malformed_mesh=mesh;malformed_mesh.face_count=0u;
    assert(sat_scene3d_faces_submit_instance(
        &scene,&malformed_instance,SAT_SCENE3D_SLOT_INHERIT,
        screen,world)==SAT_ERR_INVALID_ARG);
    assert(scene.count==0u && scene.culled_faces==0u &&
           scene.clipped_faces==0u);
    assert(sat_scene3d_faces_flush(&scene)==SAT_OK);
    emitted_count=0;
    sat_camera3d_t camera={};
    camera.eye=eye;camera.target=depth_point;camera.view_proj=vp;
    assert(sat_scene3d_faces_begin_camera(
        &scene,&camera,SAT_FX16_ONE,320u,224u)==SAT_OK);
    assert(sat_scene3d_faces_depth(&scene,&depth_point,&world_depth)==SAT_OK);
    assert(world_depth==10*SAT_FX16_ONE);
    assert(sat_scene3d_faces_flush(&scene)==SAT_OK);
    camera.target=camera.eye;
    assert(sat_scene3d_faces_begin_camera(
        &scene,&camera,SAT_FX16_ONE,320u,224u)==SAT_ERR_INVALID_ARG);

    // Paint order, end to end: one platform has a face BEHIND and another IN
    // FRONT of the actor, which sorting object anchors cannot produce. Equal
    // depths keep submission order, and a higher pass always paints last.
    emitted_count=0;
    assert(sat_scene3d_faces_begin(&scene,&vp,&eye,&forward,
        SAT_FX16_ONE,320u,224u)==SAT_OK);
    sat_vdp1_texture_t order_tex[6]={};
    sat_scene3d_material_t order_mat[6]={};
    const int32_t order_depth[6]={10,2,6,7,7,30};
    const uint16_t order_pass[6]={0u,0u,0u,0u,0u,1u};
    for (uint16_t i=0;i<6u;++i) {
        order_tex[i].valid=1u;
        order_tex[i].srca=static_cast<uint16_t>(100u+i);
        order_mat[i].kind=SAT_SCENE3D_INDEXED_SOLID;
        order_mat[i].texture=&order_tex[i];
        order_mat[i].color_calc_slot=SAT_INDEXED_SOLID_OPAQUE;
        const sat_quad3_t q=quad(order_depth[i]);
        assert(sat_scene3d_faces_submit_quad(
            &scene,&q,&order_mat[i],order_pass[i])==SAT_OK);
    }
    assert(sat_scene3d_faces_flush(&scene)==SAT_OK);
    assert(emitted_count==6u);
    assert(emitted[0]==100u); // depth 10, farthest
    assert(emitted[1]==103u && emitted[2]==104u); // depth 7, submission order
    assert(emitted[3]==102u); // depth 6
    assert(emitted[4]==101u); // depth 2, nearest of pass 0
    assert(emitted[5]==105u); // pass 1 paints last despite being farthest

    // Far faces still order by depth: 300 and 1000 units apart once tied
    // (the key saturated at 256 units), leaving submission order.
    emitted_count=0;
    assert(sat_scene3d_faces_begin(&scene,&vp,&eye,&forward,
        SAT_FX16_ONE,320u,224u)==SAT_OK);
    const int32_t far_depth[2]={300,1000};
    for (uint16_t i=0;i<2u;++i) {
        const sat_quad3_t q=quad(far_depth[i]);
        assert(sat_scene3d_faces_submit_quad(
            &scene,&q,&order_mat[i],0u)==SAT_OK);
    }
    assert(sat_scene3d_faces_flush(&scene)==SAT_OK);
    assert(emitted_count==2u);
    assert(emitted[0]==101u && emitted[1]==100u); // 1000 units paints first

    // Batch preparation uses the same instance algorithm and can be merged
    // into the canonical queue without sorting or emitting independently.
    sat_scene3d_face_t prepared_faces[8]={};
    uint32_t prepared_keys[8]={};

    sat_scene3d_prepare_item_t prepared_item={
        &instance,screen,world,SAT_SCENE3D_SLOT_INHERIT,0u};
    sat_scene3d_prepare_batch_t batch={};
    assert(sat_scene3d_prepare_batch_init(
        &batch,&prepared_item,1u,prepared_faces,prepared_keys,
        8u)==SAT_OK);
    batch.view_proj=vp;
    batch.eye=eye;
    batch.forward=forward;
    batch.near_depth=SAT_FX16_ONE;
    batch.width=320u;
    batch.height=224u;
    assert(sat_scene3d_prepare_batch_execute(&batch)==SAT_OK);
    assert(batch.metrics.source_faces==2u &&
           batch.metrics.prepared_faces==2u && batch.metrics.culled_faces==0u);
    sat_scene3d_face_t reference_faces[8]={};
    uint32_t reference_keys[8]={};

    sat_scene3d_prepare_batch_t reference_batch={};
    assert(sat_scene3d_prepare_batch_init(
        &reference_batch,&prepared_item,1u,reference_faces,reference_keys,
        8u)==SAT_OK);
    reference_batch.view_proj=vp;
    reference_batch.eye=eye;
    reference_batch.forward=forward;
    reference_batch.near_depth=SAT_FX16_ONE;
    reference_batch.width=320u;
    reference_batch.height=224u;
    assert(sat_scene3d_prepare_batch_execute(&reference_batch)==SAT_OK);
    assert(reference_batch.metrics.source_faces==batch.metrics.source_faces);
    assert(reference_batch.metrics.prepared_faces==batch.metrics.prepared_faces);
    assert(reference_batch.metrics.culled_faces==batch.metrics.culled_faces);
    assert(reference_batch.metrics.clipped_faces==batch.metrics.clipped_faces);
    for (uint16_t i=0u;i<batch.metrics.prepared_faces;++i) {
        assert(batch.keys[i]==reference_keys[i]);
        assert(same_face(batch.faces[i],reference_faces[i]));
    }

    // Partitioning is a bounded source-order view: the selected descriptors
    // inherit camera state, while output storage and metrics stay private to
    // the slice that a second executor may prepare.
    sat_mat4_t source_worlds[3]={translation,translation,translation};
    sat_scene3d_instance_t source_instances[3]={instance,instance,instance};
    sat_projected_vertex_t source_screen[3][8]={};
    sat_vec3_t source_world_vertices[3][8]={};
    sat_scene3d_prepare_item_t source_items[3]={};
    for(uint8_t i=0u;i<3u;++i) {
        source_worlds[i].m[11]=(3u+3u*i)*SAT_FX16_ONE;
        source_instances[i].world=&source_worlds[i];
        source_items[i]=(sat_scene3d_prepare_item_t){
            &source_instances[i],source_screen[i],source_world_vertices[i],
            SAT_SCENE3D_SLOT_INHERIT,0u};
    }
    sat_scene3d_face_t source_faces[8]={};
    uint32_t source_keys[8]={};

    sat_scene3d_prepare_batch_t source_batch={};
    assert(sat_scene3d_prepare_batch_init(
        &source_batch,source_items,3u,source_faces,source_keys,
        8u)==SAT_OK);
    source_batch.view_proj=vp;
    source_batch.eye=eye;
    source_batch.forward=forward;
    source_batch.near_depth=SAT_FX16_ONE;
    source_batch.width=320u;
    source_batch.height=224u;
    assert(sat_scene3d_prepare_batch_execute(&source_batch)==SAT_OK);
    assert(source_batch.metrics.prepared_faces==6u);
    sat_scene3d_prepare_item_t slice_items[2]={};
    sat_scene3d_face_t slice_faces[8]={};
    uint32_t slice_keys[8]={};

    sat_scene3d_prepare_batch_t slice={};
    source_batch.dispatch=SAT_SCENE3D_PREPARE_DISPATCH_MASTER;
    assert(sat_scene3d_prepare_batch_slice(
        &source_batch,1u,2u,slice_items,slice_faces,slice_keys,
        8u,&slice)==SAT_OK);
    assert(slice.dispatch==SAT_SCENE3D_PREPARE_DISPATCH_MASTER);
    assert(slice.items==slice_items && slice.item_count==2u);
    assert(slice.items[0].instance==&source_instances[1] &&
           slice.items[1].instance==&source_instances[2]);
    assert(slice.view_proj.m[0]==vp.m[0] && slice.width==320u &&
           slice.height==224u);
    assert(sat_scene3d_prepare_batch_execute(&slice)==SAT_OK);
    assert(slice.metrics.source_faces==4u &&
           slice.metrics.prepared_faces==4u);
    /* Local slice ordering must not rewrite keys relative to that slice's
     * narrower depth range: merging this suffix must be byte-for-byte
     * equivalent to the corresponding suffix of a whole-batch preparation. */
    for(uint16_t i=0u;i<slice.metrics.prepared_faces;++i) {
        assert(slice_keys[i]==source_keys[i+2u]);
        assert(same_face(slice_faces[i],source_faces[i+2u]));
    }
    assert(sat_scene3d_prepare_batch_slice(
        &source_batch,2u,2u,slice_items,slice_faces,slice_keys,
        8u,&slice)==SAT_ERR_INVALID_ARG);

    assert(sat_scene3d_faces_begin(&scene,&vp,&eye,&forward,
        SAT_FX16_ONE,320u,224u)==SAT_OK);
    assert(sat_scene3d_faces_merge_prepared(&scene,&batch)==SAT_OK);
    assert(scene.count==2u && scene.keys[0]==prepared_keys[0] &&
           scene.keys[1]==prepared_keys[1]);
    assert(sat_scene3d_faces_flush(&scene)==SAT_OK);

    sat_scene3d_face_t too_small_faces[1]={};
    uint32_t too_small_keys[1]={};

    sat_scene3d_prepare_batch_t too_small={};
    assert(sat_scene3d_prepare_batch_init(
        &too_small,&prepared_item,1u,too_small_faces,too_small_keys,
        1u)==SAT_OK);
    too_small.view_proj=vp;
    too_small.eye=eye;
    too_small.forward=forward;
    too_small.near_depth=SAT_FX16_ONE;
    too_small.width=320u;
    too_small.height=224u;
    assert(sat_scene3d_prepare_batch_execute(&too_small)==SAT_ERR_CAPACITY);
    assert(too_small.metrics.prepared_faces==0u);

    // Invalid descriptors reset no successful-face count. A caller that
    // rejects this batch must therefore not merge whatever bytes happened to
    // remain in its output storage from an earlier frame.
    sat_scene3d_prepare_item_t invalid_item=prepared_item;
    invalid_item.instance=nullptr;
    sat_scene3d_face_t invalid_faces[8]={};
    uint32_t invalid_keys[8]={};

    sat_scene3d_prepare_batch_t invalid_batch={};
    assert(sat_scene3d_prepare_batch_init(
        &invalid_batch,&invalid_item,1u,invalid_faces,invalid_keys,
        8u)==SAT_OK);
    invalid_batch.view_proj=vp;
    invalid_batch.eye=eye;
    invalid_batch.forward=forward;
    invalid_batch.near_depth=SAT_FX16_ONE;
    invalid_batch.width=320u;
    invalid_batch.height=224u;
    invalid_faces[0].world.v[0].x=1234;
    assert(sat_scene3d_prepare_batch_execute(&invalid_batch)==SAT_ERR_INVALID_ARG);
    assert(invalid_batch.metrics.prepared_faces==0u);

    // A failed merge is atomic: capacity exhaustion never exposes a partial
    // batch to the canonical scene.
    sat_scene3d_face_t one_face[1]={};
    uint32_t one_key[1]={};
    uint16_t one_order[1]={};
    sat_scene3d_faces_t small_scene={};
    assert(sat_scene3d_faces_init(
        &small_scene,one_face,one_key,one_order,1u)==SAT_OK);
    assert(sat_scene3d_faces_begin(
        &small_scene,&vp,&eye,&forward,SAT_FX16_ONE,320u,224u)==SAT_OK);
    assert(sat_scene3d_faces_merge_prepared(&small_scene,&batch)==SAT_ERR_CAPACITY);
    assert(small_scene.count==0u);

    // Passes occupy twelve bits. Reject unrepresentable values before
    // touching queue storage, even for compound box/instance submissions.
    assert(sat_scene3d_faces_begin(&scene,&vp,&eye,&forward,
        SAT_FX16_ONE,320u,224u)==SAT_OK);
    const uint16_t invalid_pass=static_cast<uint16_t>(SAT_SCENE3D_PASS_MAX+1u);
    const sat_quad3_t pass_quad=quad(2);
    assert(sat_scene3d_faces_submit_quad(
        &scene,&pass_quad,&near_mat,invalid_pass)==SAT_ERR_INVALID_ARG);
    sat_indexed_box3_t pass_box{};
    assert(sat_scene3d_faces_submit_box(
        &scene,&pass_box,SAT_INDEXED_SOLID_OPAQUE,invalid_pass)==SAT_ERR_INVALID_ARG);
    sat_scene3d_instance_t pass_instance=instance;
    pass_instance.pass=invalid_pass;
    assert(sat_scene3d_faces_submit_instance(
        &scene,&pass_instance,SAT_SCENE3D_SLOT_INHERIT,
        screen,world)==SAT_ERR_INVALID_ARG);
    assert(scene.count==0u);
    assert(sat_scene3d_faces_submit_quad(
        &scene,&pass_quad,&near_mat,SAT_SCENE3D_PASS_MAX)==SAT_OK);
    assert((scene.keys[0]>>20u)==0u);
    assert(sat_scene3d_faces_flush(&scene)==SAT_OK);
    assert(scene.emitted_faces==1u && scene.skipped_faces==0u);

    // A box's second face can fail projection AFTER its first face was
    // admitted. The compound operation must restore the previous queue and
    // all admission telemetry rather than leak an untracked orphan face.
    emitted_count=0u;
    assert(sat_scene3d_faces_begin(&scene,&vp,&eye,&forward,
        SAT_FX16_ONE,320u,224u)==SAT_OK);
    assert(sat_scene3d_faces_submit_quad(
        &scene,&near,&near_mat,0u)==SAT_OK);
    const uint16_t pre_count=scene.count;
    const uint16_t pre_culled=scene.culled_faces;
    const uint16_t pre_clipped=scene.clipped_faces;
    const uint32_t pre_key=scene.keys[0];
    const sat_scene3d_face_t pre_face=scene.entries[0];
    sat_indexed_box3_t box_for_failure{};
    box_for_failure.x_material=&near_tex;
    box_for_failure.z_material=&far_tex;
    project_fail_call=static_cast<uint16_t>(project_calls+2u);
    assert(sat_scene3d_faces_submit_box(
        &scene,&box_for_failure,SAT_INDEXED_SOLID_OPAQUE,0u)==SAT_ERR_UNSUPPORTED);
    project_fail_call=0u;
    assert(scene.count==pre_count);
    assert(scene.culled_faces==pre_culled && scene.clipped_faces==pre_clipped);
    assert(scene.keys[0]==pre_key && same_face(scene.entries[0],pre_face));
    assert(sat_scene3d_faces_flush(&scene)==SAT_OK);
    assert(emitted_count==1u && emitted[0]==near_tex.srca);

    // RGB geometry the projection cannot draw directly is clipped in world
    // space like indexed faces, not skipped.
    emitted_count=0;
    assert(sat_scene3d_faces_begin(&scene,&vp,&eye,&forward,
        SAT_FX16_ONE,320u,224u)==SAT_OK);
    sat_scene3d_material_t rgb{};
    rgb.kind=SAT_SCENE3D_RGB;
    rgb.color_calc_slot=SAT_INDEXED_SOLID_OPAQUE;
    rgb.rgb555=0x801Fu;
    assert(sat_scene3d_faces_submit_quad(
        &scene,&oversized,&rgb,0u)==SAT_OK);
    assert(sat_scene3d_faces_submit_quad(
        &scene,&pass_quad,&near_mat,0u)==SAT_OK);
    assert(sat_scene3d_faces_flush(&scene)==SAT_OK);
    assert(scene.emitted_faces==2u && scene.skipped_faces==0u);
    assert(scene.fallback_faces==1u);
    assert(emitted_count==2u);
    assert((emitted[0]==0x801Fu && emitted[1]==near_tex.srca) ||
           (emitted[1]==0x801Fu && emitted[0]==near_tex.srca));

    // An actual HAL rejection cannot count a queued face as emitted.
    emitted_count=0;
    assert(sat_scene3d_faces_begin(&scene,&vp,&eye,&forward,
        SAT_FX16_ONE,320u,224u)==SAT_OK);
    assert(sat_scene3d_faces_submit_quad(
        &scene,&pass_quad,&near_mat,0u)==SAT_OK);
    distorted_draw_status=SAT_ERR_CAPACITY;
    assert(sat_scene3d_faces_flush(&scene)==SAT_ERR_CAPACITY);
    assert(scene.active==0u && scene.emitted_faces==0u);
    assert(scene.skipped_faces==0u && emitted_count==0u);
    distorted_draw_status=SAT_OK;

    // Raw L1 remains independent, while an owner span is always checked
    // BEFORE even a farther valid face can be emitted. Slot reuse may leave
    // the raw texture descriptor valid, so the generation matters.
    sat_scene3d_owner_span_t spans[1]={};
    emitted_count=0u;
    assert(sat_scene3d_faces_begin(&scene,&vp,&eye,&forward,
        SAT_FX16_ONE,320u,224u)==SAT_OK);
    assert(sat_scene3d_faces_bind_owner_validator(
        &scene,validate_owner_for_test,nullptr,spans,1u)==SAT_ERR_INVALID_ARG);
    assert(sat_scene3d_faces_submit_projected_material(
        &scene,&cached_quad,2*SAT_FX16_ONE,&near_mat,0u)==SAT_OK);
    // No verifier bound: marking is refused, and the raw face still draws.
    assert(sat_scene3d_faces_mark_owner(
        &scene,0u,1u,0u,5u,&near_tex)==SAT_ERR_INVALID_ARG);
    assert(sat_scene3d_faces_owner_span_available(&scene)==0u);
    assert(sat_scene3d_faces_flush(&scene)==SAT_OK);
    assert(emitted_count==1u);

    // A verifier needs span storage.
    assert(sat_scene3d_faces_bind_owner_validator(
        &scene,validate_owner_for_test,nullptr,nullptr,1u)==SAT_ERR_INVALID_ARG);
    assert(sat_scene3d_faces_bind_owner_validator(
        &scene,validate_owner_for_test,nullptr,spans,0u)==SAT_ERR_INVALID_ARG);
    assert(sat_scene3d_faces_bind_owner_validator(
        &scene,validate_owner_for_test,nullptr,spans,1u)==SAT_OK);
    verified_owner_generation=6u; // Same native descriptor, recycled owner.
    emitted_count=0u;
    assert(sat_scene3d_faces_begin(&scene,&vp,&eye,&forward,
        SAT_FX16_ONE,320u,224u)==SAT_OK);
    assert(sat_scene3d_faces_submit_projected_material(
        &scene,&cached_quad,2*SAT_FX16_ONE,&near_mat,0u)==SAT_OK);
    // Spans must cover queued faces only and have at least one face.
    assert(sat_scene3d_faces_mark_owner(
        &scene,0u,2u,0u,5u,&near_tex)==SAT_ERR_INVALID_ARG);
    assert(sat_scene3d_faces_mark_owner(
        &scene,0u,0u,0u,5u,&near_tex)==SAT_ERR_INVALID_ARG);
    assert(sat_scene3d_faces_owner_span_available(&scene)==1u);
    assert(sat_scene3d_faces_mark_owner(
        &scene,0u,1u,0u,5u,&near_tex)==SAT_OK);
    assert(sat_scene3d_faces_owner_span_available(&scene)==0u);
    assert(sat_scene3d_faces_mark_owner(
        &scene,0u,1u,0u,5u,&near_tex)==SAT_ERR_CAPACITY);
    assert(sat_scene3d_faces_flush(&scene)==SAT_ERR_INVALID_ARG);
    assert(emitted_count==0u && scene.count==0u && !scene.active);

    // The current generation passes, and begin() clears last frame's spans.
    assert(sat_scene3d_faces_begin(&scene,&vp,&eye,&forward,
        SAT_FX16_ONE,320u,224u)==SAT_OK);
    assert(scene.owner_span_count==0u);
    assert(sat_scene3d_faces_submit_projected_material(
        &scene,&cached_quad,2*SAT_FX16_ONE,&near_mat,0u)==SAT_OK);
    assert(sat_scene3d_faces_mark_owner(
        &scene,0u,1u,0u,6u,&near_tex)==SAT_OK);
    assert(sat_scene3d_faces_flush(&scene)==SAT_OK);
    assert(emitted_count==1u && emitted[0]==near_tex.srca);

    // A span left beyond the queue (e.g. after an external rollback) is
    // rejected instead of validating faces that no longer exist.
    emitted_count=0u;
    assert(sat_scene3d_faces_begin(&scene,&vp,&eye,&forward,
        SAT_FX16_ONE,320u,224u)==SAT_OK);
    assert(sat_scene3d_faces_submit_projected_material(
        &scene,&cached_quad,2*SAT_FX16_ONE,&near_mat,0u)==SAT_OK);
    assert(sat_scene3d_faces_mark_owner(
        &scene,0u,1u,0u,6u,&near_tex)==SAT_OK);
    scene.count=0u;
    assert(sat_scene3d_faces_flush(&scene)==SAT_ERR_INVALID_ARG);
    assert(emitted_count==0u);

    emitted_count=0;
    sat_scene3d_material_t mesh_mat=near_mat;
    mesh_mat.sprite_flags=SAT_SPRITE_FLAG_MESH;
    assert(sat_scene3d_faces_begin(&scene,&vp,&eye,&forward,SAT_FX16_ONE,320u,224u)==SAT_OK);
    assert(sat_scene3d_faces_submit_projected_material(&scene,&cached_quad,2*SAT_FX16_ONE,&mesh_mat,0u)==SAT_OK);
    assert(sat_scene3d_faces_flush(&scene)==SAT_OK);
    assert(last_sprite_flags==SAT_SPRITE_FLAG_MESH);
    mesh_mat.sprite_flags=SAT_SPRITE_FLAG_HALF_TRANSPARENT;
    assert(sat_scene3d_faces_begin(&scene,&vp,&eye,&forward,SAT_FX16_ONE,320u,224u)==SAT_OK);
    assert(sat_scene3d_faces_submit_projected_material(&scene,&cached_quad,2*SAT_FX16_ONE,&mesh_mat,0u)==SAT_ERR_INVALID_ARG);
    sat_scene3d_projected_face_t effected_hot[16] = {};
    assert(sat_scene3d_faces_flush(&scene)==SAT_OK);
    assert(sat_scene3d_faces_use_projected_storage(&scene,effected_hot,16)==SAT_OK);
    sat_scene3d_material_t half={};
    half.kind=SAT_SCENE3D_RGB;
    half.rgb555=0x83E0u;
    half.color_calc_slot=SAT_INDEXED_SOLID_OPAQUE;
    half.sprite_flags=SAT_SPRITE_FLAG_HALF_TRANSPARENT;
    assert(sat_scene3d_faces_begin(&scene,&vp,&eye,&forward,SAT_FX16_ONE,320u,224u)==SAT_OK);
    assert(sat_scene3d_faces_submit_projected_material(&scene,&cached_quad,2*SAT_FX16_ONE,&half,0u)==SAT_OK);
    assert(effected_hot[0].kind==SAT_SCENE3D_PROJECTED_COLD);
    assert(sat_scene3d_faces_flush(&scene)==SAT_OK);
    assert(last_polygon_flags==SAT_SPRITE_FLAG_HALF_TRANSPARENT);
    half.rgb555=0x03E0u;
    assert(sat_scene3d_faces_begin(&scene,&vp,&eye,&forward,SAT_FX16_ONE,320u,224u)==SAT_OK);
    assert(sat_scene3d_faces_submit_projected_material(&scene,&cached_quad,2*SAT_FX16_ONE,&half,0u)==SAT_ERR_INVALID_ARG);
    sat_scene3d_material_t half_ok=half;
    half_ok.rgb555=0x83E0u;half_ok.sprite_flags=0u;
    /* A view reaches as far outside itself as the whole screen does, within
     * the VDP1's range from its own middle. */
    assert(sat_scene3d_faces_flush(&scene)==SAT_OK);
    assert(sat_scene3d_faces_begin(&scene,&vp,&eye,&forward,SAT_FX16_ONE,640u,112u)==SAT_OK);
    const uint16_t narrow=scene.reach_y;
    assert(sat_scene3d_faces_set_view(&scene,320u,168u,640u,224u)==SAT_OK);
    assert(scene.center_x==320u && scene.center_y==168u);
    assert(scene.reach_x==703u && scene.reach_y==2u*narrow);
    {
        /* w = 1: y = -1 is the lower edge of the view, 56 dots below its
         * middle, whatever the height of the screen. */
        sat_mat4_t straight={};
        straight.m[0]=straight.m[5]=straight.m[10]=straight.m[15]=SAT_FX16_ONE;
        scene.view_proj=straight;
        const sat_fx16_t one=SAT_FX16_ONE;
        const sat_quad3_t edge={{{-one,one,0},{one,one,0},{one,-one,0},{-one,-one,0}}};
        const uint16_t calls=project_calls,at=scene.count;
        assert(sat_scene3d_faces_submit_quad(&scene,&edge,&half_ok,0u)==SAT_OK);
        assert(project_calls==calls && scene.count==at+1u);
        int16_t corner[8];
        std::memcpy(corner,effected_hot[at].xy,sizeof(corner));
        assert(corner[0]==-320 && corner[1]==-56 && corner[4]==320 && corner[5]==56);
    }
    assert(sat_scene3d_faces_flush(&scene)==SAT_OK);
    /* Side by side at 640 the right view has too little range left. */
    assert(sat_scene3d_faces_begin(&scene,&vp,&eye,&forward,SAT_FX16_ONE,320u,224u)==SAT_OK);
    assert(sat_scene3d_faces_set_view(&scene,480u,112u,640u,224u)==SAT_ERR_UNSUPPORTED);
    assert(scene.center_x==160u);
    std::puts("scene3d_faces api: OK");
    return 0;
}

extern "C" sat_result_t sat_draw_sprite_distorted_gouraud(const sat_distorted_sprite_cmd_t* cmd,const uint16_t*) { return sat_draw_sprite_distorted(cmd); }
extern "C" sat_result_t sat_draw_indexed_textured_quad3_gouraud(const sat_quad3_t* q,const sat_indexed_solid_render3d_t* p,const sat_vdp1_texture_t* t,const uint16_t*,uint8_t* out) { return sat_draw_indexed_textured_quad3(q,p,t,out); }
// The flush fallback composed from the spies above, as indexed.cpp draws it.
sat_result_t saturn::graphics::scene3d::draw_textured_quad_or_solid(
    const sat_quad3_t& q,const sat_indexed_solid_render3d_t& p,
    const sat_vdp1_texture_t* t,const uint16_t* gouraud,uint16_t fallback) {
    uint8_t drawn=0u;
    const sat_result_t st=gouraud?sat_draw_indexed_textured_quad3_gouraud(&q,&p,t,gouraud,&drawn):
                                  sat_draw_indexed_textured_quad3(&q,&p,t,&drawn);
    if(st==SAT_OK && !drawn && fallback!=0u) return sat_draw_polygon_quad3(&q,&p,fallback);
    return st;
}

// Preserve the scene tests' draw/failure spy for the fused opaque route.
sat_result_t saturn::internal::draw_projected_sprite(const sat_quad2_t& quad,
    const sat_vdp1_texture_t& texture, uint16_t flags) {
    sat_distorted_sprite_cmd_t cmd{};
    cmd.texture=&texture;cmd.flags=flags;
    for(unsigned i=0;i<4;++i){cmd.x[i]=quad.x[i];cmd.y[i]=quad.y[i];}
    return sat_draw_sprite_distorted(&cmd);
}

sat_result_t saturn::internal::draw_projected_program(const sat_quad2_t& quad,
    const sat_scene3d_material_program_t& program) {
    return draw_projected_sprite(quad,*program.texture,
        (program.command[2]&0x0100u)?SAT_SPRITE_FLAG_MESH:0u);
}

#include "tests/host_stubs/projected_program_spy.hpp"
