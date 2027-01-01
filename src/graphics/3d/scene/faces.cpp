#include <stddef.h>
#include "saturn/scene3d_faces.h"
#include "saturn/parallel.h"
#include "saturn/vdp1_color_calc.h"
#include "src/core/geometry/mesh_logic.hpp"
#include "src/graphics/3d/rendering/logic.hpp"
#include "src/graphics/3d/scene/capture.hpp"
#include "src/graphics/3d/scene/faces_flush.hpp"
#include "src/graphics/3d/scene/program_run_sh2.hpp"
#include "src/graphics/3d/scene/projected_bounds_sh2.hpp"
#include "src/graphics/3d/scene/screen_cull_sh2.hpp"
#include "src/hal/sh2/frt.hpp"
#include "src/graphics/vdp1/projected.hpp"
#include "src/core/runtime/logic.hpp"
#include "src/core/runtime/state.hpp"
#include "src/hal/vdp1/vdp1.hpp"

#include <stdint.h>


#ifndef SAT_PROFILE_METRICS
#define SAT_PROFILE_METRICS 0
#endif

#if UINTPTR_MAX == UINT32_MAX
static_assert(sizeof(sat_scene3d_face_t)==104u,"compiled material tag must use face padding");
static_assert(sizeof(sat_scene3d_projected_face_t)==24u,"projected hot queue ABI");
static_assert(sizeof(sat_scene3d_material_program_t)==16u,"compact material program ABI");
#endif

