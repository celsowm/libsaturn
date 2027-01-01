#include "saturn/mesh3d_draw.h"
#include "saturn/vdp1_color_calc.h"
#include "src/core/runtime/logic.hpp"
#include "src/core/runtime/refusal.hpp"
#include "src/graphics/3d/rendering/logic.hpp"
#include "src/graphics/3d/scene/capture.hpp"
#include "src/core/runtime/state.hpp"

namespace {

/* A direct draw inside sat_scene3d_capture_begin/end queues into the scene
 * instead (see scene3d_faces.h); true when it did, with its result. */
bool captured(const sat_quad3_t* quad, sat_scene3d_material_kind_t kind,
              uint16_t rgb555, const sat_vdp1_texture_t* texture,
              const sat_indexed_tiled_quad3_t* tiled, uint8_t slot,
              const uint16_t* gouraud, sat_result_t* result, uint16_t sprite_flags=0u) {
    sat_scene3d_material_t material={};
    material.kind=kind;
    material.rgb555=rgb555;
    material.texture=texture;
    material.tiled=tiled;
    material.color_calc_slot=slot;
    material.vertex_gouraud=gouraud;
    material.sprite_flags=sprite_flags;
    return saturn::graphics::scene3d::capture_quad(*quad,material,result);
}

bool valid_camera(const sat_indexed_solid_render3d_t* p) {
    return p != nullptr && p->view_proj != nullptr &&
           p->near_depth > 0 && p->width != 0u && p->height != 0u &&
           (p->forward.x != 0 || p->forward.y != 0 || p->forward.z != 0);
}

bool valid_render(const sat_indexed_solid_render3d_t* p) {
    return valid_camera(p) &&
           (p->sprite_flags & ~(SAT_SPRITE_FLAG_OPAQUE|SAT_SPRITE_FLAG_MESH|SAT_SPRITE_FLAG_HIGH_SPEED_SHRINK))==0u &&
           (p->color_calc_slot == SAT_INDEXED_SOLID_OPAQUE ||
            p->color_calc_slot < 8u || p->color_calc_slot == SAT_VDP2_SPRITE_ADD);
}

/* sat_project_quad maps to the whole screen; a split-screen view is smaller. */
sat_result_t project_for(const sat_indexed_solid_render3d_t& p,const sat_quad3_t& quad,sat_quad2_t* out) {
    const sat_video_config_t& cfg=saturn::core::g_state.config;
    if(!saturn::core::g_state.initialized || (cfg.width==p.width && cfg.height==p.height))
        return sat_project_quad(p.view_proj,&quad,out);
    return saturn::core::render3d::project_quad(p.view_proj->m,&quad,
        static_cast<int16_t>(p.width),static_cast<int16_t>(p.height),out) ? SAT_OK : SAT_ERR_UNSUPPORTED;
}

/* Corners are clamped to +/-2047 when projected, which bends the edges of any
 * face that reaches that far out and is the common case close to a wall: the
 * clamped polygon then covers things it should not. Cutting the face against
 * the four sides of a box a little larger than the screen first keeps every
 * corner inside the unclamped range, so the later screen clip is exact. A
 * piece wholly inside the box is returned unchanged. */
constexpr int64_t kSideBound=1024;

/* Clip coordinates stay 32-bit 16.16 values (what the transform returns), so
 * every distance below is one 32x32->64 multiply instead of a 64x64 call. */
struct SideVertex {
    sat_vec3_t p;
    int32_t x,y,w;
};

SideVertex side_vertex(const sat_indexed_solid_render3d_t* p,const sat_vec3_t& v) {
    const sat_vec4_t clip=saturn::core::math3d::mat4_transform_vec4(
        p->view_proj->m,v.x,v.y,v.z,SAT_FX16_ONE);
    return SideVertex{v,clip.x,clip.y,clip.w};
}

/* Test the original quad in homogeneous space, including corners behind
 * the eye. An edge crossing the near plane may still reach the screen.
 * Leave a small margin for fixed-point projection and sprite edges. */
bool outside_screen(const sat_indexed_solid_render3d_t* p,const sat_quad3_t& quad) {
    if(!saturn::core::g_state.initialized) return false;
    unsigned common=15u;
    for(const auto& corner:quad.v) {
        const SideVertex v=side_vertex(p,corner);
        const int64_t limit=static_cast<int64_t>(v.w)+(v.w>0 ? v.w>>6 : 0);
        common &= (v.x < -limit ? 1u : 0u) | (v.x > limit ? 2u : 0u) |
                  (v.y < -limit ? 4u : 0u) | (v.y > limit ? 8u : 0u);
        if(!common) return false;
    }
    return true;
}

/* Signed distance of a vertex inside plane `k` (>= 0 inside), in w units. */
inline __attribute__((always_inline))
int64_t side_distance(const sat_indexed_solid_render3d_t* p,const SideVertex& v,uint8_t k) {
    const int64_t limit=static_cast<int64_t>(v.w)*(2*kSideBound);
    switch(k) {
        case 0: return limit-static_cast<int64_t>(v.x)*static_cast<int32_t>(p->width);
        case 1: return limit+static_cast<int64_t>(v.x)*static_cast<int32_t>(p->width);
        case 2: return limit-static_cast<int64_t>(v.y)*static_cast<int32_t>(p->height);
        default: return limit+static_cast<int64_t>(v.y)*static_cast<int32_t>(p->height);
    }
}

/* Clips one near-clipped piece (a quad or a triangle with D==C) to the box and
 * fans what is left into triangles. Returns the count, or 0 when nothing is
 * visible. */
/* prev_d/(prev_d-d) in 16.16 for distances of opposite sign, so in [0,1].
 * Both magnitudes are halved until the divisor fits the SH-2 divider; that
 * keeps at least 30 significant bits, far more than the 16-bit result. */
int64_t side_fraction(int64_t prev_d,int64_t d) {
    uint64_t num=prev_d<0?0u-static_cast<uint64_t>(prev_d):static_cast<uint64_t>(prev_d);
    uint64_t den=prev_d<0?static_cast<uint64_t>(d-prev_d):static_cast<uint64_t>(prev_d-d);
    while(den>0x3fffffffu) { num>>=1; den>>=1; }
    if(den==0u) return 0;
    return saturn::core::math3d::div_s64_s32(
        static_cast<int64_t>(num<<16),static_cast<int32_t>(den));
}

/* Screen corner of a clipped vertex: project_native's math on the clip
 * coordinates already formed here, so the result is bit-identical to
 * projecting the piece again. */
void side_screen(const SideVertex& v,int16_t w,int16_t h,int16_t* x,int16_t* y) {
    using saturn::core::render3d::project_axis;
    *x=project_axis(v.x,w,v.w);
    *y=project_axis(v.y,-static_cast<int32_t>(h),v.w);
}

/* When `screen` is non-null and every output corner is in front of the
 * camera, also writes each piece's projection for a (w x h) screen and sets
 * *projected, sparing the caller a second transform of the same corners. */
uint8_t side_clip_piece(const sat_indexed_solid_render3d_t* p,const sat_quad3_t& piece,
                        sat_quad3_t out[8],sat_quad2_t* screen=nullptr,
                        int16_t screen_w=0,int16_t screen_h=0,bool* projected=nullptr) {
    SideVertex poly[12];
    uint8_t n=0u;
    bool outside=false;
    /* Bit k: some corner lies outside plane k. A plane every corner is inside
     * also holds every later cut point (they stay in the corners' convex
     * hull), so only these planes ever need a pass. */
    uint8_t cut_planes=0u;
    if(projected) *projected=false;
    for(uint8_t i=0u;i<4u;++i) {
        const sat_vec3_t& v=piece.v[i];
        if(i==3u && v.x==piece.v[2].x && v.y==piece.v[2].y && v.z==piece.v[2].z) break;
        poly[n]=side_vertex(p,v);
        if(poly[n].w<=0) { out[0]=piece; return 1u; }
        /* side_distance(k) < 0 for some k, as one bound per axis. */
        const int64_t limit=static_cast<int64_t>(poly[n].w)*(2*kSideBound);
        const int64_t sx=static_cast<int64_t>(poly[n].x)*static_cast<int32_t>(p->width);
        const int64_t sy=static_cast<int64_t>(poly[n].y)*static_cast<int32_t>(p->height);
        if(sx>limit) cut_planes|=1u;
        if(-sx>limit) cut_planes|=2u;
        if(sy>limit) cut_planes|=4u;
        if(-sy>limit) cut_planes|=8u;
        ++n;
    }
    outside=cut_planes!=0u;
    if(!outside) {
        out[0]=piece;
        if(screen) {
            for(uint8_t i=0u;i<n;++i)
                side_screen(poly[i],screen_w,screen_h,&screen[0].x[i],&screen[0].y[i]);
            if(n==3u) { screen[0].x[3]=screen[0].x[2]; screen[0].y[3]=screen[0].y[2]; }
            *projected=true;
        }
        return 1u;
    }
    for(uint8_t k=0u;k<4u && n>=3u;++k) {
        if(!(cut_planes&(1u<<k))) continue;
        SideVertex next[12];
        uint8_t m=0u;
        SideVertex prev=poly[n-1u];
        int64_t prev_d=side_distance(p,prev,k);
        for(uint8_t i=0u;i<n;++i) {
            const SideVertex cur=poly[i];
            const int64_t d=side_distance(p,cur,k);
            if((prev_d>=0)!=(d>=0)) {
                /* 16.16 fraction: the distances are large enough that
                 * multiplying them by a coordinate span would overflow. */
                const int64_t t=side_fraction(prev_d,d);
                sat_vec3_t q;
                q.x=static_cast<sat_fx16_t>(prev.p.x+(((static_cast<int64_t>(cur.p.x)-prev.p.x)*t)>>16));
                q.y=static_cast<sat_fx16_t>(prev.p.y+(((static_cast<int64_t>(cur.p.y)-prev.p.y)*t)>>16));
                q.z=static_cast<sat_fx16_t>(prev.p.z+(((static_cast<int64_t>(cur.p.z)-prev.p.z)*t)>>16));
                if(m<12u) next[m++]=side_vertex(p,q);
            }
            if(d>=0 && m<12u) next[m++]=cur;
            prev=cur;prev_d=d;
        }
        for(uint8_t i=0u;i<m;++i) poly[i]=next[i];
        n=m;
    }
    if(n<3u) return 0u;
    const uint8_t count=static_cast<uint8_t>(n-2u>8u?8u:n-2u);
    for(uint8_t i=0u;i<count;++i) {
        out[i].v[0]=poly[0].p;
        out[i].v[1]=poly[i+1u].p;
        out[i].v[2]=poly[i+2u].p;
        out[i].v[3]=poly[i+2u].p;
    }
    if(screen) {
        const uint8_t used=static_cast<uint8_t>(count+2u);
        bool front=true;
        for(uint8_t i=0u;i<used;++i) if(poly[i].w<=0) front=false;
        if(front) {
            int16_t sx[10],sy[10];
            for(uint8_t i=0u;i<used;++i) side_screen(poly[i],screen_w,screen_h,&sx[i],&sy[i]);
            for(uint8_t i=0u;i<count;++i) {
                screen[i].x[0]=sx[0];      screen[i].y[0]=sy[0];
                screen[i].x[1]=sx[i+1u];   screen[i].y[1]=sy[i+1u];
                screen[i].x[2]=sx[i+2u];   screen[i].y[2]=sy[i+2u];
                screen[i].x[3]=sx[i+2u];   screen[i].y[3]=sy[i+2u];
            }
            *projected=true;
        }
    }
    return count;
}

/* Near clip, project and screen clip one world quad, handing every visible
 * piece to draw(near_piece, projected_near_piece, visible_piece). A piece the
 * projector or a draw call reports as UNSUPPORTED is skipped; any other
 * error stops the quad. */
template <typename Draw>
sat_result_t for_each_visible_piece(const sat_quad3_t* quad,
                                    const sat_indexed_solid_render3d_t* p,
                                    Draw draw) {
    sat_quad3_t pieces[4];
    uint8_t piece_count=0u;
    sat_result_t st=sat_clip_quad_near(
        quad,&p->eye,&p->forward,p->near_depth,pieces,&piece_count);
    if(st!=SAT_OK) return st;
    const bool reuse=saturn::core::g_state.initialized;
    for(uint8_t near_piece=0u;near_piece<piece_count;++near_piece) {
        sat_quad3_t boxed[8];
        sat_quad2_t boxed_screen[8];
        bool boxed_projected=false;
        const uint8_t boxed_count=side_clip_piece(p,pieces[near_piece],boxed,
            reuse?boxed_screen:nullptr,static_cast<int16_t>(p->width),
            static_cast<int16_t>(p->height),&boxed_projected);
        for(uint8_t b=0u;b<boxed_count;++b) {
            const sat_quad3_t& piece=boxed[b];
            sat_quad2_t projected;
            sat_quad2_t visible[6];
            uint8_t visible_count=0u;
            if(boxed_projected) projected=boxed_screen[b];
            else {
                st=project_for(*p,piece,&projected);
                if(st==SAT_ERR_UNSUPPORTED) continue;
                if(st!=SAT_OK) return st;
            }
            st=sat_clip_quad_screen(&projected,p->width,p->height,visible,
                                    &visible_count);
            if(st==SAT_ERR_UNSUPPORTED) continue;
            if(st!=SAT_OK) return st;
            for(uint8_t i=0u;i<visible_count;++i) {
                st=draw(piece,projected,visible[i]);
                if(st!=SAT_OK && st!=SAT_ERR_UNSUPPORTED) return st;
            }
        }
    }
    return SAT_OK;
}

uint32_t face_depth(const sat_quad3_t& quad,
                    const sat_indexed_solid_mesh3d_draw_t& draw) {
    int64_t sx=0, sy=0, sz=0;
    for (uint8_t v=0u;v<4u;++v) {
        sx+=quad.v[v].x;
        sy+=quad.v[v].y;
        sz+=quad.v[v].z;
    }
    /* Translate the LOCAL face center only once; use 64-bit accumulation
     * before reducing to a bounded 16.16 camera-forward painter key. */
    const int64_t dx=sx/4 + draw.position.x - draw.render.eye.x;
    const int64_t dy=sy/4 + draw.position.y - draw.render.eye.y;
    const int64_t dz=sz/4 + draw.position.z - draw.render.eye.z;
    const int64_t depth=((dx*draw.render.forward.x)>>16) +
                        ((dy*draw.render.forward.y)>>16) +
                        ((dz*draw.render.forward.z)>>16);
    if(depth<=0) return 0u;
    return depth>0xFFFFFFFFLL ? 0xFFFFFFFFu : static_cast<uint32_t>(depth);
}

} // namespace

