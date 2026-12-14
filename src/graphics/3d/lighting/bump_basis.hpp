#ifndef SATURN_GRAPHICS_3D_LIGHTING_BUMP_BASIS_HPP
#define SATURN_GRAPHICS_3D_LIGHTING_BUMP_BASIS_HPP

#include "src/graphics/3d/lighting/bump_kernel.hpp"
#include "src/core/math3d/logic.hpp"

namespace saturn::graphics::bump {

/* All positions and directions are supplied in the same coordinate space
 * (normally world or rigid object space), using the existing Q16.16 type.
 * Wide intermediates are for once-per-face preparation, not per-entry work. */
struct Basis { VecQ14 tangent, bitangent, normal; sat_vec3_t center; };
struct WideVec { int64_t x,y,z; };

inline WideVec difference(const sat_vec3_t& a, const sat_vec3_t& b) {
    return {int64_t(a.x)-b.x, int64_t(a.y)-b.y, int64_t(a.z)-b.z};
}
inline WideVec wide_cross(VecQ14 a, VecQ14 b) {
    return {int64_t(a.y)*b.z-int64_t(a.z)*b.y,
            int64_t(a.z)*b.x-int64_t(a.x)*b.z,
            int64_t(a.x)*b.y-int64_t(a.y)*b.x};
}
inline int64_t magnitude(int64_t x) { return x < 0 ? -x : x; }

/* Internal bounded domain: components originate from int32 differences,
 * Q14 cross products or sums. Rescale before squaring to avoid overflow
 * and retain precision even for a one-LSB input. Reuse the core isqrt. */
inline VecQ14 normalize_wide(WideVec v) {
    int64_t m=magnitude(v.x);
    if (magnitude(v.y)>m) m=magnitude(v.y);
    if (magnitude(v.z)>m) m=magnitude(v.z);
    if (!m) return {};
    constexpr int64_t limit=int64_t(1)<<29;
    while (m>limit) { v.x/=2; v.y/=2; v.z/=2; m/=2; }
    while (m<limit/2) { v.x*=2; v.y*=2; v.z*=2; m*=2; }
    const auto len=static_cast<int64_t>(saturn::core::math3d::isqrt64(
        static_cast<uint64_t>(v.x*v.x+v.y*v.y+v.z*v.z)));
    const auto component=[&](int64_t x) {
        const int64_t q=(magnitude(x)*kOne+len/2)/len;
        return static_cast<int16_t>(x<0?-q:q);
    };
    return {component(v.x),component(v.y),component(v.z)};
}
inline int32_t signed_dot(VecQ14 a,VecQ14 b) {
    const int32_t sum=int32_t(a.x)*b.x+int32_t(a.y)*b.y+int32_t(a.z)*b.z;
    return sum>=0?(sum+kOne/2)/kOne:-((-sum+kOne/2)/kOne);
}
inline bool valid_basis(const Basis& b) {
    return unit(b.tangent)&&unit(b.bitangent)&&unit(b.normal)&&
        magnitude(signed_dot(b.tangent,b.bitangent))<=128 &&
        magnitude(signed_dot(b.tangent,b.normal))<=128 &&
        magnitude(signed_dot(b.bitangent,b.normal))<=128 &&
        signed_dot(normalize_wide(wide_cross(b.bitangent,b.tangent)),b.normal)>=kOne-128;
}

/* Canonical ABCD: T follows A->B; N = D-A cross B-A; B_t = T cross N
 * points along the orthogonalized A->D edge. This deliberately left-handed
 * texture frame matches LSBM's X-right/Y-down/Z-out convention.
 * Reject collapsed edges and near-collinear edges (sin angle < 1/64).
 * Caller supplies a convex planar quad with this winding; this is not a
 * general polygon validator. A nonplanar C is refused within a documented
 * angular tolerance. Output is unchanged on refusal. */
inline sat_result_t make_basis(const sat_vec3_t* vertices,Basis* out) {
    if (!vertices||!out) return SAT_ERR_INVALID_ARG;
    const VecQ14 t=normalize_wide(difference(vertices[1],vertices[0]));
    const VecQ14 d=normalize_wide(difference(vertices[3],vertices[0]));
    if (!unit(t)||!unit(d)) return SAT_ERR_INVALID_ARG;
    const WideVec cross=wide_cross(d,t);
    constexpr int64_t min_cross=int64_t(kOne)*kOne/64;
    if (cross.x*cross.x+cross.y*cross.y+cross.z*cross.z<min_cross*min_cross)
        return SAT_ERR_INVALID_ARG;
    const VecQ14 n=normalize_wide(cross);
    const VecQ14 bit=normalize_wide(wide_cross(t,n));
    const VecQ14 ac=normalize_wide(difference(vertices[2],vertices[0]));
    if (!unit(ac)||magnitude(signed_dot(ac,n))>128) return SAT_ERR_INVALID_ARG;
    const Basis b{t,bit,n,{
        static_cast<int32_t>((int64_t(vertices[0].x)+vertices[1].x+vertices[2].x+vertices[3].x)/4),
        static_cast<int32_t>((int64_t(vertices[0].y)+vertices[1].y+vertices[2].y+vertices[3].y)/4),
        static_cast<int32_t>((int64_t(vertices[0].z)+vertices[1].z+vertices[2].z+vertices[3].z)/4)}};
    if (!valid_basis(b)) return SAT_ERR_INVALID_ARG;
    *out=b;
    return SAT_OK;
}
inline VecQ14 to_tangent(VecQ14 v,const Basis& b) {
    return normalize_wide({signed_dot(v,b.tangent),signed_dot(v,b.bitangent),
                           signed_dot(v,b.normal)});
}

struct LightSettings {
    uint16_t ambient,diffuse,specular;
    uint8_t shininess,terminator;
};
/* surface_to_light is a direction, not a light position. Eye is a position.
 * Normalize once per face and transform both directions into tangent space.
 * Zero light gives ambient only. Eye at the center, or opposed L/V, disables
 * specular. Near-opposed L/V (sum length < 1/256) also disables it to avoid
 * unstable highlights from normalization of quantization noise. */
inline sat_result_t prepare_light(const Basis& basis,
        const sat_vec3_t& surface_to_light,const sat_vec3_t& eye,
        const LightSettings& settings,Light* out) {
    if (!out||!valid_basis(basis)) return SAT_ERR_INVALID_ARG;
    const auto l=normalize_wide({surface_to_light.x,surface_to_light.y,surface_to_light.z});
    const auto v=normalize_wide(difference(eye,basis.center));
    VecQ14 h{};
    if (settings.specular && !zero(l)&&!zero(v)) {
        const WideVec sum{int64_t(l.x)+v.x,int64_t(l.y)+v.y,int64_t(l.z)+v.z};
        constexpr int64_t epsilon=kOne/256;
        if (sum.x*sum.x+sum.y*sum.y+sum.z*sum.z>=epsilon*epsilon)
            h=normalize_wide(sum);
    }
    const Light result{to_tangent(l,basis),to_tangent(h,basis),
        settings.ambient,settings.diffuse,settings.specular,settings.shininess,settings.terminator};
    if (!valid_light(result)) return SAT_ERR_INVALID_ARG;
    *out=result;
    return SAT_OK;
}
} // namespace saturn::graphics::bump
#endif