namespace {
/* The scene direct draws queue into, if any (sat_scene3d_capture_begin). */
struct Capture {
    sat_scene3d_faces_t* scene;
    uint16_t pass;
    uint16_t first;
};
Capture g_capture{};


#if SAT_PROFILE_METRICS
uint32_t g_test_painter_ticks;
uint32_t g_test_emit_ticks;
uint32_t g_test_projection_ticks;
uint32_t g_test_prepare_ticks;
#endif

/* Two consecutive 16-bit command words as one 32-bit store: `first` at the
 * lower address on either byte order (the SH-2 is big-endian; host tests
 * are not). */
inline uint32_t command_pair(uint16_t first,uint16_t second) {
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__==__ORDER_LITTLE_ENDIAN__
    return (static_cast<uint32_t>(second)<<16)|first;
#else
    return (static_cast<uint32_t>(first)<<16)|second;
#endif
}
/* Two 16-bit fields at a 4-byte boundary, read as the 32-bit word they are
 * in memory; one load instead of two loads and a merge. */
typedef uint32_t __attribute__((may_alias,aligned(4))) aligned_pair_t;
inline uint32_t load_pair(const int16_t* first) {
    return *reinterpret_cast<const aligned_pair_t*>(first);
}
inline uint32_t load_pair(const uint16_t* first) {
    return *reinterpret_cast<const aligned_pair_t*>(first);
}
static_assert(offsetof(sat_projected_vertex_t,x)==0 && offsetof(sat_projected_vertex_t,y)==2 &&
    alignof(sat_projected_vertex_t)>=4,"a vertex's x and y must be one aligned word");
static_assert(offsetof(sat_vdp1_projected_program_t,command)==0 &&
    alignof(sat_vdp1_projected_program_t)>=4,"command[2] and command[4] must be aligned words");
/* An entry's kind, cached_projected and reserved as the one word they share:
 * Work RAM is written through the cache, so one store, not three. */
static_assert(offsetof(sat_scene3d_projected_face_t,kind)%4u==0 &&
    offsetof(sat_scene3d_projected_face_t,cached_projected)==offsetof(sat_scene3d_projected_face_t,kind)+1u &&
    offsetof(sat_scene3d_projected_face_t,reserved)==offsetof(sat_scene3d_projected_face_t,kind)+2u,
    "kind, cached_projected and reserved must be one aligned word");
inline void store_kind(sat_scene3d_projected_face_t& item,uint8_t kind,uint8_t cached,uint16_t reserved) {
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__==__ORDER_LITTLE_ENDIAN__
    const uint32_t word=static_cast<uint32_t>(reserved)<<16|static_cast<uint32_t>(cached)<<8|kind;
#else
    const uint32_t word=static_cast<uint32_t>(kind)<<24|static_cast<uint32_t>(cached)<<16|reserved;
#endif
    *reinterpret_cast<aligned_pair_t*>(&item.kind)=word;
}
inline sat_quad2_t quad_of_pairs(const uint32_t xy[4]) {
    sat_quad2_t quad;
    for(uint8_t c=0;c<4u;++c) {
        int16_t pair[2];
        __builtin_memcpy(pair,&xy[c],sizeof(pair));
        quad.x[c]=pair[0];quad.y[c]=pair[1];
    }
    return quad;
}

uint16_t remaining(const sat_scene3d_faces_t* scene) {
    return static_cast<uint16_t>(scene->capacity-scene->count-scene->projected_gap);
}
const sat_scene3d_projected_face_t& projected_at(const sat_scene3d_faces_t* scene,uint16_t index) {
    return scene->projected_entries[scene->projected_indices?scene->projected_indices[index]:index];
}
sat_scene3d_projected_face_t& append_projected(sat_scene3d_faces_t* scene) {
    const uint16_t physical=static_cast<uint16_t>(scene->count+scene->projected_gap);
    if(scene->projected_indices)scene->projected_indices[scene->count]=physical;
    return scene->projected_entries[physical];
}

bool valid_material(const sat_scene3d_material_t& m) {
    if (m.kind==SAT_SCENE3D_RGB)
        return m.color_calc_slot==SAT_INDEXED_SOLID_OPAQUE &&
            saturn::core::validate_polygon_effects(m.rgb555,m.sprite_flags)==SAT_OK;
    if ((m.sprite_flags & ~(SAT_SPRITE_FLAG_OPAQUE|SAT_SPRITE_FLAG_MESH|SAT_SPRITE_FLAG_HIGH_SPEED_SHRINK))!=0u)
        return false;
    // Indexed8 palette texels do not support the RGB Gouraud arithmetic path.
    if (m.vertex_gouraud &&
        !(m.kind==SAT_SCENE3D_INDEXED_TEXTURED && m.texture &&
          m.texture->format==SAT_VDP1_TEXTURE_LUT4 && m.color_calc_slot==SAT_INDEXED_SOLID_OPAQUE)) return false;
    if (m.kind==SAT_SCENE3D_INDEXED_TILED)
        return m.tiled && m.tiled->full && m.tiled->full->valid &&
            (m.color_calc_slot==SAT_INDEXED_SOLID_OPAQUE ||
             m.color_calc_slot<8u || m.color_calc_slot==SAT_VDP2_SPRITE_ADD);
    if (m.kind!=SAT_SCENE3D_INDEXED_SOLID &&
        m.kind!=SAT_SCENE3D_INDEXED_TEXTURED) return false;
    return m.texture && m.texture->valid &&
        (m.color_calc_slot==SAT_INDEXED_SOLID_OPAQUE ||
         m.color_calc_slot<8u || m.color_calc_slot==SAT_VDP2_SPRITE_ADD);
}

/* sat_project_vertices maps to the whole screen; a view has a size of its own. */
sat_result_t project_points(const sat_scene3d_faces_t& scene,const sat_vec3_t* points,
                            uint16_t count,sat_projected_vertex_t* out) {
    if(!scene.part_of_screen)return sat_project_vertices(&scene.view_proj,points,count,out);
    saturn::core::render3d::project_vertices(scene.view_proj.m,points,count,
        static_cast<int16_t>(scene.width),static_cast<int16_t>(scene.height),out);
    return SAT_OK;
}

bool within_reach(const sat_scene3d_faces_t& scene,int32_t x,int32_t y) {
    const int32_t bx=scene.reach_x,by=scene.reach_y;
    return x>=-bx && x<=bx && y>=-by && y<=by;
}

/* A face the hardware can draw from its projected corners alone: every
 * corner past the near plane, and none so far off-screen that projection
 * clamped it. Off-screen corners inside that bound are left to the VDP1's
 * system clipping instead of the slow re-projecting fallback in emit(). */
bool safe_projection(const sat_scene3d_faces_t& scene,
                     const sat_projected_vertex_t* vertices,
                     const uint16_t* indices, bool rgb) {
    // VDP1 manual 6.7: signed command coordinates are -1024..1023.
    // Solid polygons can use system clipping beyond the texture stretch
    // guard. Keep both command and center-relative framebuffer coordinates
    // inside that range; projection-clamped values cannot pass these checks.
    constexpr int32_t kVdp1CoordinateMin=-1024, kVdp1CoordinateMax=1023;
    for (uint8_t c=0;c<4u;++c) {
        const sat_projected_vertex_t& p=vertices[indices[c]];
        if (p.w<scene.near_depth) return false;
        if(rgb) {
            if(p.x<kVdp1CoordinateMin || p.y<kVdp1CoordinateMin ||
               p.x>kVdp1CoordinateMax-static_cast<int32_t>(scene.center_x) ||
               p.y>kVdp1CoordinateMax-static_cast<int32_t>(scene.center_y)) return false;
        } else if(!within_reach(scene,p.x,p.y)) return false;
    }
    return true;
}

/* Conservative homogeneous-frustum reject for one optional instance AABB.
 * Eight corners are constant work regardless of mesh size. With a world
 * transform, compose VP*world once so each corner pays one matrix-vector
 * transform. A box that straddles any plane stays visible; only a box whose
 * every corner lies outside the same clip plane is rejected. */
sat_result_t instance_bounds_visible(
    const sat_scene3d_faces_t& scene,const sat_scene3d_instance_t& instance,
    bool* out_visible) {
    if (!out_visible || !instance.bounds) return SAT_ERR_INVALID_ARG;
    const sat_aabb3_t& bounds=*instance.bounds;
    if (bounds.half.x<0 || bounds.half.y<0 || bounds.half.z<0)
        return SAT_ERR_INVALID_ARG;
    const int64_t lo64[3]={
        static_cast<int64_t>(bounds.center.x)-bounds.half.x,
        static_cast<int64_t>(bounds.center.y)-bounds.half.y,
        static_cast<int64_t>(bounds.center.z)-bounds.half.z};
    const int64_t hi64[3]={
        static_cast<int64_t>(bounds.center.x)+bounds.half.x,
        static_cast<int64_t>(bounds.center.y)+bounds.half.y,
        static_cast<int64_t>(bounds.center.z)+bounds.half.z};
    for (uint8_t axis=0u;axis<3u;++axis)
        if (lo64[axis]<INT32_MIN || hi64[axis]>INT32_MAX)
            return SAT_ERR_INVALID_ARG;
    const sat_fx16_t lo[3]={
        static_cast<sat_fx16_t>(lo64[0]),static_cast<sat_fx16_t>(lo64[1]),
        static_cast<sat_fx16_t>(lo64[2])};
    const sat_fx16_t hi[3]={
        static_cast<sat_fx16_t>(hi64[0]),static_cast<sat_fx16_t>(hi64[1]),
        static_cast<sat_fx16_t>(hi64[2])};

    sat_fx16_t combined[16];
    const sat_fx16_t* clip_matrix=scene.view_proj.m;
    if (instance.world) {
        saturn::core::math3d::mat4_multiply(
            combined,scene.view_proj.m,instance.world->m);
        clip_matrix=combined;
    }

    uint8_t outside_all=0x3Fu;
    for (uint8_t corner=0u;corner<8u;++corner) {
        const sat_vec4_t clip=saturn::core::math3d::mat4_transform_vec4(
            clip_matrix,
            (corner&1u)?hi[0]:lo[0],
            (corner&2u)?hi[1]:lo[1],
            (corner&4u)?hi[2]:lo[2],
            SAT_FX16_ONE);
        const int64_t x=clip.x,y=clip.y,z=clip.z,w=clip.w;
        uint8_t outside=0u;
        if (x < -w) outside|=1u<<0u;
        if (x >  w) outside|=1u<<1u;
        if (y < -w) outside|=1u<<2u;
        if (y >  w) outside|=1u<<3u;
        if (z < -w) outside|=1u<<4u;
        if (z >  w) outside|=1u<<5u;
        outside_all=static_cast<uint8_t>(outside_all&outside);
        if (outside_all==0u) {
            *out_visible=true;
            return SAT_OK;
        }
    }
    *out_visible=false;
    return SAT_OK;
}

/* Exact fast path for unit signed-axis permutations (quarter-turns, mirrors
 * and axis swaps). It replaces fixed-point multiplies by exact copies/signs;
 * scaled or interpolated rotations retain the generic matrix-vector path. */
bool transform_signed_axes(
    const sat_mat4_t& transform,const sat_vec3_t* input,uint16_t count,
    sat_vec3_t* output) {
    constexpr sat_fx16_t kOne=SAT_FX16_ONE;
    const bool yaw_positive=transform.m[0]==0 && transform.m[1]==0 &&
        transform.m[2]==kOne && transform.m[4]==0 && transform.m[5]==kOne &&
        transform.m[6]==0 && transform.m[8]==-kOne && transform.m[9]==0 &&
        transform.m[10]==0;
    const bool yaw_negative=transform.m[0]==0 && transform.m[1]==0 &&
        transform.m[2]==-kOne && transform.m[4]==0 && transform.m[5]==kOne &&
        transform.m[6]==0 && transform.m[8]==kOne && transform.m[9]==0 &&
        transform.m[10]==0;
    if((yaw_positive || yaw_negative) && transform.m[12]==0 &&
       transform.m[13]==0 && transform.m[14]==0 && transform.m[15]==kOne) {
        const int32_t tx=transform.m[3],ty=transform.m[7],tz=transform.m[11];
        const int32_t direction=yaw_positive?1:-1;
        for(uint16_t i=0;i<count;++i) {
            const sat_vec3_t& p=input[i];
            const int64_t x=static_cast<int64_t>(direction)*p.z+tx;
            const int64_t z=-static_cast<int64_t>(direction)*p.x+tz;
            const int64_t y=static_cast<int64_t>(p.y)+ty;
            if(x<INT32_MIN || x>INT32_MAX || y<INT32_MIN || y>INT32_MAX ||
               z<INT32_MIN || z>INT32_MAX ||
               ((direction<0 && p.z==INT32_MIN) ||
                (direction>0 && p.x==INT32_MIN))) {
                const sat_vec4_t transformed=saturn::core::math3d::mat4_transform_vec4(
                    transform.m,p.x,p.y,p.z,SAT_FX16_ONE);
                output[i]={transformed.x,transformed.y,transformed.z};
            } else {
                output[i]={static_cast<int32_t>(x),static_cast<int32_t>(y),
                           static_cast<int32_t>(z)};
            }
        }
        return true;
    }
    uint8_t axis[3]={0u,0u,0u};
    int8_t sign[3]={0,0,0};
    uint8_t used=0u;
    for(uint8_t row=0;row<3u;++row) {
        uint8_t found=0u;
        for(uint8_t col=0;col<3u;++col) {
            const sat_fx16_t value=transform.m[row*4u+col];
            if(value==0)continue;
            if((value!=kOne && value!=-kOne) || found)return false;
            found=1u;axis[row]=col;sign[row]=value==kOne?1:-1;
        }
        if(!found || (used&(1u<<axis[row])))return false;
        used=static_cast<uint8_t>(used|(1u<<axis[row]));
    }
    if(transform.m[12]!=0 || transform.m[13]!=0 || transform.m[14]!=0 ||
       transform.m[15]!=kOne)return false;
    const int32_t translation[3]={transform.m[3],transform.m[7],transform.m[11]};
    for(uint16_t i=0;i<count;++i) {
        const int32_t source[3]={input[i].x,input[i].y,input[i].z};
        int32_t destination[3]={0,0,0};
        bool exact=true;
        for(uint8_t row=0;row<3u;++row) {
            const int32_t value=source[axis[row]];
            if(sign[row]<0 && value==INT32_MIN) { exact=false;break; }
            const int64_t signed_value=static_cast<int64_t>(sign[row])*value;
            const int64_t result=signed_value+translation[row];
            if(result<INT32_MIN || result>INT32_MAX) { exact=false;break; }
            destination[row]=static_cast<int32_t>(result);
        }
        if(!exact) {
            const sat_vec4_t transformed=saturn::core::math3d::mat4_transform_vec4(
                transform.m,input[i].x,input[i].y,input[i].z,SAT_FX16_ONE);
            output[i]={transformed.x,transformed.y,transformed.z};
        } else {
            output[i]={destination[0],destination[1],destination[2]};
        }
    }
    return true;
}

/* One unsigned painter key: pass ascending in the high 8 bits, then camera
 * depth far-to-near in the low 24, which is exactly the order
 * paint_order_grouped_buckets emits. Depth keeps 1/4096 of a world unit --
 * finer than the buckets resolve -- and stays clear of kPaintSkip; faces
 * beyond 4096 world units saturate and keep submission order. */
constexpr uint32_t kFaceDepthBits=24u;
constexpr uint32_t kFaceDepthMax=(1u<<kFaceDepthBits)-2u;
constexpr uint32_t kFacePassMax=SAT_SCENE3D_PASS_MAX;

uint32_t painter_key(int64_t depth_sum, uint16_t pass) {
    int64_t depth=depth_sum/4/16;
    if (depth<0) depth=0;
    if (depth>static_cast<int64_t>(kFaceDepthMax))
        depth=static_cast<int64_t>(kFaceDepthMax);
    return ((kFacePassMax-static_cast<uint32_t>(pass))<<kFaceDepthBits)|
           static_cast<uint32_t>(depth);
}

/* `corners` point at the face's four world-space vertices. They are copied
 * into the record only when the face needs the clipping fallback: a
 * projected-safe face never reads `world`, and every byte a record carries
 * is written (uncached, on the Slave) and copied again on merge. */
/* Only the instance-wide min-W/coordinate proof may select KnownSafe.
 * Specialize its kernel so the SH-2 does not carry fallback branches or
 * world-corner arguments through the common per-face admission path. */
void copy_face(sat_scene3d_face_t& dst,const sat_scene3d_face_t& src);

#if SAT_NATIVE_SCENE_COMMANDS
void native_write(sat_vdp1_native_command_t& c,const sat_quad2_t& q,
    const sat_scene3d_material_program_t* program,uint16_t rgb) {
    if(program) {
        const uint16_t* h=program->command;
        c.ctrl=h[0];c.pmod=h[2];c.colr=h[3];c.srca=h[4];c.size=h[5];
    } else {
        c.ctrl=4u;c.pmod=saturn::core::kVdp1PolygonPmod;c.colr=rgb;c.srca=0;c.size=0;
    }
    c.link=0;c.grda=0;
    c.xa=q.x[0];c.ya=q.y[0];c.xb=q.x[1];c.yb=q.y[1];
    c.xc=q.x[2];c.yc=q.y[2];c.xd=q.x[3];c.yd=q.y[3];
    asm volatile("" ::: "memory");
    c.pad=1u;
}
#endif

uint16_t cold_limit(const sat_scene3d_faces_t* scene) {
    return scene->cold_capacity?scene->cold_capacity:scene->capacity;
}
/* False when the face needs a cold record and none is left: the caller
 * then drops it and counts it as skipped. */
bool store_face(sat_scene3d_faces_t* scene,const sat_scene3d_face_t& face) {
    if(!scene->projected_entries) {
        if(&face!=&scene->entries[scene->count])
            copy_face(scene->entries[scene->count],face);
        return true;
    }
    const bool cold=!face.program_valid &&
        !(face.projected_safe && !face.gouraud_valid &&
          face.material.kind==SAT_SCENE3D_RGB && face.material.sprite_flags==0u);
    if(cold && scene->cold_count>=cold_limit(scene)) {++scene->skipped_faces;return false;}
    auto& hot=append_projected(scene);
    hot.cached_projected=face.cached_projected;
    hot.reserved=0;
    if(face.program_valid) {
        hot.kind=SAT_SCENE3D_PROJECTED_PROGRAM;hot.program=face.program;
    } else if(!cold) {
        hot.kind=SAT_SCENE3D_PROJECTED_RGB;hot.rgb555=face.material.rgb555;
    } else {
        auto& cold=scene->entries[scene->cold_count++];
        copy_face(cold,face);
        hot.kind=SAT_SCENE3D_PROJECTED_COLD;hot.cold=&cold;
    }
#if SAT_NATIVE_SCENE_COMMANDS
    if(scene->native_commands && hot.kind!=SAT_SCENE3D_PROJECTED_COLD) {
        native_write(scene->native_commands[scene->count+scene->projected_gap],face.projected,
            face.program_valid?face.program:nullptr,face.program_valid?0u:face.material.rgb555);
        hot.reserved=1u;
        return true;
    }
#endif
    for(uint8_t c=0;c<4u;++c)
        hot.xy[c]=command_pair(static_cast<uint16_t>(face.projected.x[c]),
            static_cast<uint16_t>(face.projected.y[c]));
    return true;
}

template<bool KnownSafe=false>
sat_result_t append(sat_scene3d_faces_t* scene,
                    const sat_vec3_t* const corners[4],
                    const sat_projected_vertex_t* projected,
                    const uint16_t indices[4],
                    const sat_scene3d_material_t& material, uint16_t pass) {
    bool visible=false;
    int64_t sum=0;
    for (uint8_t c=0;c<4u;++c) {
        const sat_fx16_t depth=projected[indices[c]].w;
        sum+=depth;
        if constexpr (!KnownSafe) {
            if (depth>0) visible=true;
        }
    }
    if constexpr (!KnownSafe) {
        if (!visible) {
            ++scene->culled_faces;
            return SAT_OK;
        }
    }
    if (!remaining(scene)) return SAT_ERR_CAPACITY;
    sat_scene3d_face_t temporary;
    sat_scene3d_face_t& item=scene->projected_entries?temporary:scene->entries[scene->count];
    for (uint8_t c=0;c<4u;++c) {
        item.projected.x[c]=projected[indices[c]].x;
        item.projected.y[c]=projected[indices[c]].y;
    }
    item.material=material;
    item.cached_projected=0u;
    item.program_valid=0u;
    item.gouraud_valid=material.vertex_gouraud ? 1u : 0u;
    if (item.gouraud_valid) {
        for (uint8_t c=0;c<4u;++c)
            item.gouraud[c]=material.vertex_gouraud[indices[c]];
        item.material.vertex_gouraud=nullptr;
    }
    if constexpr (KnownSafe) {
        item.projected_safe=1u;
    } else {
        item.projected_safe=safe_projection(*scene,projected,indices,
            material.kind==SAT_SCENE3D_RGB)?1u:0u;
        if (!item.projected_safe) {
            for (uint8_t c=0;c<4u;++c) item.world.v[c]=*corners[c];
            ++scene->clipped_faces;
        }
    }
    if(!store_face(scene,item))return SAT_OK;
    scene->keys[scene->count]=painter_key(sum,pass);
    ++scene->count;
    return SAT_OK;
}

/* painter_key for four positive depths, without 64-bit arithmetic. Any
 * depth >= 2^30 already puts the sum above kFaceDepthMax*64 = 2^30-128;
 * otherwise the sum is below 2^32 and its floor quotient is a logical shift. */
uint32_t painter_key_positive(uint32_t w0,uint32_t w1,uint32_t w2,uint32_t w3,uint16_t pass) {
    uint32_t depth=kFaceDepthMax;
    if(((w0|w1|w2|w3)>>30)==0u) {
        const uint32_t quotient=(w0+w1+w2+w3)>>6;
        if(quotient<depth) depth=quotient;
    }
    return ((kFacePassMax-static_cast<uint32_t>(pass))<<kFaceDepthBits)|depth;
}

/* The screen-culled fast path into projected entries, as the loop in
 * submit_instance with append_program_body, but with the queue's count, gap,
 * entries, keys and order in locals: a store through order may alias
 * scene->count, so the inline version reloads them and stores the count
 * after every face (Work RAM is written through). Same entries, keys, order
 * and count; the count is stored once. Returns the culled faces. With
 * Offsets, `indices` holds byte offsets into `projected` (the instance's
 * projected_offsets) instead of vertex indices. With Tables, face f takes
 * the Gouraud table `gouraud_first + f` and `face_gouraud` is not read. */
template<bool Offsets,bool Tables=false>
[[gnu::noinline]] uint16_t append_screen_culled(sat_scene3d_faces_t* scene,
    const sat_projected_vertex_t* projected,const uint16_t* indices,uint16_t face_count,
    const uint8_t* double_sided,const sat_scene3d_material_program_t* programs,
    const uint16_t* face_materials,const uint16_t* face_gouraud,uint16_t pass,uint16_t gouraud_first=0u) {
    uint16_t count=scene->count;
    const uint16_t gap=scene->projected_gap;
    sat_scene3d_projected_face_t* const entries=scene->projected_entries;
    uint16_t* const order=scene->projected_indices;
    uint32_t* const keys=scene->keys;
    uint16_t culled=0u;
    for(uint16_t f=0;f<face_count;++f) {
        const uint16_t* idx=&indices[static_cast<uint32_t>(f)*4u];
        const auto corner=[projected,idx](unsigned i) -> const sat_projected_vertex_t& {
            if constexpr(Offsets)
                return *reinterpret_cast<const sat_projected_vertex_t*>(
                    reinterpret_cast<const uint8_t*>(projected)+idx[i]);
            else return projected[idx[i]];
        };
        const sat_projected_vertex_t& a=corner(0u);
        const sat_projected_vertex_t& b=corner(1u);
        const sat_projected_vertex_t& c=corner(2u);
        const sat_projected_vertex_t& d=corner(3u);
        if((!double_sided || !double_sided[f]) &&
           saturn::core::render3d::corner_area2(a.x,a.y,b.x,b.y,c.x,c.y,d.x,d.y)<=0) {
            ++culled;
            continue;
        }
        const uint16_t physical=static_cast<uint16_t>(count+gap);
        if(order)order[count]=physical;
        sat_scene3d_projected_face_t& item=entries[physical];
        item.xy[0]=load_pair(&a.x);item.xy[1]=load_pair(&b.x);
        item.xy[2]=load_pair(&c.x);item.xy[3]=load_pair(&d.x);
        item.program=&programs[face_materials[f]];
        if constexpr(Tables)
            store_kind(item,SAT_SCENE3D_PROJECTED_PROGRAM,0u,static_cast<uint16_t>(gouraud_first+f));
        else store_kind(item,SAT_SCENE3D_PROJECTED_PROGRAM,0u,face_gouraud?face_gouraud[f]:0u);
        keys[count]=painter_key_positive(static_cast<uint32_t>(a.w),static_cast<uint32_t>(b.w),
            static_cast<uint32_t>(c.w),static_cast<uint32_t>(d.w),pass);
        ++count;
    }
    scene->count=count;
    return culled;
}

/* append_screen_culled<true> for an instance with a double-sided table,
 * unshaded or with consecutive Gouraud tables from `gouraud_first`, through
 * the screen_cull routine (assembly on the SH-2): the same entries, keys,
 * order and count. The order table holds consecutive physical slots, so it
 * is filled here, after the faces. */
uint16_t append_screen_culled_job(sat_scene3d_faces_t* scene,
    const sat_projected_vertex_t* projected,const uint16_t* offsets,uint16_t face_count,
    const uint8_t* double_sided,const sat_scene3d_material_program_t* programs,
    const uint16_t* face_materials,uint16_t pass,uint16_t gouraud_first) {
    const uint16_t count=scene->count;
    const uint16_t first=static_cast<uint16_t>(count+scene->projected_gap);
    const saturn::scene3d::screen_cull::Job job={offsets,projected,double_sided,face_materials,face_count,
        &scene->projected_entries[first],&scene->keys[count],programs,
        (kFacePassMax-static_cast<uint32_t>(pass))<<kFaceDepthBits,gouraud_first};
    const uint32_t kept=saturn::scene3d::screen_cull::run(job);
    if(uint16_t* order=scene->projected_indices) {
        /* Two slots per store once the address is a whole word. */
        order+=count;
        uint32_t left=kept;
        uint16_t slot=first;
        if(left && (reinterpret_cast<uintptr_t>(order)&2u)) {*order++=slot++;--left;}
        for(;left>=2u;left-=2u,order+=2,slot=static_cast<uint16_t>(slot+2u))
            *reinterpret_cast<aligned_pair_t*>(order)=command_pair(slot,static_cast<uint16_t>(slot+1u));
        if(left)*order=slot;
    }
    scene->count=static_cast<uint16_t>(count+kept);
    return static_cast<uint16_t>(face_count-kept);
}
static_assert(saturn::scene3d::screen_cull::kDepthMax==kFaceDepthMax,"one painter depth range");

/* The caller proved positive depths, coordinate bounds and capacity for the
 * entire instance. Only opaque/unshaded compiled entries select this path. */
[[gnu::always_inline]] inline void append_program_body(sat_scene3d_faces_t* scene,
    const sat_projected_vertex_t* projected,const uint16_t indices[4],
    const sat_scene3d_material_program_t* program,uint16_t pass,uint16_t grda=0u) {
    if(scene->projected_entries) {
        auto& item=append_projected(scene);
        uint32_t w[4];
#if SAT_NATIVE_SCENE_COMMANDS
        if(scene->native_commands) {
            auto& cmd=scene->native_commands[scene->count+scene->projected_gap];
            const uint16_t* h=program->command;
            const uint16_t pmod=grda?saturn::core::compose_gouraud_pmod(h[2]):h[2];
            cmd.ctrl=h[0];cmd.link=0;cmd.pmod=pmod;cmd.colr=h[3];cmd.srca=h[4];cmd.size=h[5];
            const auto& a=projected[indices[0]];const auto& b=projected[indices[1]];
            const auto& c=projected[indices[2]];const auto& d=projected[indices[3]];
            cmd.xa=a.x;cmd.ya=a.y;cmd.xb=b.x;cmd.yb=b.y;
            cmd.xc=c.x;cmd.yc=c.y;cmd.xd=d.x;cmd.yd=d.y;
            cmd.grda=grda;asm volatile("" ::: "memory");cmd.pad=1u;
            item.kind=SAT_SCENE3D_PROJECTED_PROGRAM;item.program=program;
            item.cached_projected=0;item.reserved=1u;
            scene->keys[scene->count]=painter_key_positive(
                static_cast<uint32_t>(a.w),static_cast<uint32_t>(b.w),
                static_cast<uint32_t>(c.w),static_cast<uint32_t>(d.w),pass);
            ++scene->count;
            return;
        }
#endif
        for(uint8_t c=0;c<4u;++c) {
            const auto& vertex=projected[indices[c]];
            item.xy[c]=load_pair(&vertex.x);
            w[c]=static_cast<uint32_t>(vertex.w);
        }
        item.program=program;
        store_kind(item,SAT_SCENE3D_PROJECTED_PROGRAM,0u,grda);
        scene->keys[scene->count]=painter_key_positive(w[0],w[1],w[2],w[3],pass);++scene->count;
        return;
    }
    sat_scene3d_face_t& item=scene->entries[scene->count];
    int64_t sum=0;
    for (uint8_t c=0;c<4u;++c) {
        const auto& vertex=projected[indices[c]];
        item.projected.x[c]=vertex.x;item.projected.y[c]=vertex.y;sum+=vertex.w;
    }
    item.program=program;item.program_valid=1u;
    item.projected_safe=1u;item.cached_projected=0u;item.gouraud_valid=0u;
    scene->keys[scene->count]=painter_key(sum,pass);++scene->count;
}

void append_program(sat_scene3d_faces_t* scene,const sat_projected_vertex_t* projected,
    const uint16_t indices[4],const sat_scene3d_material_program_t* program,uint16_t pass,
    uint16_t grda) {
    append_program_body(scene,projected,indices,program,pass,grda);
}

/* Copies the fields a queued face actually carries: `gouraud` only when
 * valid and `world` only for the clipping fallback, about half of the
 * record for an ordinary projected-safe face. */
void copy_face(sat_scene3d_face_t& dst, const sat_scene3d_face_t& src) {
    dst.projected=src.projected;
    dst.program_valid=src.program_valid;
    if (src.program_valid) dst.program=src.program;
    else dst.material=src.material;
    dst.projected_safe=src.projected_safe;
    dst.gouraud_valid=src.gouraud_valid;
    dst.cached_projected=src.cached_projected;
    if (src.gouraud_valid)
        for (uint8_t c=0;c<4u;++c) dst.gouraud[c]=src.gouraud[c];
    if (!src.projected_safe) dst.world=src.world;
}

template<bool HasPrograms>
sat_result_t emit(const sat_scene3d_faces_t& scene,
                  const sat_scene3d_face_t& face) {
    if constexpr (HasPrograms) {
        if (face.program_valid)
            return saturn::internal::draw_projected_program(face.projected,*face.program);
    }
    /* Projected cache items use these SAME RGB/indexed emission paths as
     * world faces; projected_safe forbids any world-space fallback. */
    if (face.material.kind==SAT_SCENE3D_RGB && face.projected_safe) {
        if (face.gouraud_valid)
            return sat_draw_quad2_polygon_gouraud_effects(
                &face.projected,face.material.rgb555,face.gouraud,face.material.sprite_flags);
        return sat_draw_quad2_polygon_effects(
            &face.projected,face.material.rgb555,face.material.sprite_flags);
    }
    if (face.projected_safe) {
        const sat_vdp1_texture_t* texture = face.material.kind==SAT_SCENE3D_INDEXED_TILED
            ? face.material.tiled->full : face.material.texture;
        if (!face.gouraud_valid &&
            face.material.color_calc_slot==SAT_INDEXED_SOLID_OPAQUE)
            return saturn::internal::draw_projected_sprite(
                face.projected, *texture, face.material.sprite_flags);
        sat_distorted_sprite_cmd_t cmd={};
        cmd.flags=face.material.sprite_flags;
        cmd.texture=texture;
        for (uint8_t i=0u;i<4u;++i) {
            cmd.x[i]=face.projected.x[i];
            cmd.y[i]=face.projected.y[i];
        }
        if(face.gouraud_valid)return sat_draw_sprite_distorted_gouraud(&cmd,face.gouraud);
        return face.material.color_calc_slot==SAT_INDEXED_SOLID_OPAQUE
            ? sat_draw_sprite_distorted(&cmd)
            : sat_draw_sprite_distorted_color_calc(
                &cmd,face.material.color_calc_slot);
    }
    sat_indexed_solid_render3d_t p={};
    p.view_proj=&scene.view_proj;
    p.eye=scene.eye;
    p.forward=scene.forward;
    p.near_depth=scene.near_depth;
    p.width=scene.width;p.height=scene.height;
    p.color_calc_slot=face.material.color_calc_slot;
    p.sprite_flags=face.material.sprite_flags;
    /* A clipped Gouraud face keeps its shading: each piece corner gets the
     * table value interpolated at its position. */
    if (face.material.kind==SAT_SCENE3D_RGB)
        return face.gouraud_valid
            ? sat_draw_polygon_quad3_gouraud_effects(
                &face.world,&p,face.material.rgb555,face.gouraud,face.material.sprite_flags)
            : sat_draw_polygon_quad3_effects(
                &face.world,&p,face.material.rgb555,face.material.sprite_flags);
    if (face.material.kind==SAT_SCENE3D_INDEXED_TILED)
        return sat_draw_indexed_tiled_quad3(
            &face.world,&p,face.material.tiled,nullptr);
    if (face.material.kind==SAT_SCENE3D_INDEXED_SOLID)
        return sat_draw_indexed_solid_quad3(
            &face.world,&p,face.material.texture);
    /* Textured UVs cannot be arbitrarily clipped on VDP1. A face the sprite
     * path cannot draw whole falls back to its solid colour, clipped, when
     * the material names one, instead of leaving a hole at the camera. */
    return saturn::graphics::scene3d::draw_textured_quad_or_solid(
        face.world,p,face.material.texture,face.gouraud_valid?face.gouraud:nullptr,
        face.material.rgb555);
}
template<bool HasPrograms>
sat_result_t emit_ordered(sat_scene3d_faces_t* scene,uint32_t ordered) {
    for (uint32_t i=0;i<ordered;++i) {
        const auto& face=scene->entries[scene->order[i]];
        if (!face.projected_safe) ++scene->fallback_faces;
        const sat_result_t emitted=emit<HasPrograms>(*scene,face);
        if (emitted==SAT_ERR_UNSUPPORTED) {
            ++scene->skipped_faces;
            continue;
        }
        if (emitted!=SAT_OK) return emitted;
        if (face.cached_projected) ++scene->emitted_cached;
        else ++scene->emitted_faces;
    }
    return SAT_OK;
}

/* Emits the run of program faces starting at order[*i], exactly as one
 * draw_projected_program call per face would: same command words, same
 * counters, and on an error the faces before the failing one stay emitted.
 * The flush already proved every program and texture valid, so only the
 * capacity check remains per face. */
template<bool Indirect>
sat_result_t emit_program_run(sat_scene3d_faces_t* scene,uint32_t* i,uint32_t ordered) {
    SAT_TRY(saturn::core::require_initialized());
    uint32_t available;
    auto* const base=saturn::hal::vdp1::projected_program_slots(&available);
    if(!base)return SAT_ERR_NOT_INITIALIZED;
    uint32_t* out=reinterpret_cast<uint32_t*>(base);
    uint32_t n=0u,cached=0u;
    sat_result_t st=SAT_OK;
    const uint16_t* const order=scene->order;
    const sat_scene3d_projected_face_t* const entries=scene->projected_entries;
    uint32_t k=*i;
    /* program_run writes the run; what stopped it is read off the queue. */
    const uint16_t* const indices=Indirect?scene->projected_indices:nullptr;
    if(available) {
        saturn::scene3d::program_run::Job job{order+k,indices,entries,out,
            ordered-k<available?ordered-k:available,0u};
        n=saturn::scene3d::program_run::run(job);
        cached=job.cached;
        k+=n;
    }
    if(n==available && k<ordered &&
       entries[indices?indices[order[k]]:order[k]].kind==SAT_SCENE3D_PROJECTED_PROGRAM)
        st=SAT_ERR_CAPACITY;
    saturn::hal::vdp1::commit_projected_programs(n);
    scene->emitted_cached=static_cast<uint16_t>(scene->emitted_cached+cached);
    scene->emitted_faces=static_cast<uint16_t>(scene->emitted_faces+(n-cached));
    *i=k;
    return st;
}

template<bool Indirect>
sat_result_t emit_projected_ordered(sat_scene3d_faces_t* scene,uint32_t ordered) {
    for(uint32_t i=0;i<ordered;++i) {
        const uint16_t logical=scene->order[i];
        const auto& hot=scene->projected_entries[Indirect?scene->projected_indices[logical]:logical];
        sat_result_t st;
#if SAT_NATIVE_SCENE_COMMANDS
        if(scene->native_batch && hot.reserved==1u) {
            const uint16_t physical=Indirect?scene->projected_indices[logical]:logical;
            st=sat_vdp1_command_batch_link(scene->native_batch,
                static_cast<uint16_t>(scene->native_batch->checkpoint.used+physical));
            if(st!=SAT_OK)return st;
            if(hot.cached_projected)++scene->emitted_cached;
            else ++scene->emitted_faces;
            continue;
        }
        sat_vdp1_command_stats_t before{};
        if(scene->native_batch)SAT_TRY(sat_vdp1_command_stats(&before));
#endif
        if(hot.kind==SAT_SCENE3D_PROJECTED_PROGRAM
#if SAT_NATIVE_SCENE_COMMANDS
           && !scene->native_batch
#endif
           ) {
            SAT_TRY(emit_program_run<Indirect>(scene,&i,ordered));
            --i; /* the loop increment resumes at the first non-program face */
            continue;
        }
        else if(hot.kind==SAT_SCENE3D_PROJECTED_PROGRAM)
            st=saturn::internal::draw_projected_program(quad_of_pairs(hot.xy),*hot.program);
        else if(hot.kind==SAT_SCENE3D_PROJECTED_RGB) {
            const sat_quad2_t quad=quad_of_pairs(hot.xy);
            st=sat_draw_quad2_polygon(&quad,hot.rgb555);
        }
        else {
            if(!hot.cold->projected_safe)++scene->fallback_faces;
            st=emit<true>(*scene,*hot.cold);
        }
        if(st==SAT_ERR_UNSUPPORTED) {++scene->skipped_faces;continue;}
        if(st!=SAT_OK)return st;
#if SAT_NATIVE_SCENE_COMMANDS
        if(scene->native_batch) {
            sat_vdp1_command_stats_t after{};
            SAT_TRY(sat_vdp1_command_stats(&after));
            for(uint16_t id=before.used;id<after.used;++id)
                SAT_TRY(sat_vdp1_command_batch_link(scene->native_batch,id));
        }
#endif
        if(hot.cached_projected)++scene->emitted_cached;
        else ++scene->emitted_faces;
    }
    return SAT_OK;
}
/* Validity and the guaranteed command count in one pass: the queue is
 * 24 bytes a face, and each pass over it is cache misses. */
template<bool Indirect>
bool projected_census(const sat_scene3d_faces_t* scene,uint32_t* commands) {
    uint32_t count=0u;
    bool all=true;
    for(uint16_t i=0;i<scene->count;++i) {
        const auto& hot=scene->projected_entries[Indirect?scene->projected_indices[i]:i];
        bool valid;
        if(hot.kind==SAT_SCENE3D_PROJECTED_COLD) {
            valid=hot.cold && valid_material(hot.cold->material);
            if(hot.cold && hot.cold->projected_safe)++count;
        } else {
            valid=hot.kind==SAT_SCENE3D_PROJECTED_RGB ||
                (hot.kind==SAT_SCENE3D_PROJECTED_PROGRAM && hot.program &&
                 hot.program->texture && hot.program->texture->valid);
            ++count;
        }
        all=all && valid;
    }
    if(commands)*commands=count;
    return all;
}
template<bool Indirect>
bool valid_projected_queue(const sat_scene3d_faces_t* scene) {
    return projected_census<Indirect>(scene,nullptr);
}
} // namespace