extern "C" sat_result_t sat_draw_indexed_solid_quad3(
    const sat_quad3_t* quad, const sat_indexed_solid_render3d_t* p,
    const sat_vdp1_texture_t* texture
) {
    if (quad==nullptr || texture==nullptr || !valid_render(p))
        return SAT_REFUSE_HERE(SAT_ERR_INVALID_ARG);
    sat_result_t queued;
    if (captured(quad,SAT_SCENE3D_INDEXED_SOLID,0u,texture,nullptr,
                 p->color_calc_slot,nullptr,&queued,p->sprite_flags))
        return queued;
    return for_each_visible_piece(quad,p,[&](const sat_quad3_t&,const sat_quad2_t&,
                                             const sat_quad2_t& piece) {
        sat_distorted_sprite_cmd_t cmd={};
        cmd.flags=p->sprite_flags;
        for(uint8_t v=0u;v<4u;++v) {
            cmd.x[v]=piece.x[v];
            cmd.y[v]=piece.y[v];
        }
        cmd.texture=texture;
        return p->color_calc_slot==SAT_INDEXED_SOLID_OPAQUE
            ? sat_draw_sprite_distorted(&cmd)
            : sat_draw_sprite_distorted_color_calc(&cmd,p->color_calc_slot);
    });
}

