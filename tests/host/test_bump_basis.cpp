#include <cassert>
#include <climits>
#include <cstdio>
#include <cmath>
#include <random>
#include "src/graphics/3d/lighting/bump_basis.hpp"
using namespace saturn::graphics::bump;

static constexpr int32_t U=65536;
static constexpr VecQ14 x{kOne,0,0}, y{0,kOne,0}, z{0,0,kOne};
static constexpr LightSettings settings{4096,12288,8192,16,2};
static bool equal(VecQ14 a,VecQ14 b,int tol=0) {
    return std::abs(int(a.x)-b.x)<=tol&&std::abs(int(a.y)-b.y)<=tol&&
           std::abs(int(a.z)-b.z)<=tol;
}
static void planar(sat_vec3_t* q) {
    q[0]={-U,U,0};q[1]={U,U,0};q[2]={U,-U,0};q[3]={-U,-U,0};
}
static sat_vec3_t rotate(sat_vec3_t v) { return {v.z,v.x,v.y}; }

static void axes_and_rotation() {
    sat_vec3_t q[4]; planar(q); Basis b{};
    assert(make_basis(q,&b)==SAT_OK);
    assert(equal(b.tangent,x)&&equal(b.bitangent,{0,-kOne,0})&&equal(b.normal,z));
    assert(b.center.x==0&&b.center.y==0&&b.center.z==0);
    Light l{},r{};
    const sat_vec3_t light{U/2,-U/4,U},eye{U,0,2*U};
    assert(prepare_light(b,light,eye,settings,&l)==SAT_OK);
    for(auto& v:q)v=rotate(v);
    Basis rb{};assert(make_basis(q,&rb)==SAT_OK);
    assert(prepare_light(rb,rotate(light),rotate(eye),settings,&r)==SAT_OK);
    assert(equal(l.direction,r.direction,1)&&equal(l.halfway,r.halfway,1));
    Entry e[]={{180,120,70,{0,0,kOne}},{180,120,70,{kOne,0,0}}};
    uint16_t p[64],p2[64];
    assert(build_palette(e,2,64,l,p)==SAT_OK&&build_palette(e,2,64,r,p2)==SAT_OK);
    for(unsigned i=0;i<64;++i)assert(p[i]==p2[i]);
    planar(q);q[2].x+=U;q[3].x+=U; // oblique D, Gram-Schmidt
    assert(make_basis(q,&b)==SAT_OK);
    assert(equal(b.tangent,x)&&equal(b.bitangent,{0,-kOne,0})&&equal(b.normal,z));
    // Reverse winding through a horizontal texture mirror.
    auto a=q[0];q[0]=q[1];q[1]=a;a=q[2];q[2]=q[3];q[3]=a;
    assert(make_basis(q,&b)==SAT_OK&&equal(b.normal,{0,0,-kOne}));
}

static void degeneracy_and_extremes() {
    sat_vec3_t q[4];planar(q); Basis b{};assert(make_basis(q,&b)==SAT_OK);
    const Basis saved=b;
    q[1]=q[0]; assert(make_basis(q,&b)==SAT_ERR_INVALID_ARG);
    assert(equal(b.normal,saved.normal));
    planar(q);q[3]={0,U,0};assert(make_basis(q,&b)==SAT_ERR_INVALID_ARG);
    planar(q);q[2].z=U;assert(make_basis(q,&b)==SAT_ERR_INVALID_ARG);
    assert(make_basis(nullptr,&b)==SAT_ERR_INVALID_ARG);
    assert(make_basis(q,nullptr)==SAT_ERR_INVALID_ARG);
    sat_vec3_t wide[4]={{INT32_MIN,INT32_MAX,0},{INT32_MAX,INT32_MAX,0},
        {INT32_MAX,INT32_MIN,0},{INT32_MIN,INT32_MIN,0}};
    assert(make_basis(wide,&b)==SAT_OK&&equal(b.normal,z));
    sat_vec3_t tiny[4]={{0,1,0},{1,1,0},{1,0,0},{0,0,0}};
    assert(make_basis(tiny,&b)==SAT_OK&&equal(b.normal,z));
    planar(q);assert(make_basis(q,&b)==SAT_OK);
    Light l{};
    assert(prepare_light(b,{0,0,U},{0,0,0},settings,&l)==SAT_OK&&zero(l.halfway));
    assert(prepare_light(b,{0,0,U},{0,0,-U},settings,&l)==SAT_OK&&zero(l.halfway));
    assert(prepare_light(b,{0,0,U},{1,0,-U},settings,&l)==SAT_OK&&zero(l.halfway));
    assert(prepare_light(b,{0,0,0},{0,0,U},settings,&l)==SAT_OK&&zero(l.direction)&&zero(l.halfway));
    assert(prepare_light(b,{INT32_MIN,INT32_MAX,INT32_MAX},{INT32_MAX,INT32_MIN,INT32_MAX},settings,&l)==SAT_OK);
    assert(unit(l.direction)&&unit(l.halfway));
    auto bad=settings;bad.shininess=3;
    const auto prev=l;
    assert(prepare_light(b,{0,0,U},{0,0,U},bad,&l)==SAT_ERR_INVALID_ARG);
    assert(equal(prev.direction,l.direction)&&equal(prev.halfway,l.halfway));
}

struct D {double x,y,z;};
static D cross(D a,D b){return {a.y*b.z-a.z*b.y,a.z*b.x-a.x*b.z,a.x*b.y-a.y*b.x};}
static double dot(D a,D b){return a.x*b.x+a.y*b.y+a.z*b.z;}
static D norm(D a){double n=std::sqrt(dot(a,a));return {a.x/n,a.y/n,a.z/n};}
static D d(sat_vec3_t a){return {double(a.x),double(a.y),double(a.z)};}
static VecQ14 quant(D a){return {int16_t(std::lround(a.x*kOne)),int16_t(std::lround(a.y*kOne)),int16_t(std::lround(a.z*kOne))};}
static void oracle() {
    std::mt19937 rng(0x54414E47u);
    auto coord=[&](){return int32_t(rng()%200001u)-100000;};
    unsigned checked=0;
    for(unsigned i=0;i<6000;++i) {
        sat_vec3_t ab{coord(),coord(),coord()},ad{coord(),coord(),coord()};
        if(dot(d(ab),d(ab))==0||dot(d(ad),d(ad))==0)continue;
        const D t=norm(d(ab)),dd=norm(d(ad)),c=cross(dd,t);
        if(dot(c,c)<0.04)continue; // oracle conditioned away from degeneracy
        const D n=norm(c),bit=norm(cross(t,n));
        sat_vec3_t q[4]={{0,0,0},ab,{ab.x+ad.x,ab.y+ad.y,ab.z+ad.z},ad};
        Basis b{};assert(make_basis(q,&b)==SAT_OK);
        assert(equal(b.tangent,quant(t),1)&&equal(b.normal,quant(n),6)&&equal(b.bitangent,quant(bit),6));
        sat_vec3_t direction{coord(),coord(),coord()};
        if(dot(d(direction),d(direction))==0)continue;
        Light l{};assert(prepare_light(b,direction,b.center,settings,&l)==SAT_OK);
        const D ld=norm(d(direction));
        assert(equal(l.direction,quant({dot(ld,t),dot(ld,bit),dot(ld,n)}),8));
        assert(zero(l.halfway));
        ++checked;
    }
    assert(checked>5000);
    std::printf("bump basis: %u conditioned double-precision comparisons\n",checked);
}
int main(){axes_and_rotation();degeneracy_and_extremes();oracle();std::puts("PASS: test_bump_basis.cpp");}