extern "C" sat_result_t sat_scene3d_faces_use_projected_storage(
    sat_scene3d_faces_t* scene,sat_scene3d_projected_face_t* storage,uint16_t capacity) {
    if(!scene || !scene->entries || !scene->capacity || scene->active || scene->reserved_batch || scene->count ||
        (storage && capacity<scene->capacity))
        return SAT_ERR_INVALID_ARG;
    scene->projected_entries=storage;scene->cold_count=0;
    scene->projected_indices=nullptr;scene->projected_gap=0;
    return SAT_OK;
}

extern "C" sat_result_t sat_scene3d_faces_use_projected_indices(
    sat_scene3d_faces_t* scene,uint16_t* indices,uint16_t capacity) {
    if(!scene || scene->active || scene->count || scene->reserved_batch ||
       (indices && (!scene->projected_entries || capacity<scene->capacity)))return SAT_ERR_INVALID_ARG;
    scene->projected_indices=indices;
    return SAT_OK;
}

extern "C" sat_result_t sat_scene3d_faces_get(
    const sat_scene3d_faces_t* scene,uint16_t index,sat_scene3d_face_t* out) {
    if(!scene || !out || index>=scene->count)return SAT_ERR_INVALID_ARG;
    if(!scene->projected_entries) {copy_face(*out,scene->entries[index]);return SAT_OK;}
    const auto& hot=projected_at(scene,index);
    if(hot.kind>SAT_SCENE3D_PROJECTED_COLD)return SAT_ERR_INVALID_ARG;
    if(hot.kind==SAT_SCENE3D_PROJECTED_COLD) {copy_face(*out,*hot.cold);return SAT_OK;}
    if(scene->native_commands && hot.reserved==1u) {
        const auto& c=scene->native_commands[scene->projected_indices?scene->projected_indices[index]:index];
        out->projected={{c.xa,c.xb,c.xc,c.xd},{c.ya,c.yb,c.yc,c.yd}};
    } else out->projected=quad_of_pairs(hot.xy);
    out->projected_safe=1;out->gouraud_valid=0;
    out->cached_projected=hot.cached_projected;
    out->program_valid=hot.kind==SAT_SCENE3D_PROJECTED_PROGRAM;
    if(out->program_valid)out->program=hot.program;
    else {
        out->material={};out->material.kind=SAT_SCENE3D_RGB;
        out->material.rgb555=hot.rgb555;out->material.color_calc_slot=SAT_INDEXED_SOLID_OPAQUE;
    }
    return SAT_OK;
}