extern "C" sat_result_t sat_draw_polygon_quad3(
    const sat_quad3_t* quad, const sat_indexed_solid_render3d_t* p,
    uint16_t rgb555
) {
    return sat_draw_polygon_quad3_effects(quad,p,rgb555,0u);
}

extern "C" sat_result_t sat_draw_polygon_quad3_effects(
    const sat_quad3_t* quad, const sat_indexed_solid_render3d_t* p,
    uint16_t rgb555, uint16_t flags
) {
    if (quad==nullptr || !valid_camera(p))
        return SAT_ERR_INVALID_ARG;
    const sat_result_t effects=saturn::core::validate_polygon_effects(rgb555,flags);
    if (effects!=SAT_OK) return effects;
    sat_result_t queued;
    if (captured(quad,SAT_SCENE3D_RGB,rgb555,nullptr,nullptr,
                 SAT_INDEXED_SOLID_OPAQUE,nullptr,&queued,flags))
        return queued;
    /* A wall beside or behind the camera costs four transforms, not a clip. */
    if(outside_screen(p,*quad)) return SAT_OK;
    return for_each_visible_piece(quad,p,[rgb555,flags](
        const sat_quad3_t&,const sat_quad2_t&,const sat_quad2_t& piece) {
        return sat_draw_quad2_polygon_effects(&piece,rgb555,flags);
    });
}

namespace {

struct Point2 { int64_t x, y; };

int64_t area2(Point2 a, Point2 b, Point2 c) {
    return (b.x-a.x)*(c.y-a.y)-(b.y-a.y)*(c.x-a.x);
}

/* One RGB555 Gouraud channel (5 bits at `shift`), weighted by w[] / total. */
uint16_t blend_channel(const uint16_t g[3], const int64_t w[3], int64_t total,
                       uint32_t shift) {
    int64_t sum=0;
    for (int k=0;k<3;++k) sum+=w[k]*static_cast<int64_t>((g[k]>>shift)&0x1Fu);
    int64_t value=(sum+total/2)/total;
    if (value<0) value=0;
    if (value>31) value=31;
    return static_cast<uint16_t>(value<<shift);
}

/* Gouraud value at p inside the quad corner[0..3] carrying g[0..3]: the
 * barycentric blend in whichever of triangles (0,1,2) / (0,2,3) holds p
 * (clip points lie on the quad or its edges). Outside both by rounding,
 * the nearer triangle's clamped weights are used. */
uint16_t blend_gouraud(const Point2 corner[4], const uint16_t g[4], Point2 p) {
    static const int kTri[2][3]={{0,1,2},{0,2,3}};
    int best=-1;
    int64_t best_w[3]={0,0,0}, best_total=0, best_deficit=INT64_MAX;
    for (int t=0;t<2;++t) {
        const Point2 a=corner[kTri[t][0]], b=corner[kTri[t][1]], c=corner[kTri[t][2]];
        int64_t total=area2(a,b,c);
        if (total==0) continue;
        int64_t w[3]={area2(p,b,c),area2(a,p,c),area2(a,b,p)};
        if (total<0) { total=-total; for (int k=0;k<3;++k) w[k]=-w[k]; }
        int64_t deficit=0;
        for (int k=0;k<3;++k) if (w[k]<0) { deficit-=w[k]; w[k]=0; }
        if (deficit<best_deficit) {
            best=t; best_deficit=deficit; best_total=w[0]+w[1]+w[2];
            for (int k=0;k<3;++k) best_w[k]=w[k];
        }
    }
    if (best<0 || best_total==0) return g[0];
    const uint16_t tri[3]={g[kTri[best][0]],g[kTri[best][1]],g[kTri[best][2]]};
    return static_cast<uint16_t>((g[0]&0x8000u) |
        blend_channel(tri,best_w,best_total,0u) |
        blend_channel(tri,best_w,best_total,5u) |
        blend_channel(tri,best_w,best_total,10u));
}

/* The axis to drop to see the quad face-on: its largest normal component,
 * computed in 1/256-unit steps so the products stay inside 64 bits. */
int dominant_axis(const sat_quad3_t& q) {
    const int64_t ax=(q.v[1].x-static_cast<int64_t>(q.v[0].x))>>8;
    const int64_t ay=(q.v[1].y-static_cast<int64_t>(q.v[0].y))>>8;
    const int64_t az=(q.v[1].z-static_cast<int64_t>(q.v[0].z))>>8;
    const int64_t bx=(q.v[2].x-static_cast<int64_t>(q.v[0].x))>>8;
    const int64_t by=(q.v[2].y-static_cast<int64_t>(q.v[0].y))>>8;
    const int64_t bz=(q.v[2].z-static_cast<int64_t>(q.v[0].z))>>8;
    const int64_t nx=ay*bz-az*by, ny=az*bx-ax*bz, nz=ax*by-ay*bx;
    const int64_t mx=nx<0?-nx:nx, my=ny<0?-ny:ny, mz=nz<0?-nz:nz;
    return (mx>=my && mx>=mz)?0:(my>=mz)?1:2;
}

Point2 flat_point(const sat_vec3_t& v, int drop) {
    const int64_t x=static_cast<int64_t>(v.x)>>8, y=static_cast<int64_t>(v.y)>>8,
                  z=static_cast<int64_t>(v.z)>>8;
    return drop==0 ? Point2{y,z} : drop==1 ? Point2{x,z} : Point2{x,y};
}

} // namespace