extern "C" const sat_scene3d_face_t* sat_scene3d_faces_full(
    const sat_scene3d_faces_t* scene,uint16_t index) {
    if(!scene || index>=scene->count)return nullptr;
    if(!scene->projected_entries)return &scene->entries[index];
    const auto& hot=projected_at(scene,index);
    return hot.kind==SAT_SCENE3D_PROJECTED_COLD ? hot.cold : nullptr;
}

extern "C" sat_result_t sat_scene3d_faces_bind_native_commands(
    sat_scene3d_faces_t* scene,sat_vdp1_command_batch_t* batch) {
#if SAT_NATIVE_SCENE_COMMANDS
    if(!scene || !batch || !scene->active || scene->count || scene->reserved_batch ||
       !scene->projected_entries || !batch->active || !batch->commands ||
       batch->capacity<scene->capacity)return SAT_ERR_INVALID_ARG;
    scene->native_commands=batch->commands;scene->native_batch=batch;
    return SAT_OK;
#else
    (void)scene;(void)batch;return SAT_ERR_UNSUPPORTED;
#endif
}

extern "C" sat_result_t sat_scene3d_faces_init(
    sat_scene3d_faces_t* scene, sat_scene3d_face_t* storage,
    uint32_t* keys, uint16_t* order, uint16_t capacity) {
    if (!scene || !storage || !keys || !order || !capacity)
        return SAT_ERR_INVALID_ARG;
    *scene={};
    scene->entries=storage;scene->keys=keys;scene->order=order;
    scene->capacity=capacity;
    return SAT_OK;
}

extern "C" sat_result_t sat_scene3d_faces_bind_owner_validator(
    sat_scene3d_faces_t* scene,
    sat_scene3d_owner_validate_fn validate,void* context,
    sat_scene3d_owner_span_t* spans,uint16_t span_capacity) {
    if(!scene || scene->active)return SAT_ERR_INVALID_ARG;
    if(validate && (!spans || !span_capacity))return SAT_ERR_INVALID_ARG;
    scene->validate_owner=validate;
    scene->owner_context=validate?context:nullptr;
    scene->owner_spans=validate?spans:nullptr;
    scene->owner_span_capacity=validate?span_capacity:0u;
    scene->owner_span_count=0u;
    return SAT_OK;
}

extern "C" uint8_t sat_scene3d_faces_owner_span_available(
    const sat_scene3d_faces_t* scene) {
    return scene && scene->validate_owner &&
           scene->owner_span_count<scene->owner_span_capacity ? 1u : 0u;
}

extern "C" sat_result_t sat_scene3d_faces_mark_owner(
    sat_scene3d_faces_t* scene,uint16_t first,uint16_t count,
    uint16_t slot,uint16_t generation,const sat_vdp1_texture_t* native) {
    if(!scene || !scene->active || !scene->validate_owner || !native ||
       !count || static_cast<uint32_t>(first)+count>scene->count)
        return SAT_ERR_INVALID_ARG;
    if(scene->owner_span_count>=scene->owner_span_capacity)
        return SAT_ERR_CAPACITY;
    scene->owner_spans[scene->owner_span_count++]=
        sat_scene3d_owner_span_t{first,count,slot,generation,native};
    return SAT_OK;
}

extern "C" sat_result_t sat_scene3d_faces_begin(
    sat_scene3d_faces_t* scene, const sat_mat4_t* view_proj,
    const sat_vec3_t* eye, const sat_vec3_t* forward,
    sat_fx16_t near_depth, uint16_t width, uint16_t height) {
    if (!scene || !scene->entries || !scene->capacity || scene->active || scene->reserved_batch ||
        !view_proj || !eye || !forward || near_depth<=0 ||
        (!forward->x && !forward->y && !forward->z) ||
        width<2u || height<2u || width>2048u || height>2048u)
        return SAT_ERR_INVALID_ARG;
    scene->count=0;
    scene->native_commands=nullptr;scene->native_batch=nullptr;
    scene->cold_count=0;
    scene->projected_gap=0;
    scene->owner_span_count=0u;
    scene->culled_faces=scene->clipped_faces=scene->fallback_faces=0u;
    scene->emitted_faces=scene->emitted_cached=scene->skipped_faces=0u;
    scene->instance_profile={};
    scene->view_proj=*view_proj;
    scene->eye=*eye;scene->forward=*forward;
    scene->near_depth=near_depth;scene->width=width;scene->height=height;
    scene->center_x=static_cast<uint16_t>(width/2u);scene->center_y=static_cast<uint16_t>(height/2u);
    scene->part_of_screen=0u;
    scene->reach_x=static_cast<uint16_t>(saturn::core::render3d::offscreen_bound(width));
    scene->reach_y=static_cast<uint16_t>(saturn::core::render3d::offscreen_bound(height));
    scene->active=1u;
    return SAT_OK;
}

extern "C" sat_result_t sat_scene3d_faces_set_view(
    sat_scene3d_faces_t* scene,uint16_t center_x,uint16_t center_y,
    uint16_t screen_width,uint16_t screen_height) {
    if(!scene || !scene->active || scene->count || scene->reserved_batch)return SAT_ERR_INVALID_ARG;
    using namespace saturn::core::render3d;
    const int32_t range_x=kVdp1CommandMax-center_x,range_y=kVdp1CommandMax-center_y;
    if(offscreen_bound(scene->width)>range_x || offscreen_bound(scene->height)>range_y)
        return SAT_ERR_UNSUPPORTED;
    const int32_t wide=offscreen_bound(screen_width),tall=offscreen_bound(screen_height);
    scene->center_x=center_x;scene->center_y=center_y;
    scene->part_of_screen=1u;
    scene->reach_x=static_cast<uint16_t>(wide<range_x?wide:range_x);
    scene->reach_y=static_cast<uint16_t>(tall<range_y?tall:range_y);
    return SAT_OK;
}

extern "C" sat_result_t sat_scene3d_faces_begin_camera(
    sat_scene3d_faces_t* scene,const sat_camera3d_t* camera,
    sat_fx16_t near_depth,uint16_t width,uint16_t height) {
    if (!camera || (camera->eye.x==camera->target.x &&
                    camera->eye.y==camera->target.y &&
                    camera->eye.z==camera->target.z))
        return SAT_ERR_INVALID_ARG;
    const sat_vec3_t delta={
        static_cast<sat_fx16_t>(camera->target.x-camera->eye.x),
        static_cast<sat_fx16_t>(camera->target.y-camera->eye.y),
        static_cast<sat_fx16_t>(camera->target.z-camera->eye.z)};
    sat_vec3_t forward={};
    sat_vec3_normalize(&forward,&delta);
    return sat_scene3d_faces_begin(
        scene,&camera->view_proj,&camera->eye,
        &forward,near_depth,width,height);
}

extern "C" sat_result_t sat_scene3d_faces_quantise_depth(
    sat_scene3d_faces_t* scene,uint32_t multiplier,uint32_t max_depth) {
    if(!scene || !scene->keys || !scene->active || !multiplier || max_depth>kFaceDepthMax)
        return SAT_ERR_INVALID_ARG;
    saturn::core::render3d::paint_keys::quantise(saturn::core::render3d::paint_keys::Quantise{
        scene->keys,scene->count,(1u<<kFaceDepthBits)-1u,multiplier,max_depth});
    return SAT_OK;
}

extern "C" sat_result_t sat_scene3d_faces_depth(
    const sat_scene3d_faces_t* scene,const sat_vec3_t* world,
    sat_fx16_t* out_depth) {
    if (!scene || !scene->active || !world || !out_depth)
        return SAT_ERR_INVALID_ARG;
    const int64_t depth=(
        (static_cast<int64_t>(world->x)-scene->eye.x)*scene->forward.x+
        (static_cast<int64_t>(world->y)-scene->eye.y)*scene->forward.y+
        (static_cast<int64_t>(world->z)-scene->eye.z)*scene->forward.z
    ) / SAT_FX16_ONE;
    *out_depth=depth>INT32_MAX?INT32_MAX:
               (depth<INT32_MIN?INT32_MIN:static_cast<sat_fx16_t>(depth));
    return SAT_OK;
}

extern "C" sat_result_t sat_scene3d_faces_submit_quad(
    sat_scene3d_faces_t* scene, const sat_quad3_t* world,
    const sat_scene3d_material_t* material, uint16_t pass) {
    if (!scene || !scene->active || !world || !material ||
        pass>SAT_SCENE3D_PASS_MAX || !valid_material(*material))
        return SAT_ERR_INVALID_ARG;
    if (!remaining(scene)) return SAT_ERR_CAPACITY;
    sat_projected_vertex_t screen[4]={};
    const sat_result_t st=project_points(*scene,world->v,4u,screen);
    if (st!=SAT_OK) return st;
    const uint16_t indices[4]={0u,1u,2u,3u};
    const sat_vec3_t* const corners[4]={
        &world->v[0],&world->v[1],&world->v[2],&world->v[3]};
    return append(scene,corners,screen,indices,*material,pass);
}

namespace {

/* One side of a straddling piece, as the near clipper's fan re-paired into
 * quads (a clipped convex polygon's fan quads are convex and planar), so a
 * cut costs a quad and at most one triangle rather than up to four
 * triangles. Returns false when out would exceed its capacity. */
bool clip_side(const sat_quad3_t& piece,const sat_plane3_t& plane,bool front,
               sat_quad3_t* out,uint8_t& count) {
    const sat_vec3_t dir=front ? plane.normal : sat_vec3_t{
        -plane.normal.x,-plane.normal.y,-plane.normal.z};
    sat_quad3_t fan[4];
    uint8_t fan_count=0u;
    if (saturn::core::render3d::clip_world_quad_near(
            &piece,&plane.point,&dir,1,fan,&fan_count)!=SAT_OK)
        return false;
    for (uint8_t i=0u;i<fan_count;i=static_cast<uint8_t>(i+2u)) {
        if (count>=SAT_SCENE3D_SPLIT_PIECES_MAX) return false;
        sat_quad3_t& q=out[count++];
        q=fan[i];
        if (i+1u<fan_count) q.v[3]=fan[i+1u].v[2];
    }
    return true;
}

} // namespace

extern "C" sat_result_t sat_scene3d_faces_submit_quad_split(
    sat_scene3d_faces_t* scene, const sat_quad3_t* world,
    const sat_scene3d_material_t* material, uint16_t pass,
    const sat_plane3_t* planes, uint8_t plane_count) {
    if (!scene || !scene->active || !world || !material ||
        pass>SAT_SCENE3D_PASS_MAX || !valid_material(*material) ||
        plane_count>SAT_SCENE3D_SPLIT_PLANES_MAX || (plane_count && !planes))
        return SAT_ERR_INVALID_ARG;
    for (uint8_t p=0u;p<plane_count;++p) {
        const sat_vec3_t& n=planes[p].normal;
        if (!n.x && !n.y && !n.z) return SAT_ERR_INVALID_ARG;
    }
    if (material->kind==SAT_SCENE3D_INDEXED_TEXTURED ||
        material->kind==SAT_SCENE3D_INDEXED_TILED ||
        material->vertex_gouraud!=nullptr)
        return SAT_ERR_UNSUPPORTED;

    sat_quad3_t pieces[2][SAT_SCENE3D_SPLIT_PIECES_MAX];
    uint8_t counts[2]={1u,0u};
    uint8_t cur=0u;
    pieces[0][0]=*world;
    for (uint8_t p=0u;p<plane_count;++p) {
        const uint8_t next=static_cast<uint8_t>(cur^1u);
        counts[next]=0u;
        for (uint8_t i=0u;i<counts[cur];++i) {
            const sat_quad3_t& piece=pieces[cur][i];
            bool any_front=false,any_back=false;
            for (uint8_t v=0u;v<4u;++v) {
                const int64_t d=saturn::core::render3d::world_view_depth(
                    piece.v[v],planes[p].point,planes[p].normal);
                any_front=any_front || d>0;
                any_back=any_back || d<0;
            }
            if (!(any_front && any_back)) {
                if (counts[next]>=SAT_SCENE3D_SPLIT_PIECES_MAX)
                    return SAT_ERR_CAPACITY;
                pieces[next][counts[next]++]=piece;
                continue;
            }
            if (!clip_side(piece,planes[p],true,pieces[next],counts[next]) ||
                !clip_side(piece,planes[p],false,pieces[next],counts[next]))
                return SAT_ERR_CAPACITY;
        }
        cur=next;
    }
    if (counts[cur]>remaining(scene)) return SAT_ERR_CAPACITY;
    const uint16_t previous_count=scene->count;
    const uint16_t previous_cold=scene->cold_count;
    const uint16_t previous_culled=scene->culled_faces;
    const uint16_t previous_clipped=scene->clipped_faces;
    for (uint8_t i=0u;i<counts[cur];++i) {
        const sat_result_t st=sat_scene3d_faces_submit_quad(
            scene,&pieces[cur][i],material,pass);
        if (st!=SAT_OK) {
            scene->count=previous_count;
            scene->cold_count=previous_cold;
            scene->culled_faces=previous_culled;
            scene->clipped_faces=previous_clipped;
            return st;
        }
    }
    return SAT_OK;
}

extern "C" sat_result_t sat_scene3d_faces_submit_projected_material(
    sat_scene3d_faces_t* scene, const sat_quad2_t* projected,
    sat_fx16_t camera_depth, const sat_scene3d_material_t* material,
    uint16_t pass) {
    if (!scene || !scene->active || !projected || !material ||
        camera_depth < 0 || pass > SAT_SCENE3D_PASS_MAX ||
        material->vertex_gouraud != nullptr || !valid_material(*material))
        return SAT_ERR_INVALID_ARG;
    if (!remaining(scene)) return SAT_ERR_CAPACITY;
    sat_scene3d_face_t temporary;
    sat_scene3d_face_t& item=scene->projected_entries?temporary:scene->entries[scene->count];
    item.projected=*projected;
    item.material=*material;
    /* A cached projected tile never needs fallback/UV clipping. Bake its
     * full preuploaded texture directly into the copied material descriptor,
     * so the caller's tiled object can expire immediately after submission.
     * Only the actual texture and its VRAM backing must live until flush. */
    if (material->kind==SAT_SCENE3D_INDEXED_TILED) {
        item.material.kind=SAT_SCENE3D_INDEXED_TEXTURED;
        item.material.texture=material->tiled->full;
        item.material.tiled=nullptr;
    }
    item.projected_safe=1u;
    item.cached_projected=1u;
    item.program_valid=0u;
    item.gouraud_valid=0u;
    if(!store_face(scene,item))return SAT_OK;
    scene->keys[scene->count]=painter_key(
        static_cast<int64_t>(camera_depth)*4,pass);
    ++scene->count;
    return SAT_OK;
}

extern "C" sat_result_t sat_scene3d_faces_submit_projected_rgb(
    sat_scene3d_faces_t* scene, const sat_quad2_t* projected,
    sat_fx16_t camera_depth, uint16_t color, uint16_t pass) {
    const sat_scene3d_material_t material={
        SAT_SCENE3D_RGB,color,nullptr,nullptr,SAT_INDEXED_SOLID_OPAQUE,nullptr,0u};
    return sat_scene3d_faces_submit_projected_material(
        scene,projected,camera_depth,&material,pass);
}

extern "C" sat_result_t sat_scene3d_faces_submit_box(
    sat_scene3d_faces_t* scene, const sat_indexed_box3_t* box,
    uint8_t color_calc_slot, uint16_t pass) {
    if (!scene || !scene->active || pass>SAT_SCENE3D_PASS_MAX)
        return SAT_ERR_INVALID_ARG;
    sat_quad3_t faces[3]={};
    const sat_vdp1_texture_t* textures[3]={};
    uint8_t count=0u;
    const sat_result_t st=sat_indexed_box3_faces(
        box,&scene->eye,faces,textures,&count);
    if (st!=SAT_OK) return st;
    if (count>remaining(scene)) return SAT_ERR_CAPACITY;
    for (uint8_t i=0u;i<count;++i) {
        sat_scene3d_material_t material={};
        material.kind=SAT_SCENE3D_INDEXED_SOLID;
        material.texture=textures[i];
        material.color_calc_slot=color_calc_slot;
        if (!valid_material(material)) return SAT_ERR_INVALID_ARG;
    }
    /* A compound box is ONE queue operation. Individual faces may project
     * successfully before a later projection returns an error; revert only
     * this box's queue/culling statistics, preserving older scene entries.
     * No VDP1 commands have been emitted at this stage. */
    const uint16_t previous_count=scene->count;
    const uint16_t previous_cold=scene->cold_count;
    const uint16_t previous_culled=scene->culled_faces;
    const uint16_t previous_clipped=scene->clipped_faces;
    for (uint8_t i=0u;i<count;++i) {
        sat_scene3d_material_t material={};
        material.kind=SAT_SCENE3D_INDEXED_SOLID;
        material.texture=textures[i];
        material.color_calc_slot=color_calc_slot;
        const sat_result_t submitted=sat_scene3d_faces_submit_quad(
            scene,&faces[i],&material,pass);
        if (submitted!=SAT_OK) {
            scene->count=previous_count;
            scene->cold_count=previous_cold;
            scene->culled_faces=previous_culled;
            scene->clipped_faces=previous_clipped;
            return submitted;
        }
    }
    return SAT_OK;
}

extern "C" sat_result_t sat_scene3d_faces_submit_tiled_quad(
    sat_scene3d_faces_t* scene, const sat_quad3_t* world,
    const sat_indexed_tiled_quad3_t* regions,
    uint8_t color_calc_slot, uint16_t pass) {
    sat_scene3d_material_t material={};
    material.kind=SAT_SCENE3D_INDEXED_TILED;
    material.tiled=regions;
    material.color_calc_slot=color_calc_slot;
    return sat_scene3d_faces_submit_quad(scene,world,&material,pass);
}

extern "C" sat_result_t sat_scene3d_material_programs_init(
    sat_scene3d_material_programs_t* out,const sat_scene3d_material_t* materials,
    uint16_t count,sat_scene3d_material_program_t* storage,uint16_t capacity) {
    if (!out) return SAT_ERR_INVALID_ARG;
    *out={};
    if (!materials || !storage || !count) return SAT_ERR_INVALID_ARG;
    if (capacity<count) return SAT_ERR_CAPACITY;
    bool all_compiled=true;
    for (uint16_t i=0;i<count;++i) {
        const auto& material=materials[i];
        storage[i]={};
        if (!valid_material(material)) return SAT_ERR_INVALID_ARG;
        if (material.kind==SAT_SCENE3D_RGB || material.vertex_gouraud ||
            material.color_calc_slot!=SAT_INDEXED_SOLID_OPAQUE) {
            all_compiled=false;continue;
        }
        const sat_vdp1_texture_t* texture=material.kind==SAT_SCENE3D_INDEXED_TILED
            ? material.tiled->full : material.texture;
        if (!texture || !texture->valid || !texture->width || !texture->height ||
            (texture->width&7u)) return SAT_ERR_INVALID_ARG;
        auto& program=storage[i];
        program.command[0]=saturn::core::kVdp1CmdDistortedSprite;
        program.command[2]=saturn::core::compose_sprite_pmod(material.sprite_flags,texture->format);
        /* The link word is written per face; its slot keeps the draw mode of a shaded face. */
        program.command[1]=saturn::core::compose_gouraud_pmod(program.command[2]);
        program.command[3]=saturn::core::compose_sprite_colr(texture->palette,texture->format);
        program.command[4]=texture->srca;
        program.command[5]=static_cast<uint16_t>(((texture->width/8u)<<8u)|texture->height);
        program.texture=texture;
    }
    out->materials=materials;out->entries=storage;out->count=count;out->valid=1u;
    out->all_compiled=all_compiled?1u:0u;
    return SAT_OK;
}