extern "C" sat_result_t sat_draw_polygon_quad3_gouraud(
    const sat_quad3_t* quad, const sat_indexed_solid_render3d_t* p,
    uint16_t rgb555, const uint16_t gouraud[4]
) {
    return sat_draw_polygon_quad3_gouraud_effects(quad,p,rgb555,gouraud,0u);
}

extern "C" sat_result_t sat_draw_polygon_quad3_gouraud_effects(
    const sat_quad3_t* quad, const sat_indexed_solid_render3d_t* p,
    uint16_t rgb555, const uint16_t gouraud[4], uint16_t flags
) {
    if (quad==nullptr || gouraud==nullptr || !valid_camera(p))
        return SAT_ERR_INVALID_ARG;
    const sat_result_t effects=saturn::core::validate_polygon_effects(rgb555,flags);
    if (effects!=SAT_OK) return effects;
    sat_result_t queued;
    if (captured(quad,SAT_SCENE3D_RGB,rgb555,nullptr,nullptr,
                 SAT_INDEXED_SOLID_OPAQUE,gouraud,&queued,flags))
        return queued;
    if(outside_screen(p,*quad)) return SAT_OK;
    const int drop=dominant_axis(*quad);
    Point2 original[4];
    for (int k=0;k<4;++k) original[k]=flat_point(quad->v[k],drop);
    return for_each_visible_piece(quad,p,[&](const sat_quad3_t& near_piece,
                                             const sat_quad2_t& projected,
                                             const sat_quad2_t& piece) {
        // Colours at the near-clipped corners, interpolated in the quad's
        // own plane; then at the screen-clipped corners, in screen space,
        // which is how the VDP1 interpolates Gouraud anyway.
        uint16_t near_g[4];
        for (int k=0;k<4;++k)
            near_g[k]=blend_gouraud(original,gouraud,flat_point(near_piece.v[k],drop));
        Point2 screen[4];
        for (int k=0;k<4;++k) screen[k]=Point2{projected.x[k],projected.y[k]};
        uint16_t piece_g[4];
        for (int k=0;k<4;++k)
            piece_g[k]=blend_gouraud(screen,near_g,Point2{piece.x[k],piece.y[k]});
        return sat_draw_quad2_polygon_gouraud_effects(&piece,rgb555,piece_g,flags);
    });
}

namespace {

void box_face(sat_quad3_t* out,
              const sat_vec3_t& a,const sat_vec3_t& b,
              const sat_vec3_t& c,const sat_vec3_t& d) {
    out->v[0]=a;
    out->v[1]=b;
    out->v[2]=c;
    out->v[3]=d;
}

/* Validate EVERY arithmetic result before drawing any face; a half extent
 * near INT32_MAX must never wrap a solid into the opposite side of space. */
bool box_axis(sat_fx16_t center,sat_fx16_t half,
              sat_fx16_t* low,sat_fx16_t* high) {
    if(half<=0) return false;
    const int64_t lo=static_cast<int64_t>(center)-half;
    const int64_t hi=static_cast<int64_t>(center)+half;
    if(lo<INT32_MIN || hi>INT32_MAX) return false;
    *low=static_cast<sat_fx16_t>(lo);
    *high=static_cast<sat_fx16_t>(hi);
    return true;
}
} // namespace

extern "C" sat_result_t sat_indexed_box3_faces(
    const sat_indexed_box3_t* box, const sat_vec3_t* eye,
    sat_quad3_t out_faces[3],
    const sat_vdp1_texture_t* out_materials[3],
    uint8_t* out_count
) {
    if (out_count) *out_count=0u;
    if (!box || !eye || !out_faces || !out_materials || !out_count ||
        !box->top_material || !box->x_material || !box->z_material)
        return SAT_ERR_INVALID_ARG;
    sat_fx16_t lx,rx,bottom,top,bz,fz;
    const int64_t cy=static_cast<int64_t>(box->top_center.y)-box->half_extents.y;
    if (cy<INT32_MIN || cy>INT32_MAX ||
        !box_axis(box->top_center.x,box->half_extents.x,&lx,&rx) ||
        !box_axis(static_cast<sat_fx16_t>(cy),box->half_extents.y,&bottom,&top) ||
        !box_axis(box->top_center.z,box->half_extents.z,&bz,&fz))
        return SAT_ERR_INVALID_ARG;
    if (eye->x>box->top_center.x)
        box_face(&out_faces[0],{rx,top,bz},{rx,top,fz},{rx,bottom,fz},{rx,bottom,bz});
    else
        box_face(&out_faces[0],{lx,top,fz},{lx,top,bz},{lx,bottom,bz},{lx,bottom,fz});
    out_materials[0]=box->x_material;
    if (eye->z>box->top_center.z)
        box_face(&out_faces[1],{rx,top,fz},{lx,top,fz},{lx,bottom,fz},{rx,bottom,fz});
    else
        box_face(&out_faces[1],{lx,top,bz},{rx,top,bz},{rx,bottom,bz},{lx,bottom,bz});
    out_materials[1]=box->z_material;
    *out_count=2u;
    if (eye->y>top) {
        box_face(&out_faces[2],{lx,top,bz},{rx,top,bz},{rx,top,fz},{lx,top,fz});
        out_materials[2]=box->top_material;
        *out_count=3u;
    }
    return SAT_OK;
}