extern "C" sat_result_t sat_scene3d_instance_binding_init(
    sat_scene3d_instance_binding_t* out,const sat_mesh_t* mesh,
    const sat_scene3d_material_t* materials,uint16_t material_count,
    const uint16_t* face_materials) {
    if (!out) return SAT_ERR_INVALID_ARG;
    *out={};
    if (!mesh || !mesh->vertices || !mesh->indices ||
        !mesh->vertex_count || !mesh->face_count ||
        mesh->vertex_count>mesh->vertex_cap ||
        mesh->face_count>mesh->face_cap ||
        !materials || !material_count || !face_materials)
        return SAT_ERR_INVALID_ARG;
    bool has_rgb=false;
    for (uint16_t f=0u;f<mesh->face_count;++f) {
        const uint16_t material_index=face_materials[f];
        if (material_index>=material_count ||
            !valid_material(materials[material_index]))
            return SAT_ERR_INVALID_ARG;
        has_rgb=has_rgb || materials[material_index].kind==SAT_SCENE3D_RGB || materials[material_index].vertex_gouraud!=nullptr;
        const uint16_t* idx=&mesh->indices[static_cast<uint32_t>(f)*4u];
        for (uint8_t c=0u;c<4u;++c)
            if (idx[c]>=mesh->vertex_count) return SAT_ERR_INVALID_ARG;
    }
    out->indices=mesh->indices;
    out->vertex_count=mesh->vertex_count;
    out->face_count=mesh->face_count;
    out->materials=materials;
    out->material_count=material_count;
    out->face_materials=face_materials;
    out->has_rgb=has_rgb?1u:0u;
    out->valid=1u;
    return SAT_OK;
}

namespace {
bool binding_matches(
    const sat_scene3d_instance_binding_t& binding,
    const sat_scene3d_instance_t& instance) {
    const sat_mesh_t* mesh=instance.mesh;
    const auto* programs=binding.programs;
    return binding.valid!=0u && mesh!=nullptr &&
        (!programs || (programs->valid && programs->entries &&
         programs->materials==binding.materials && programs->count==binding.material_count)) &&
        binding.indices==mesh->indices &&
        binding.vertex_count==mesh->vertex_count &&
        binding.face_count==mesh->face_count &&
        binding.materials==instance.materials &&
        binding.material_count==instance.material_count &&
        binding.face_materials==instance.face_materials;
}
}

template<bool use_programs>
static sat_result_t submit_instance(
    sat_scene3d_faces_t* scene, const sat_scene3d_instance_t* instance,
    uint8_t color_calc_slot,
    sat_projected_vertex_t* screen_scratch, sat_vec3_t* world_scratch) {
    const sat_mesh_t* mesh=instance ? instance->mesh : nullptr;
    const sat_scene3d_material_t* materials=instance ? instance->materials : nullptr;
    const uint16_t material_count=instance ? instance->material_count : 0u;
    const uint16_t* face_materials=instance ? instance->face_materials : nullptr;
    if (!scene || !scene->active || !instance ||
        instance->pass>SAT_SCENE3D_PASS_MAX ||
        instance->split_pass>SAT_SCENE3D_PASS_MAX ||
        (instance->split_pass && instance->pre_projected) ||
        !mesh || !mesh->vertices || !mesh->indices ||
        !mesh->vertex_count || !mesh->face_count ||
        mesh->vertex_count>mesh->vertex_cap ||
        mesh->face_count>mesh->face_cap ||
        !screen_scratch ||
        (instance->world && (!world_scratch || instance->pre_projected)) ||
        (mesh->face_count && (!materials || !face_materials)))
        return SAT_ERR_INVALID_ARG;
    if (instance->bounds) {
        bool visible=true;
        const sat_result_t bounds_status=
            instance_bounds_visible(*scene,*instance,&visible);
        if (bounds_status!=SAT_OK) return bounds_status;
        if (!visible) {
            const uint32_t total=static_cast<uint32_t>(scene->culled_faces)+
                mesh->face_count;
            scene->culled_faces=static_cast<uint16_t>(
                total>0xFFFFu ? 0xFFFFu : total);
            return SAT_OK;
        }
    }
    const sat_scene3d_instance_binding_t* binding=instance->validated_binding;
    const bool prevalidated=binding!=nullptr;
    if (prevalidated && !binding_matches(*binding,*instance))
        return SAT_ERR_INVALID_ARG;
    if (mesh->face_count>remaining(scene))
        return SAT_ERR_CAPACITY;
    /* One submission-wide slot beats one material table per slot: distance
     * fade acts on a whole object, while the material table is shared by
     * every object using the colour. Validate the material the face will
     * ACTUALLY carry, not the one the table holds -- an RGB material is only
     * legal at SAT_INDEXED_SOLID_OPAQUE, so an override has to be rejected
     * here rather than reaching emit(). The override is materialized only
     * when there is one: a 300-face character submitted with
     * SAT_SCENE3D_SLOT_INHERIT must not pay a struct copy per face. */
    const bool override_slot=color_calc_slot!=SAT_SCENE3D_SLOT_INHERIT;
    if (prevalidated) {
        /* Topology/material-map safety was paid once. Only the submission-wide
         * slot can make an otherwise-valid binding illegal without mutation. */
        if (override_slot &&
            color_calc_slot!=SAT_INDEXED_SOLID_OPAQUE &&
            color_calc_slot>=8u && color_calc_slot!=SAT_VDP2_SPRITE_ADD)
            return SAT_ERR_INVALID_ARG;
        if (override_slot && binding->has_rgb &&
            color_calc_slot!=SAT_INDEXED_SOLID_OPAQUE)
            return SAT_ERR_INVALID_ARG;
    } else {
        for (uint16_t f=0;f<mesh->face_count;++f) {
            if (face_materials[f]>=material_count) return SAT_ERR_INVALID_ARG;
            const sat_scene3d_material_t& base=materials[face_materials[f]];
            if (override_slot) {
                sat_scene3d_material_t overridden=base;
                overridden.color_calc_slot=color_calc_slot;
                if (!valid_material(overridden)) return SAT_ERR_INVALID_ARG;
            } else if (!valid_material(base)) {
                return SAT_ERR_INVALID_ARG;
            }
            const uint16_t* idx=&mesh->indices[static_cast<uint32_t>(f)*4u];
            for (uint8_t c=0;c<4u;++c)
                if (idx[c]>=mesh->vertex_count) return SAT_ERR_INVALID_ARG;
        }
    }
    const sat_vec3_t* world=mesh->vertices;
    if (instance->pre_projected) {
        // The caller projected; no world vertex is read below.
    } else if (instance->world) {
        if(!transform_signed_axes(*instance->world,mesh->vertices,mesh->vertex_count,
                world_scratch)) {
            for (uint16_t v=0;v<mesh->vertex_count;++v) {
                const sat_vec3_t& p=mesh->vertices[v];
                /* Constant input w lets the compiler remove the unused output
                 * w and translation multiplies. */
                const sat_vec4_t transformed=saturn::core::math3d::mat4_transform_vec4(
                    instance->world->m,p.x,p.y,p.z,SAT_FX16_ONE);
                world_scratch[v]={transformed.x,transformed.y,transformed.z};
            }
        }
        world=world_scratch;
    }
#if SAT_PROFILE_METRICS
    const uint16_t projection_start=saturn::hal::sh2::frt::counter();
#endif
    if (!instance->pre_projected) {
        const sat_result_t projected=project_points(*scene,world,mesh->vertex_count,screen_scratch);
        if (projected!=SAT_OK) return projected;
    }
#if SAT_PROFILE_METRICS
    const uint16_t instance_projection_ticks=static_cast<uint16_t>(
        saturn::hal::sh2::frt::counter()-projection_start);
    scene->instance_profile.projection_ticks+=instance_projection_ticks;
    g_test_projection_ticks=instance_projection_ticks;
    const uint16_t prepare_start=saturn::hal::sh2::frt::counter();
#endif
    /* Preserve queue atomicity if a future append path fails after other
     * instance faces have already been appended or culled. */
    const uint16_t previous_count=scene->count;
    const uint16_t previous_cold=scene->cold_count;
    const uint16_t previous_culled=scene->culled_faces;
    const uint16_t previous_clipped=scene->clipped_faces;
    /* A projected bounding box proves the same per-corner constraints for
     * every face at once. Only use the proof when all mesh vertices pass;
     * otherwise retain the existing face-specific clipping decisions. This
     * amortizes repeated checks without discarding off-screen geometry. */
    bool all_positive=false,all_safe_rgb=false,all_safe_indexed=false;
    bool any_clamped=true;
    if(mesh->face_count>=16u && static_cast<uint32_t>(mesh->face_count)*4u>mesh->vertex_count) {
        saturn::scene3d::projected_bounds::Bounds bounds;
        saturn::scene3d::projected_bounds::run(screen_scratch,mesh->vertex_count,&bounds);
        const int32_t min_x=bounds.min_x,max_x=bounds.max_x;
        const int32_t min_y=bounds.min_y,max_y=bounds.max_y;
        const sat_fx16_t min_w=bounds.min_w;
        all_positive=min_w>0;
        any_clamped=min_x<=-saturn::core::render3d::kCoordLimit ||
            max_x>=saturn::core::render3d::kCoordLimit ||
            min_y<=-saturn::core::render3d::kCoordLimit ||
            max_y>=saturn::core::render3d::kCoordLimit;
        if(min_w>=scene->near_depth) {
            all_safe_rgb=min_x>=-1024 && min_y>=-1024 &&
                max_x<=1023-static_cast<int32_t>(scene->center_x) &&
                max_y<=1023-static_cast<int32_t>(scene->center_y);
            all_safe_indexed=within_reach(*scene,min_x,min_y) && within_reach(*scene,max_x,max_y);
        }
    }
    const auto* programs=use_programs && binding && binding->programs ? binding->programs->entries : nullptr;
    /* Per-face pass: the instance pass, or split_pass for a face wholly
     * below split_y. `world` holds world corners whenever split_pass is set
     * (pre_projected is rejected above). */
    const uint16_t split_pass=instance->split_pass;
    const sat_fx16_t split_y=instance->split_y;
    const auto face_pass=[&](const uint16_t* idx)->uint16_t {
        if (!split_pass) return instance->pass;
        return (world[idx[0]].y<split_y && world[idx[1]].y<split_y &&
                world[idx[2]].y<split_y && world[idx[3]].y<split_y)
            ? split_pass : instance->pass;
    };
    const bool compiled_instance=programs && !override_slot && all_safe_indexed &&
        binding->programs->all_compiled;
    const bool fast=compiled_instance && all_positive && mesh->face_count<=0x7FFFu;
    const uint16_t* const face_gouraud=instance->face_gouraud;
    if (instance->pre_projected && (!fast ||
            (instance->cull_backfaces && instance->cull_backfaces!=SAT_SCENE3D_CULL_SCREEN)))
        return SAT_ERR_UNSUPPORTED;
    if (fast) {
        if (instance->cull_backfaces==SAT_SCENE3D_CULL_SCREEN) {
            /* The projected area is the only visibility test in this mode.
             * Append each survivor while its indices and corners are hot;
             * a survivor queue would make us read them all a second time. */
            const uint16_t* const indices=mesh->indices;
            const uint8_t* const double_sided=instance->double_sided_faces;
            const uint16_t pass=instance->pass;
            uint16_t culled=0u;
#if SAT_NATIVE_SCENE_COMMANDS
            const bool own_loop=scene->projected_entries && !scene->native_commands &&
                !split_pass;
#else
            const bool own_loop=scene->projected_entries!=nullptr && !split_pass;
#endif
            if(own_loop && instance->pre_projected && instance->projected_offsets &&
               !face_gouraud && double_sided && mesh->vertex_count<=4096u &&
               binding->programs->count<=32768u &&
               static_cast<uint32_t>(instance->face_gouraud_first)+mesh->face_count<=65536u)
                /* The routine reads offsets and material indices as signed words. */
                culled=append_screen_culled_job(scene,screen_scratch,instance->projected_offsets,
                    mesh->face_count,double_sided,programs,face_materials,pass,
                    instance->face_gouraud_first);
            else if(own_loop && instance->pre_projected && instance->projected_offsets &&
                    instance->face_gouraud_first && !face_gouraud)
                culled=append_screen_culled<true,true>(scene,screen_scratch,instance->projected_offsets,
                    mesh->face_count,double_sided,programs,face_materials,nullptr,pass,
                    instance->face_gouraud_first);
            else if(own_loop && instance->pre_projected && instance->projected_offsets)
                culled=append_screen_culled<true>(scene,screen_scratch,instance->projected_offsets,
                    mesh->face_count,double_sided,programs,face_materials,face_gouraud,pass);
            else if(own_loop)
                culled=append_screen_culled<false>(scene,screen_scratch,indices,mesh->face_count,double_sided,
                    programs,face_materials,face_gouraud,pass);
            else for(uint16_t f=0;f<mesh->face_count;++f) {
                const uint16_t* idx=&indices[static_cast<uint32_t>(f)*4u];
                if((!double_sided || !double_sided[f])) {
                    const sat_projected_vertex_t& a=screen_scratch[idx[0]];
                    const sat_projected_vertex_t& b=screen_scratch[idx[1]];
                    const sat_projected_vertex_t& c=screen_scratch[idx[2]];
                    const sat_projected_vertex_t& d=screen_scratch[idx[3]];
                    if(saturn::core::render3d::corner_area2(
                           a.x,a.y,b.x,b.y,c.x,c.y,d.x,d.y)<=0) {
                        ++culled;
                        continue;
                    }
                }
                append_program_body(scene,screen_scratch,idx,&programs[face_materials[f]],
                    split_pass?face_pass(idx):pass,face_gouraud?face_gouraud[f]:0u);
            }
            scene->culled_faces=static_cast<uint16_t>(scene->culled_faces+culled);
#if SAT_PROFILE_METRICS
            const uint16_t instance_prepare_ticks=static_cast<uint16_t>(
                saturn::hal::sh2::frt::counter()-prepare_start);
            scene->instance_profile.preparation_ticks+=instance_prepare_ticks;
            g_test_prepare_ticks=instance_prepare_ticks;
#endif
            return SAT_OK;
        }
        /* Every corner is in front of the camera and every face is a compiled
         * program, so the per-face path reduces to: screen-area cull, world
         * normal cull, append. Run the cheap screen test over a chunk in its
         * own small loop, then the survivors through the world test and
         * append. Same predicates and face order as the general loop. */
        constexpr uint16_t kChunk=128u;
        constexpr uint16_t kWorldTest=0x8000u;
        uint16_t survivors[kChunk];
        const uint16_t* const indices=mesh->indices;
        const uint8_t* const double_sided=instance->double_sided_faces;
        const bool cull=instance->cull_backfaces!=0u;
        const uint16_t world_test=
            instance->cull_backfaces==SAT_SCENE3D_CULL_SCREEN ? 0u : kWorldTest;
        const uint16_t pass=instance->pass;
        for (uint16_t first=0;first<mesh->face_count;first=static_cast<uint16_t>(first+kChunk)) {
            const uint16_t last=mesh->face_count-first>kChunk ?
                static_cast<uint16_t>(first+kChunk) : mesh->face_count;
            uint16_t kept=0u,culled=0u;
            for (uint16_t f=first;f<last;++f) {
                if (!cull || (double_sided && double_sided[f])) {
                    survivors[kept++]=f;
                    continue;
                }
                const uint16_t* idx=&indices[static_cast<uint32_t>(f)*4u];
                const sat_projected_vertex_t& a=screen_scratch[idx[0]];
                const sat_projected_vertex_t& b=screen_scratch[idx[1]];
                const sat_projected_vertex_t& c=screen_scratch[idx[2]];
                const sat_projected_vertex_t& d=screen_scratch[idx[3]];
                if (saturn::core::render3d::corner_area2(
                        a.x,a.y,b.x,b.y,c.x,c.y,d.x,d.y)<=0) {
                    ++culled;
                    continue;
                }
                survivors[kept++]=static_cast<uint16_t>(f|world_test);
            }
            for (uint16_t k=0;k<kept;++k) {
                const uint16_t f=static_cast<uint16_t>(survivors[k]&~kWorldTest);
                const uint16_t* idx=&indices[static_cast<uint32_t>(f)*4u];
                if (survivors[k]&kWorldTest) {
                    const sat_vec3_t& a=world[idx[0]];
                    const sat_vec3_t& b=world[idx[1]];
                    const sat_vec3_t& c=world[idx[2]];
                    const sat_vec3_t& d=world[idx[3]];
                    const int small=saturn::core::mesh3d::quad_visible_small_body(a,b,c,d,scene->eye);
                    const bool visible=small>=0?small!=0:
                        saturn::core::mesh3d::quad_visible_general(a,b,c,d,scene->eye);
                    if (!visible) {
                        ++culled;
                        continue;
                    }
                }
                append_program_body(scene,screen_scratch,idx,&programs[face_materials[f]],
                    split_pass?face_pass(idx):pass,face_gouraud?face_gouraud[f]:0u);
            }
            scene->culled_faces=static_cast<uint16_t>(scene->culled_faces+culled);
        }
#if SAT_PROFILE_METRICS
        const uint16_t instance_prepare_ticks=static_cast<uint16_t>(
            saturn::hal::sh2::frt::counter()-prepare_start);
        scene->instance_profile.preparation_ticks+=instance_prepare_ticks;
        g_test_prepare_ticks=instance_prepare_ticks;
#endif
        return SAT_OK;
    }
    for (uint16_t f=0;f<mesh->face_count;++f) {
        const uint16_t* idx=&mesh->indices[static_cast<uint32_t>(f)*4u];
        const bool cull_face=instance->cull_backfaces &&
            (!instance->double_sided_faces || !instance->double_sided_faces[f]);
        const bool in_front=(cull_face || any_clamped) &&
            (all_positive || (screen_scratch[idx[0]].w>0 && screen_scratch[idx[1]].w>0 &&
            screen_scratch[idx[2]].w>0 && screen_scratch[idx[3]].w>0));
        /* The area of a face with a clamped corner may have the wrong sign:
         * leave that face to its world normal. Such a face often lies wholly
         * to one side of the screen, where it needs no clipping fallback. */
        const bool clamped=in_front && any_clamped &&
            (saturn::core::render3d::corner_clamped(screen_scratch[idx[0]]) ||
             saturn::core::render3d::corner_clamped(screen_scratch[idx[1]]) ||
             saturn::core::render3d::corner_clamped(screen_scratch[idx[2]]) ||
             saturn::core::render3d::corner_clamped(screen_scratch[idx[3]]));
        if (clamped && saturn::core::render3d::beside_screen(
                screen_scratch,idx,scene->width,scene->height)) {
            ++scene->culled_faces;
            continue;
        }
        const bool screen_test=cull_face && in_front && !clamped;
        if (screen_test && saturn::core::render3d::projected_area2(screen_scratch,idx)<=0)
        {
            ++scene->culled_faces;
            continue;
        }
        const sat_vec3_t* const corners[4]={
            &world[idx[0]],&world[idx[1]],&world[idx[2]],&world[idx[3]]};
        /* Keep instance back-face visibility in world space. The projected
         * area test below is still useful for degenerate/quantized screen
         * faces, but it is not a substitute for the shared geometric normal
         * predicate: small perspective faces can round to a screen winding
         * that disagrees with their actual outward normal. */
        if (cull_face &&
            !(screen_test && instance->cull_backfaces==SAT_SCENE3D_CULL_SCREEN)) {
            const bool visible=saturn::core::mesh3d::quad_visible(
                *corners[0],*corners[1],*corners[2],*corners[3],scene->eye);
            if(!visible){++scene->culled_faces;continue;}
        }
        if (compiled_instance) {
            append_program(scene,screen_scratch,idx,&programs[face_materials[f]],face_pass(idx),
                face_gouraud?face_gouraud[f]:0u);
            continue;
        }
        const sat_scene3d_material_t& base=materials[face_materials[f]];
        const bool known_safe=base.kind==SAT_SCENE3D_RGB?all_safe_rgb:all_safe_indexed;
        /* One corner far off-screen sends the whole instance here. A face it
         * doesn't touch can still draw from its program and needs no cold
         * record, so a bounded cold store is not spent on the entire mesh. */
        if (!override_slot && programs) {
            const auto* program=&programs[face_materials[f]];
            if (program->texture &&
                (known_safe || safe_projection(*scene,screen_scratch,idx,false))) {
                append_program(scene,screen_scratch,idx,program,face_pass(idx),
                    face_gouraud?face_gouraud[f]:0u);
                continue;
            }
        }
        sat_result_t st;
        const uint16_t pass=face_pass(idx);
        if (override_slot) {
            sat_scene3d_material_t overridden=base;
            overridden.color_calc_slot=color_calc_slot;
            st=known_safe
                ? append<true>(scene,nullptr,screen_scratch,idx,overridden,pass)
                : append(scene,corners,screen_scratch,idx,overridden,pass);
        } else {
            st=known_safe
                ? append<true>(scene,nullptr,screen_scratch,idx,base,pass)
                : append(scene,corners,screen_scratch,idx,base,pass);
        }
        if (st!=SAT_OK) {
            scene->count=previous_count;
            scene->cold_count=previous_cold;
            scene->culled_faces=previous_culled;
            scene->clipped_faces=previous_clipped;
            return st;
        }
    }
#if SAT_PROFILE_METRICS
    const uint16_t instance_prepare_ticks=static_cast<uint16_t>(
        saturn::hal::sh2::frt::counter()-prepare_start);
    scene->instance_profile.preparation_ticks+=instance_prepare_ticks;
    g_test_prepare_ticks=instance_prepare_ticks;
#endif
    return SAT_OK;
}

extern "C" sat_result_t sat_scene3d_faces_submit_instance(
    sat_scene3d_faces_t* scene,const sat_scene3d_instance_t* instance,
    uint8_t color_calc_slot,sat_projected_vertex_t* screen_scratch,
    sat_vec3_t* world_scratch) {
    // Select once per instance. Extra compiled-material decisions must not
    // add per-face work to the ordinary RGB/indexed preparation loop.
    if (instance && instance->validated_binding && instance->validated_binding->programs)
        return submit_instance<true>(scene,instance,color_calc_slot,screen_scratch,world_scratch);
    return submit_instance<false>(scene,instance,color_calc_slot,screen_scratch,world_scratch);
}

extern "C" sat_result_t sat_scene3d_prepare_batch_init(
    sat_scene3d_prepare_batch_t* batch,
    const sat_scene3d_prepare_item_t* items, uint16_t item_count,
    sat_scene3d_face_t* faces, uint32_t* keys, uint16_t capacity) {
    if (batch == nullptr || (item_count != 0u && items == nullptr) ||
        faces == nullptr || keys == nullptr || capacity == 0u)
        return SAT_ERR_INVALID_ARG;
    *batch = {};
    batch->items = items;
    batch->item_count = item_count;
    batch->capacity = capacity;
    batch->faces = faces;
    batch->keys = keys;
    return SAT_OK;
}

extern "C" sat_result_t sat_scene3d_faces_reserve_batch(
    sat_scene3d_faces_t* scene,sat_scene3d_prepare_batch_t* batch) {
    if(!scene || !batch || !scene->active || !scene->projected_entries ||
       !scene->projected_indices || !batch->capacity || !batch->keys ||
       batch->direct_owner || batch->projected_faces || batch->pending)return SAT_ERR_INVALID_ARG;
    if(scene->reserved_batch)return SAT_ERR_BUSY;
    uint16_t cold=batch->cold_capacity?batch->cold_capacity:batch->capacity;
    if(batch->capacity>remaining(scene) || cold>batch->capacity)return SAT_ERR_CAPACITY;
    const uint16_t left=scene->cold_count<cold_limit(scene)?
        static_cast<uint16_t>(cold_limit(scene)-scene->cold_count):0u;
    if(scene->cold_capacity) {if(cold>left)cold=left;}
    else if(cold>left)return SAT_ERR_CAPACITY;
    batch->cold_capacity=cold;
    batch->direct_first=static_cast<uint16_t>(scene->count+scene->projected_gap);
    batch->faces=scene->entries+scene->cold_count;
    batch->projected_faces=scene->projected_entries+batch->direct_first;
    batch->native_commands=scene->native_commands?scene->native_commands+batch->direct_first:nullptr;
    batch->direct_owner=scene;
    scene->cold_count=static_cast<uint16_t>(scene->cold_count+cold);
    scene->projected_gap=static_cast<uint16_t>(scene->projected_gap+batch->capacity);
    scene->reserved_batch=batch;
    return SAT_OK;
}

extern "C" sat_result_t sat_scene3d_faces_cancel_batch(
    sat_scene3d_faces_t* scene,sat_scene3d_prepare_batch_t* batch) {
    if(!scene || !batch || scene->reserved_batch!=batch || batch->direct_owner!=scene)
        return SAT_ERR_INVALID_ARG;
    if(batch->pending)return SAT_ERR_BUSY;
    scene->reserved_batch=nullptr;batch->direct_owner=nullptr;
    batch->projected_faces=nullptr;
    return SAT_OK;
}