extern "C" sat_result_t sat_draw_indexed_box3(
    const sat_indexed_box3_t* box,
    const sat_indexed_solid_render3d_t* p
) {
    if (!valid_render(p)) return SAT_REFUSE_HERE(SAT_ERR_INVALID_ARG);
    sat_quad3_t faces[3]={};
    const sat_vdp1_texture_t* materials[3]={};
    uint8_t count=0u;
    const sat_result_t st=sat_indexed_box3_faces(box,&p->eye,faces,materials,&count);
    if (st!=SAT_OK) return st;
    for (uint8_t face=0;face<count;++face) {
        const sat_result_t drawn=sat_draw_indexed_solid_quad3(
            &faces[face],p,materials[face]);
        if (drawn!=SAT_OK) return drawn;
    }
    return SAT_OK;
}

/* A solid fallback cannot carry the VDP2 ratio slot of the sprite it stands
 * in for (RGB materials have no indexed selector), so a face drawn through a
 * ratio slot uses the VDP1 half-transparent blend instead. A mesh sprite
 * keeps its mesh. Without this, a translucent surface that comes too close to
 * the camera turns into an opaque slab. */
static uint16_t fallback_effects(const sat_indexed_solid_render3d_t* p) {
    uint16_t flags=p->sprite_flags&(SAT_SPRITE_FLAG_MESH|SAT_SPRITE_FLAG_HALF_TRANSPARENT);
    if(p->color_calc_slot<8u) flags|=SAT_SPRITE_FLAG_HALF_TRANSPARENT;
    return flags;
}

/* The near-clipped solid fallback of a textured face whose corners all clear
 * the near plane. The near clip returns such a quad unchanged, so its single
 * piece is the sprite's own projection: screen clip and draw that directly,
 * exactly as sat_draw_polygon_quad3 would after repeating both steps. */
static sat_result_t draw_projected_fallback(
    const sat_quad2_t& projected, const sat_indexed_solid_render3d_t* p,
    uint16_t rgb555
) {
    const uint16_t flags=fallback_effects(p);
    sat_result_t st=saturn::core::validate_polygon_effects(rgb555,flags);
    if(st!=SAT_OK) return st;
    sat_quad2_t visible[6];
    uint8_t visible_count=0u;
    st=sat_clip_quad_screen(&projected,p->width,p->height,visible,&visible_count);
    if(st==SAT_ERR_UNSUPPORTED) return SAT_OK;
    if(st!=SAT_OK) return st;
    for(uint8_t i=0u;i<visible_count;++i) {
        st=sat_draw_quad2_polygon_effects(&visible[i],rgb555,flags);
        if(st!=SAT_OK && st!=SAT_ERR_UNSUPPORTED) return st;
    }
    return SAT_OK;
}

/* fallback_rgb555 != 0 draws that solid colour, near clipped, whenever the
 * sprite cannot be drawn whole; it shares the sprite's depth test and
 * projection instead of recomputing them in sat_draw_polygon_quad3. */
static sat_result_t draw_textured_quad(
    const sat_quad3_t* quad, const sat_indexed_solid_render3d_t* p,
    const sat_vdp1_texture_t* texture, uint8_t* out_drawn,const uint16_t* gouraud,
    uint16_t fallback_rgb555=0u
) {
    if(out_drawn!=nullptr) *out_drawn=0u;
    if(quad==nullptr || texture==nullptr || !valid_render(p) ||
       p->width<2u || p->height<2u || p->width>2048u || p->height>2048u)
        return SAT_REFUSE_HERE(SAT_ERR_INVALID_ARG);
    sat_result_t queued;
    if(captured(quad,SAT_SCENE3D_INDEXED_TEXTURED,0u,texture,nullptr,
                p->color_calc_slot,gouraud,&queued,p->sprite_flags)) {
        if(queued==SAT_OK && out_drawn!=nullptr) *out_drawn=1u;
        return queued;
    }

    /* A distorted VDP1 sprite carries no independent UVs at its corners.
     * In particular, one "clipped" triangle may still have a count of one,
     * but it is NOT the source quad. Test each ORIGINAL corner instead. */
    for(uint8_t i=0u;i<4u;++i) {
        const sat_vec3_t& v=quad->v[i];
        const int64_t dx=static_cast<int64_t>(v.x)-p->eye.x;
        const int64_t dy=static_cast<int64_t>(v.y)-p->eye.y;
        const int64_t dz=static_cast<int64_t>(v.z)-p->eye.z;
        const int64_t depth=(dx*p->forward.x+dy*p->forward.y+
                             dz*p->forward.z)/SAT_FX16_ONE;
        if(depth < p->near_depth)
            return fallback_rgb555 ? sat_draw_polygon_quad3_effects(quad,p,fallback_rgb555,fallback_effects(p)) : SAT_OK;
    }

    sat_quad2_t projected;
    const sat_result_t proj=project_for(*p,*quad,&projected);
    if(proj==SAT_ERR_UNSUPPORTED)
        return fallback_rgb555 ? saturn::core::validate_polygon_effects(fallback_rgb555,fallback_effects(p)) : SAT_OK;
    if(proj!=SAT_OK) return proj;
    /* Partly off-screen is fine: the VDP1 system clipping trims the sprite.
     * Only a corner so far out that projection would clamp it, or a sprite
     * stretched well past the screen, is handed back to the caller. */
    for(uint8_t i=0u;i<4u;++i) {
        if(!saturn::core::render3d::coord_drawable(
               projected.x[i],projected.y[i],p->width,p->height))
            return fallback_rgb555 ? draw_projected_fallback(projected,p,fallback_rgb555) : SAT_OK;
    }

    sat_distorted_sprite_cmd_t cmd={};
    cmd.flags=p->sprite_flags;
    for(uint8_t i=0u;i<4u;++i) {
        cmd.x[i]=projected.x[i];
        cmd.y[i]=projected.y[i];
    }
    cmd.texture=texture;
    const sat_result_t st=gouraud?sat_draw_sprite_distorted_gouraud(&cmd,gouraud):p->color_calc_slot==SAT_INDEXED_SOLID_OPAQUE
        ? sat_draw_sprite_distorted(&cmd)
        : sat_draw_sprite_distorted_color_calc(&cmd,p->color_calc_slot);
    if(st==SAT_OK && out_drawn!=nullptr) *out_drawn=1u;
    return st;
}
extern "C" sat_result_t sat_draw_indexed_textured_quad3(const sat_quad3_t* quad,
    const sat_indexed_solid_render3d_t* p,const sat_vdp1_texture_t* texture,uint8_t* out_drawn) {
    return draw_textured_quad(quad,p,texture,out_drawn,nullptr);
}
extern "C" sat_result_t sat_draw_indexed_textured_quad3_gouraud(const sat_quad3_t* quad,
    const sat_indexed_solid_render3d_t* p,const sat_vdp1_texture_t* texture,
    const uint16_t gouraud[4],uint8_t* out_drawn) {
    if(out_drawn)*out_drawn=0;
    if(!gouraud || !texture || texture->format!=SAT_VDP1_TEXTURE_LUT4 ||
       !p || p->color_calc_slot!=SAT_INDEXED_SOLID_OPAQUE)return SAT_ERR_INVALID_ARG;
    return draw_textured_quad(quad,p,texture,out_drawn,gouraud);
}

sat_result_t saturn::graphics::scene3d::draw_textured_quad_or_solid(
    const sat_quad3_t& quad, const sat_indexed_solid_render3d_t& p,
    const sat_vdp1_texture_t* texture, const uint16_t* gouraud, uint16_t fallback_rgb555) {
    uint8_t drawn=0u;
    if(gouraud && (!texture || texture->format!=SAT_VDP1_TEXTURE_LUT4 ||
                   p.color_calc_slot!=SAT_INDEXED_SOLID_OPAQUE))
        return SAT_ERR_INVALID_ARG;
    return draw_textured_quad(&quad,&p,texture,&drawn,gouraud,fallback_rgb555);
}

namespace {
inline sat_vec3_t tile_midpoint(const sat_vec3_t& a,const sat_vec3_t& b) {
    return sat_vec3_t{
        static_cast<sat_fx16_t>((static_cast<int64_t>(a.x)+b.x)/2),
        static_cast<sat_fx16_t>((static_cast<int64_t>(a.y)+b.y)/2),
        static_cast<sat_fx16_t>((static_cast<int64_t>(a.z)+b.z)/2)
    };
}
inline sat_vec3_t tile_center(const sat_quad3_t& q) {
    return tile_midpoint(
        tile_midpoint(q.v[0],q.v[2]),
        tile_midpoint(q.v[1],q.v[3]));
}
inline bool valid_grid(uint8_t grid) {
    return grid==2u || grid==4u || grid==8u;
}
inline const sat_vdp1_texture_t* tiled_cell(
    const sat_indexed_tiled_quad3_t& regions,uint8_t cell) {
    return regions.grid==0u ? regions.tiles[cell] : &regions.cells[cell];
}
inline bool valid_tiled_regions(const sat_indexed_tiled_quad3_t* regions) {
    if(regions==nullptr || regions->full==nullptr ||
       regions->full->valid==0u ||
       (regions->grid!=0u && (!valid_grid(regions->grid) ||
                              regions->cells==nullptr)))
        return false;
    const sat_vdp1_texture_t& whole=*regions->full;
    const uint8_t n=regions->grid==0u ? 2u : regions->grid;
    if(whole.width==0u || whole.width%(8u*n)!=0u ||
       whole.height<n || whole.height%n!=0u)
        return false;
    for(uint8_t i=0u;i<n*n;++i) {
        const sat_vdp1_texture_t* tile=tiled_cell(*regions,i);
        if(tile==nullptr || tile->valid==0u ||
           tile->width!=whole.width/n ||
           tile->height!=whole.height/n ||
           tile->palette!=whole.palette)
            return false;
    }
    return true;
}

/* Point (col/n, row/n) of the bilinear patch over quad corners TL, TR, BR,
 * BL. Shared cell edges evaluate the same (col,row), so cells tile without
 * cracks. */
template<unsigned n>
sat_vec3_t grid_point(const sat_quad3_t& q,uint8_t col,uint8_t row) {
    /* Form the weights once for all axes. Each fits in a word, so even
     * at the limits of Q16.16 the SH-2 needs only 32x32 products. */
    const int32_t a=(n-col)*(n-row),b=col*(n-row),c=col*row,d=(n-col)*row;
    auto axis=[&](sat_fx16_t tl,sat_fx16_t tr,sat_fx16_t br,sat_fx16_t bl) {
        const int64_t sum=static_cast<int64_t>(tl)*a+static_cast<int64_t>(tr)*b+
                          static_cast<int64_t>(br)*c+static_cast<int64_t>(bl)*d;
        return static_cast<sat_fx16_t>(sum/(n*n));
    };
    return sat_vec3_t{
        axis(q.v[0].x,q.v[1].x,q.v[2].x,q.v[3].x),
        axis(q.v[0].y,q.v[1].y,q.v[2].y,q.v[3].y),
        axis(q.v[0].z,q.v[1].z,q.v[2].z,q.v[3].z)};
}

sat_vec3_t grid_point(const sat_quad3_t& q,uint8_t n,uint8_t col,uint8_t row) {
    if(n==8u) return grid_point<8>(q,col,row);
    if(n==4u) return grid_point<4>(q,col,row);
    return grid_point<2>(q,col,row);
}

/* A grid of n x n cells shares (n+1)^2 corners; each corner's point, near
 * test and (on the configured screen) projection is formed once instead of
 * once per cell that touches it. Every cell then goes exactly the way
 * sat_draw_indexed_textured_quad3 would take it: dropped when a corner is
 * inside the near plane, not projectable or out of drawable range, otherwise
 * one distorted sprite; a cell that is not drawn gets its solid fill. */
sat_result_t draw_tiled_grid(const sat_quad3_t& quad,const sat_indexed_solid_render3d_t* p,
                             const sat_indexed_tiled_quad3_t& regions,uint8_t n,bool fill,
                             uint8_t* out_submitted) {
    enum : uint8_t {kUnknown=0u,kProjected=1u,kUnprojectable=2u};
    constexpr uint8_t kMaxPoints=81u;
    const uint8_t side=static_cast<uint8_t>(n+1u);
    sat_vec3_t point[kMaxPoints];
    uint8_t in_front[kMaxPoints];
    int16_t px[kMaxPoints],py[kMaxPoints];
    uint8_t state[kMaxPoints];
    for(uint8_t row=0u;row<side;++row) for(uint8_t col=0u;col<side;++col) {
        const uint8_t k=static_cast<uint8_t>(row*side+col);
        const sat_vec3_t v=grid_point(quad,n,col,row);
        point[k]=v;
        const int64_t dx=static_cast<int64_t>(v.x)-p->eye.x;
        const int64_t dy=static_cast<int64_t>(v.y)-p->eye.y;
        const int64_t dz=static_cast<int64_t>(v.z)-p->eye.z;
        const int64_t depth=(dx*p->forward.x+dy*p->forward.y+dz*p->forward.z)/SAT_FX16_ONE;
        in_front[k]=depth>=p->near_depth;
        state[k]=kUnknown;
    }
    const bool shared_projection=saturn::core::g_state.initialized;
    for(uint8_t i=0u;i<n*n;++i) {
        const uint8_t row=static_cast<uint8_t>(i>>(n==8u?3u:n==4u?2u:1u));
        const uint8_t col=static_cast<uint8_t>(i&(n-1u));
        const uint8_t corner[4]={
            static_cast<uint8_t>(row*side+col),
            static_cast<uint8_t>(row*side+col+1u),
            static_cast<uint8_t>((row+1u)*side+col+1u),
            static_cast<uint8_t>((row+1u)*side+col)};
        /* A cell wholly behind the near plane has no clipped fill either. */
        if(!in_front[corner[0]] && !in_front[corner[1]] &&
           !in_front[corner[2]] && !in_front[corner[3]]) continue;
        const sat_vdp1_texture_t* texture=tiled_cell(regions,i);
        bool drawn=false;
        bool visible=in_front[corner[0]] && in_front[corner[1]] &&
                     in_front[corner[2]] && in_front[corner[3]];
        sat_quad2_t projected;
        if(visible && shared_projection) {
            for(uint8_t c=0u;c<4u && visible;++c) {
                const uint8_t k=corner[c];
                if(state[k]==kUnknown)
                    state[k]=saturn::core::render3d::project_native(
                        p->view_proj->m,point[k].x,point[k].y,point[k].z,
                        static_cast<int16_t>(p->width),static_cast<int16_t>(p->height),
                        &px[k],&py[k]) ? kProjected : kUnprojectable;
                if(state[k]!=kProjected) visible=false;
                else { projected.x[c]=px[k]; projected.y[c]=py[k]; }
            }
        } else if(visible) {
            const sat_quad3_t cell={{point[corner[0]],point[corner[1]],
                                     point[corner[2]],point[corner[3]]}};
            const sat_result_t proj=project_for(*p,cell,&projected);
            if(proj==SAT_ERR_UNSUPPORTED) visible=false;
            else if(proj!=SAT_OK) return proj;
        }
        for(uint8_t c=0u;c<4u && visible;++c)
            if(!saturn::core::render3d::coord_drawable(
                   projected.x[c],projected.y[c],p->width,p->height))
                visible=false;
        if(visible) {
            sat_distorted_sprite_cmd_t cmd={};
            cmd.flags=p->sprite_flags;
            for(uint8_t c=0u;c<4u;++c) { cmd.x[c]=projected.x[c]; cmd.y[c]=projected.y[c]; }
            cmd.texture=texture;
            const sat_result_t st=p->color_calc_slot==SAT_INDEXED_SOLID_OPAQUE
                ? sat_draw_sprite_distorted(&cmd)
                : sat_draw_sprite_distorted_color_calc(&cmd,p->color_calc_slot);
            if(st!=SAT_OK) return st;
            drawn=true;
            if(out_submitted!=nullptr) *out_submitted=static_cast<uint8_t>(*out_submitted+1u);
        }
        if(!drawn && fill && regions.cell_rgb555[i]!=0u) {
            const sat_quad3_t cell={{point[corner[0]],point[corner[1]],
                                     point[corner[2]],point[corner[3]]}};
            const sat_result_t st=sat_draw_polygon_quad3(&cell,p,regions.cell_rgb555[i]);
            if(st!=SAT_OK) return st;
        }
    }
    return SAT_OK;
}
}