extern "C" sat_result_t sat_scene3d_prepare_batch_execute(
    sat_scene3d_prepare_batch_t* batch) {
    if (batch == nullptr || batch->faces == nullptr || batch->keys == nullptr ||
        batch->capacity == 0u ||
        (batch->item_count != 0u && batch->items == nullptr) ||
        batch->near_depth <= 0 || batch->width < 2u || batch->height < 2u ||
        batch->width > 2048u || batch->height > 2048u ||
        (batch->forward.x == 0 && batch->forward.y == 0 && batch->forward.z == 0))
        return SAT_ERR_INVALID_ARG;

    batch->metrics = {};
    /* Batch preparation owns no painter ordering array: it only writes
     * face/key pairs for the final scene to sort once after merge. */
    sat_scene3d_faces_t prepared = {};
    prepared.entries=batch->faces;
    prepared.keys=batch->keys;
    prepared.projected_entries=batch->projected_faces;
    prepared.capacity=batch->capacity;
    const bool bounded=batch->projected_faces && batch->direct_owner &&
        batch->direct_owner->cold_capacity;
    SAT_TRY(sat_scene3d_faces_begin(
        &prepared, &batch->view_proj, &batch->eye, &batch->forward,
        batch->near_depth, batch->width, batch->height));
    if(batch->reach_x) {
        prepared.center_x=batch->center_x;prepared.center_y=batch->center_y;
        prepared.reach_x=batch->reach_x;prepared.reach_y=batch->reach_y;
        prepared.part_of_screen=batch->part_of_screen;
    }
    prepared.native_commands=batch->native_commands;
    if(bounded) {
        // begin cleared cold_count; a full count marks a zero grant.
        prepared.cold_capacity=batch->cold_capacity;
        if(!batch->cold_capacity)prepared.cold_count=prepared.capacity;
    }
    for (uint16_t i = 0u; i < batch->item_count; ++i) {
        const sat_scene3d_prepare_item_t& item = batch->items[i];
        if (item.instance == nullptr || item.instance->mesh == nullptr) {
            return SAT_ERR_INVALID_ARG;
        }
        const uint32_t source = static_cast<uint32_t>(batch->metrics.source_faces) +
            item.instance->mesh->face_count;
        batch->metrics.source_faces = source > 0xFFFFu
            ? 0xFFFFu : static_cast<uint16_t>(source);
        const uint16_t before = prepared.count;
        const sat_result_t st = sat_scene3d_faces_submit_instance(
            &prepared, item.instance, item.color_calc_slot,
            item.screen_scratch, item.world_scratch);
        if (st != SAT_OK) return st;
        if (batch->item_faces != nullptr)
            batch->item_faces[i] = static_cast<uint16_t>(prepared.count - before);
    }
    batch->metrics.prepared_faces = prepared.count;
    batch->instance_profile=prepared.instance_profile;
    batch->metrics.culled_faces = prepared.culled_faces;
    batch->metrics.clipped_faces = prepared.clipped_faces;
    batch->metrics.skipped_faces = prepared.skipped_faces;
    /* Preserve source order; the final painter sorts exactly once. */
    return SAT_OK;
}

extern "C" sat_result_t sat_scene3d_prepare_batch_slice(
    const sat_scene3d_prepare_batch_t* source,
    uint16_t first_item, uint16_t item_count,
    sat_scene3d_prepare_item_t* slice_items,
    sat_scene3d_face_t* faces, uint32_t* keys, uint16_t capacity,
    sat_scene3d_prepare_batch_t* out_slice) {
    if (source == nullptr || out_slice == nullptr ||
        (source->item_count != 0u && source->items == nullptr) ||
        first_item > source->item_count ||
        item_count > static_cast<uint16_t>(source->item_count - first_item) ||
        (item_count != 0u && slice_items == nullptr)) {
        return SAT_ERR_INVALID_ARG;
    }
    if (item_count != 0u) {
        for (uint16_t i = 0u; i < item_count; ++i) {
            slice_items[i] = source->items[first_item + i];
        }
    }
    SAT_TRY(sat_scene3d_prepare_batch_init(
        out_slice, slice_items, item_count, faces, keys, capacity));
    out_slice->view_proj = source->view_proj;
    out_slice->eye = source->eye;
    out_slice->forward = source->forward;
    out_slice->near_depth = source->near_depth;
    out_slice->width = source->width;
    out_slice->height = source->height;
    out_slice->center_x = source->center_x;
    out_slice->center_y = source->center_y;
    out_slice->reach_x = source->reach_x;
    out_slice->reach_y = source->reach_y;
    out_slice->part_of_screen = source->part_of_screen;
    out_slice->dispatch = source->dispatch;
    return SAT_OK;
}

extern "C" sat_result_t sat_scene3d_faces_merge_prepared(
    sat_scene3d_faces_t* scene,
    const sat_scene3d_prepare_batch_t* batch) {
    if (scene == nullptr || batch == nullptr || !scene->active ||
        batch->faces == nullptr || batch->keys == nullptr ||
        batch->metrics.prepared_faces > batch->capacity)
        return SAT_ERR_INVALID_ARG;
    const uint16_t count = batch->metrics.prepared_faces;
    if(batch->projected_faces) {
        if(batch->direct_owner!=scene || scene->reserved_batch!=batch ||
           !scene->projected_indices || scene->projected_gap<batch->capacity)
            return SAT_ERR_INVALID_ARG;
        for(uint16_t i=0;i<count;++i) {
            scene->projected_indices[scene->count]=static_cast<uint16_t>(batch->direct_first+i);
            scene->keys[scene->count++]=batch->keys[i];
        }
        scene->projected_gap=static_cast<uint16_t>(scene->projected_gap-count);
        scene->reserved_batch=nullptr;
    } else {
        if(count>remaining(scene))return SAT_ERR_CAPACITY;
        for (uint16_t i = 0u; i < count; ++i) {
            if(!store_face(scene,batch->faces[i]))continue;
            scene->keys[scene->count] = batch->keys[i];
            ++scene->count;
        }
    }
    scene->culled_faces = static_cast<uint16_t>(
        scene->culled_faces + batch->metrics.culled_faces);
    scene->clipped_faces = static_cast<uint16_t>(
        scene->clipped_faces + batch->metrics.clipped_faces);
    scene->skipped_faces = static_cast<uint16_t>(
        scene->skipped_faces + batch->metrics.skipped_faces);
    return SAT_OK;
}

namespace saturn::graphics::scene3d {
bool capture_quad(const sat_quad3_t& quad, const sat_scene3d_material_t& material,
                  sat_result_t* result) {
    if (g_capture.scene==nullptr) return false;
    *result=sat_scene3d_faces_submit_quad(g_capture.scene,&quad,&material,
                                          g_capture.pass);
    return true;
}
} // namespace saturn::graphics::scene3d

extern "C" sat_result_t sat_scene3d_capture_begin(
    sat_scene3d_faces_t* scene, uint16_t pass) {
    if (!scene || !scene->active || pass>SAT_SCENE3D_PASS_MAX)
        return SAT_ERR_INVALID_ARG;
    if (g_capture.scene!=nullptr) return SAT_ERR_BUSY;
    g_capture=Capture{scene,pass,scene->count};
    return SAT_OK;
}

extern "C" sat_result_t sat_scene3d_capture_end(
    sat_scene3d_faces_t* scene, uint16_t* out_captured) {
    if (!scene || g_capture.scene!=scene) return SAT_ERR_INVALID_ARG;
    if (out_captured)
        *out_captured=static_cast<uint16_t>(scene->count-g_capture.first);
    g_capture=Capture{};
    return SAT_OK;
}

bool saturn::internal::projected_census(const sat_scene3d_faces_t& faces,uint32_t* commands) {
    return faces.projected_indices?::projected_census<true>(&faces,commands):
        ::projected_census<false>(&faces,commands);
}

extern "C" sat_result_t sat_scene3d_faces_flush(
    sat_scene3d_faces_t* scene) {
    return saturn::internal::faces_flush(scene,false);
}

sat_result_t saturn::internal::faces_flush(
    sat_scene3d_faces_t* scene,bool queue_valid) {
    if (!scene || !scene->active) return SAT_ERR_INVALID_ARG;
    /* Flushing draws through the very functions a capture redirects. */
    if (g_capture.scene==scene || scene->reserved_batch) return SAT_ERR_BUSY;
#if SAT_NATIVE_SCENE_COMMANDS
    struct NativeRollback {
        sat_vdp1_command_batch_t* batch;
        ~NativeRollback() {if(batch && batch->active)(void)sat_vdp1_command_batch_cancel(batch);}
    } rollback{scene->native_batch};
#endif
    scene->active=0u;
    /* Revalidate borrowed material residency before *any* VDP1 command.
     * A texture may have been released or marked invalid between submit and
     * flush, including in an async-prepared batch. Refuse the entire scene
     * instead of painting an invalid image over earlier valid faces. This is
     * an ordinary descriptor validity gate, NOT a VRAM ownership lock: the
     * caller must still keep valid texture storage/residency until flush. */
    /* Generation-checked owners are verified once per managed view, not per
     * face: a released or recycled owner rejects the whole scene here. */
    for (uint16_t s=0u;s<scene->owner_span_count;++s) {
        const sat_scene3d_owner_span_t& span=scene->owner_spans[s];
        if (static_cast<uint32_t>(span.first)+span.count>scene->count ||
            !scene->validate_owner ||
            scene->validate_owner(scene->owner_context,span.slot,
                span.generation,span.native)!=SAT_OK) {
            scene->count=0u;
            scene->owner_span_count=0u;
            return SAT_ERR_INVALID_ARG;
        }
    }
    scene->owner_span_count=0u;
    // The existing residency preflight also classifies this complete queue.
    // Ordinary scenes can omit the program union dispatch during emission.
    bool has_programs=false;
    if(scene->projected_entries) {
        const bool valid=queue_valid || (scene->projected_indices?
            valid_projected_queue<true>(scene):valid_projected_queue<false>(scene));
        if(!valid) {scene->count=0;return SAT_ERR_INVALID_ARG;}
    } else for (uint16_t i=0u;i<scene->count;++i) {
        const auto& face=scene->entries[i];
        if (face.program_valid) has_programs=true;
        const bool valid=face.program_valid
            ? face.program && face.program->texture && face.program->texture->valid
            : valid_material(face.material);
        if (!valid) {
            scene->count=0u;
            return SAT_ERR_INVALID_ARG;
        }
    }
    /* Orders indices in O(faces + buckets) and never moves a face record;
     * the same helper already carries the native mesh paint order. */
#if SAT_PROFILE_METRICS
    const uint16_t painter_start=saturn::hal::sh2::frt::counter();
#endif
    /* Each pass buckets its own depth span: with one global span, two live
     * passes alone would widen every bucket to 2^20/1024 depth units. */
    const uint32_t ordered=saturn::core::render3d::paint_order_grouped_buckets(
        scene->keys,scene->count,scene->order,kFaceDepthBits);
#if SAT_PROFILE_METRICS
    g_test_painter_ticks=static_cast<uint16_t>(
        saturn::hal::sh2::frt::counter()-painter_start);
    const uint16_t emit_start=saturn::hal::sh2::frt::counter();
#endif
    const sat_result_t result=scene->projected_entries?
        (scene->projected_indices?emit_projected_ordered<true>(scene,ordered):emit_projected_ordered<false>(scene,ordered)):
        has_programs ? emit_ordered<true>(scene,ordered):emit_ordered<false>(scene,ordered);
#if SAT_NATIVE_SCENE_COMMANDS
    if(scene->native_batch) {
        if(result==SAT_OK) {
            const sat_result_t committed=sat_vdp1_command_batch_finish(scene->native_batch);
            if(committed!=SAT_OK)return committed;
        } else (void)sat_vdp1_command_batch_cancel(scene->native_batch);
    }
#endif
#if SAT_PROFILE_METRICS
    g_test_emit_ticks=static_cast<uint16_t>(
        saturn::hal::sh2::frt::counter()-emit_start);
#endif
    scene->count=0u;
    return result;
}

extern "C" sat_result_t sat_scene3d_profile_get(sat_scene3d_profile_t* out) {
    if (!out) return SAT_ERR_INVALID_ARG;
#if SAT_PROFILE_METRICS
    *out={g_test_projection_ticks,g_test_prepare_ticks,g_test_painter_ticks,g_test_emit_ticks};
    return SAT_OK;
#else
    *out={};
    return SAT_ERR_UNSUPPORTED;
#endif
}
#if SAT_PROFILE_METRICS
extern "C" uint32_t sat_scene3d_test_projection_ticks(void) {
    return g_test_projection_ticks;
}
extern "C" uint32_t sat_scene3d_test_prepare_ticks(void) {
    return g_test_prepare_ticks;
}
extern "C" uint32_t sat_scene3d_test_painter_ticks(void) {
    return g_test_painter_ticks;
}

extern "C" uint32_t sat_scene3d_test_emit_ticks(void) {
    return g_test_emit_ticks;
}
#endif