extern "C" sat_result_t sat_upload_indexed8_quadrants(
    const uint8_t* pixels,uint16_t width,uint16_t height,
    uint16_t source_pitch,uint16_t palette_bank,
    sat_vdp1_texture_t tiles[4],uint8_t* scratch,
    uint32_t scratch_capacity
) {
    if(pixels==nullptr || tiles==nullptr || scratch==nullptr ||
       width<16u || width>504u || (width&15u)!=0u ||
       height<2u || height>254u || (height&1u)!=0u ||
       source_pitch<width)
        return SAT_ERR_INVALID_ARG;
    const uint16_t tile_w=static_cast<uint16_t>(width/2u);
    const uint16_t tile_h=static_cast<uint16_t>(height/2u);
    const uint32_t tile_bytes=static_cast<uint32_t>(tile_w)*tile_h;
    if(scratch_capacity<tile_bytes) return SAT_ERR_CAPACITY;
    for(uint8_t row=0u;row<2u;++row) for(uint8_t col=0u;col<2u;++col) {
        for(uint16_t py=0u;py<tile_h;++py) for(uint16_t px=0u;px<tile_w;++px) {
            const uint32_t src_y=static_cast<uint32_t>(row)*tile_h+py;
            const uint32_t src_x=static_cast<uint32_t>(col)*tile_w+px;
            scratch[static_cast<uint32_t>(py)*tile_w+px]=
                pixels[src_y*source_pitch+src_x];
        }
        const uint8_t tile=static_cast<uint8_t>(row*2u+col);
        const sat_result_t st=sat_tex_upload_indexed8_pixels(
            &tiles[tile],scratch,tile_w,tile_h,palette_bank);
        if(st!=SAT_OK) return st;
    }
    return SAT_OK;
}

extern "C" sat_result_t sat_draw_indexed_tiled_quad3(
    const sat_quad3_t* quad,const sat_indexed_solid_render3d_t* params,
    const sat_indexed_tiled_quad3_t* regions,uint8_t* out_submitted
) {
    if(out_submitted!=nullptr) *out_submitted=0u;
    if(quad==nullptr || !valid_render(params) || !valid_tiled_regions(regions))
        return SAT_REFUSE_HERE(SAT_ERR_INVALID_ARG);
    sat_result_t queued;
    if(captured(quad,SAT_SCENE3D_INDEXED_TILED,0u,nullptr,regions,
                params->color_calc_slot,nullptr,&queued,params->sprite_flags)) {
        if(queued==SAT_OK && out_submitted!=nullptr) *out_submitted=1u;
        return queued;
    }
    uint8_t drawn=0u;
    sat_result_t st=sat_draw_indexed_textured_quad3(
        quad,params,regions->full,&drawn);
    if(st!=SAT_OK) return st;
    if(drawn!=0u) {
        if(out_submitted!=nullptr) *out_submitted=1u;
        return SAT_OK;
    }
    if(outside_screen(params,*quad)) return SAT_OK;

    /* UV regions correspond to these exact subdivision quads. Caller
     * must supply a planar affine surface for the intended texel mapping.
     * The 2x2 tiles[] keep their original midpoint split. */
    const uint8_t n=regions->grid==0u ? 2u : regions->grid;
    /* Opaque coverage and high-speed shrink do not change a solid fill.
     * A mesh or a colour calculation slot would change its appearance. */
    const bool fill=regions->cell_rgb555!=nullptr &&
                    params->color_calc_slot==SAT_INDEXED_SOLID_OPAQUE &&
                    (params->sprite_flags & SAT_SPRITE_FLAG_MESH)==0u;
    if(regions->grid!=0u)
        return draw_tiled_grid(*quad,params,*regions,n,fill,out_submitted);
    const sat_vec3_t ab=tile_midpoint(quad->v[0],quad->v[1]);
    const sat_vec3_t bc=tile_midpoint(quad->v[1],quad->v[2]);
    const sat_vec3_t cd=tile_midpoint(quad->v[2],quad->v[3]);
    const sat_vec3_t da=tile_midpoint(quad->v[3],quad->v[0]);
    const sat_vec3_t center=tile_center(*quad);
    const sat_quad3_t quadrant[4]={
        {{quad->v[0],ab,center,da}}, /* TL */
        {{ab,quad->v[1],bc,center}}, /* TR */
        {{da,center,cd,quad->v[3]}}, /* BL */
        {{center,bc,quad->v[2],cd}}  /* BR */
    };
    for(uint8_t i=0u;i<4u;++i) {
        const sat_quad3_t& cell=quadrant[i];
        drawn=0u;
        st=sat_draw_indexed_textured_quad3(
            &cell,params,tiled_cell(*regions,i),&drawn);
        if(st!=SAT_OK) return st;
        if(out_submitted!=nullptr)
            *out_submitted=static_cast<uint8_t>(*out_submitted+drawn);
        /* A cut cell: clip it as a solid of its average colour rather than
         * stretch its texture over the visible piece. */
        if(drawn==0u && fill && regions->cell_rgb555[i]!=0u) {
            st=sat_draw_polygon_quad3(&cell,params,regions->cell_rgb555[i]);
            if(st!=SAT_OK) return st;
        }
    }
    return SAT_OK;
}

extern "C" sat_result_t sat_upload_indexed8_grid(
    const uint8_t* pixels,uint16_t width,uint16_t height,
    uint16_t source_pitch,uint16_t palette_bank,uint8_t grid,
    sat_vdp1_texture_t* cells,uint8_t* scratch,uint32_t scratch_capacity,
    const uint16_t* palette_rgb555,uint16_t* out_cell_rgb555
) {
    if(pixels==nullptr || cells==nullptr || scratch==nullptr ||
       !valid_grid(grid) ||
       width==0u || width>504u || width%(8u*grid)!=0u ||
       height<grid || height>255u || height%grid!=0u ||
       source_pitch<width ||
       (out_cell_rgb555!=nullptr && palette_rgb555==nullptr))
        return SAT_ERR_INVALID_ARG;
    const uint16_t cell_w=static_cast<uint16_t>(width/grid);
    const uint16_t cell_h=static_cast<uint16_t>(height/grid);
    if(scratch_capacity<static_cast<uint32_t>(cell_w)*cell_h)
        return SAT_ERR_CAPACITY;
    for(uint8_t row=0u;row<grid;++row) for(uint8_t col=0u;col<grid;++col) {
        uint32_t sum[3]={0u,0u,0u},opaque=0u;
        for(uint16_t py=0u;py<cell_h;++py) for(uint16_t px=0u;px<cell_w;++px) {
            const uint8_t index=pixels[
                (static_cast<uint32_t>(row)*cell_h+py)*source_pitch+
                static_cast<uint32_t>(col)*cell_w+px];
            scratch[static_cast<uint32_t>(py)*cell_w+px]=index;
            if(out_cell_rgb555!=nullptr && index!=0u) {
                const uint16_t rgb=palette_rgb555[index];
                sum[0]+=rgb&0x1Fu;
                sum[1]+=(rgb>>5)&0x1Fu;
                sum[2]+=(rgb>>10)&0x1Fu;
                ++opaque;
            }
        }
        const uint8_t cell=static_cast<uint8_t>(row*grid+col);
        if(out_cell_rgb555!=nullptr) {
            out_cell_rgb555[cell]=opaque==0u ? 0u : static_cast<uint16_t>(
                0x8000u |
                ((sum[0]+opaque/2u)/opaque) |
                (((sum[1]+opaque/2u)/opaque)<<5) |
                (((sum[2]+opaque/2u)/opaque)<<10));
        }
        const sat_result_t st=sat_tex_upload_indexed8_pixels(
            &cells[cell],scratch,cell_w,cell_h,palette_bank);
        if(st!=SAT_OK) return st;
    }
    return SAT_OK;
}

extern "C" sat_result_t sat_draw_indexed_solid_mesh3(
    const sat_mesh_t* mesh,const sat_indexed_solid_mesh3d_draw_t* p
) {
    if(mesh==nullptr || p==nullptr || !valid_render(&p->render) ||
       mesh->vertices==nullptr || mesh->indices==nullptr ||
       (mesh->face_count!=0u &&
        (p->textures==nullptr || p->face_materials==nullptr ||
         p->depth==nullptr || p->order==nullptr)))
        return SAT_ERR_INVALID_ARG;
    /* Reject a malformed mesh or material table BEFORE emitting commands. */
    for(uint16_t face=0u;face<mesh->face_count;++face) {
        if(p->face_materials[face]>=p->texture_count)
            return SAT_ERR_INVALID_ARG;
        const uint16_t* ix=&mesh->indices[static_cast<uint32_t>(face)*4u];
        for(uint8_t v=0u;v<4u;++v) {
            if(ix[v]>=mesh->vertex_count) return SAT_ERR_INVALID_ARG;
        }
    }
    for(uint16_t face=0u;face<mesh->face_count;++face) {
        const uint16_t* ix=&mesh->indices[static_cast<uint32_t>(face)*4u];
        sat_quad3_t quad;
        for(uint8_t v=0u;v<4u;++v) quad.v[v]=mesh->vertices[ix[v]];
        p->depth[face]=face_depth(quad,*p);
        p->order[face]=face;
    }
    /* Use the same stable counting-bucket painter as the canonical scene.
     * depth[] is scratch and may be overwritten with bucket ids. This removes
     * the O(F log F) indirect heapsort from the low-level probe path without
     * adding storage: O(F + 1024), ascending source-face order inside a
     * quantized depth bucket. */
    const uint32_t ordered=saturn::core::render3d::paint_order_buckets(
        p->depth,mesh->face_count,p->order);
    for(uint32_t i=0u;i<ordered;++i) {
        const uint16_t face=p->order[i];
        const uint16_t* ix=&mesh->indices[static_cast<uint32_t>(face)*4u];
        sat_quad3_t quad;
        for(uint8_t v=0u;v<4u;++v) {
            quad.v[v]=mesh->vertices[ix[v]];
            quad.v[v].x+=p->position.x;
            quad.v[v].y+=p->position.y;
            quad.v[v].z+=p->position.z;
        }
        const sat_result_t st=sat_draw_indexed_solid_quad3(
            &quad,&p->render,&p->textures[p->face_materials[face]]);
        if(st!=SAT_OK && st!=SAT_ERR_UNSUPPORTED) return st;
    }
    return SAT_OK;
}

extern "C" sat_result_t sat_render3d_set_offscreen_scale(uint8_t half_viewports) {
    if(half_viewports<1u ||
       half_viewports>saturn::core::render3d::kOffscreenViewportScale)
        return SAT_ERR_INVALID_ARG;
    saturn::core::render3d::g_offscreen_viewport_scale=half_viewports;
    return SAT_OK;
}

extern "C" uint8_t sat_render3d_offscreen_scale(void) {
    return static_cast<uint8_t>(saturn::core::render3d::g_offscreen_viewport_scale);
}
