#include "saturn/obb3.h"
#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>

static constexpr int32_t F=SAT_FX16_ONE;
static const sat_obb3_t box={{0,0,0},{F,F,F},{{F,0,0},{0,F,0},{0,0,F}}};
static bool near(int32_t a,int32_t b,int tolerance=16){
    return int64_t(a)-b<=tolerance&&int64_t(b)-a<=tolerance;
}
static sat_obb3_sphere_hit_t cast(const sat_obb3_t& b,const sat_sphere_t& s,
    const sat_vec3_t& end){
    sat_obb3_sphere_hit_t h={};uint8_t found=0;
    assert(sat_obb3_sphere_cast(&b,&s,&end,&h,&found)==SAT_OK&&found);
    return h;
}
static void miss(const sat_obb3_t& b,const sat_sphere_t& s,const sat_vec3_t& end){
    sat_obb3_sphere_hit_t h={};h.t=123;h.normal.x=456;uint8_t found=99;
    assert(sat_obb3_sphere_cast(&b,&s,&end,&h,&found)==SAT_OK&&!found);
    assert(h.t==123&&h.normal.x==456);
}
static double distance2(const sat_sphere_t& s,const sat_vec3_t& end,double t){
    const int32_t p[3]={s.center.x,s.center.y,s.center.z},q[3]={end.x,end.y,end.z};
    double sq=0;
    for(int i=0;i<3;++i){
        double gap=fabs(p[i]+(double(q[i])-p[i])*t)-F;
        if(gap>0)sq+=gap*gap;
    }
    return sq;
}
static uint32_t rng=0x87654321u;
static int32_t coord(){
    rng=rng*1664525u+1013904223u;
    return int32_t(rng%uint32_t(12*F))-6*F;
}
int main(){
    sat_sphere_t s={{-10*F,0,0},F/2};sat_vec3_t end={10*F,0,0};
    auto h=cast(box,s,end);
    assert(near(h.t,SAT_FX16(.425),1)&&h.normal.x==-F&&h.point.x==-F);
    assert(!h.initial_overlap&&!h.conservative);
    // A fast sweep across a box much thinner than the displacement.
    sat_obb3_t thin=box;thin.half.x=F/64;
    s.center.x=-1024*F;end.x=1024*F;
    h=cast(thin,s,end);assert(near(h.t,SAT_FX16(.49974823),1));
    // Edge and corner: an expanded rectangular box would report early hits.
    s.center={-10*F,SAT_FX16(1.3),0};end={10*F,s.center.y,0};
    h=cast(box,s,end);assert(near(h.t,SAT_FX16(.43),1));
    assert(near(h.normal.x,SAT_FX16(-.8))&&near(h.normal.y,SAT_FX16(.6)));
    s.center.z=SAT_FX16(1.3);end.z=s.center.z;
    h=cast(box,s,end);
    assert(near(h.t,SAT_FX16((9-.26457513)/20),1));
    assert(near(h.normal.y,SAT_FX16(.6))&&near(h.normal.z,SAT_FX16(.6)));
    s.center.y=s.center.z=SAT_FX16(1.4);end.y=end.z=s.center.y;
    miss(box,s,end);
    // Exact tangent along the top face, and just outside it.
    s.center={-10*F,F+F/2,0};end={10*F,s.center.y,0};
    h=cast(box,s,end);assert(near(h.t,SAT_FX16(.45),1)&&near(h.normal.y,F));
    ++s.center.y;++end.y;miss(box,s,end);
    // Endpoint hit and stationary initial overlap.
    s.center={-2*F,0,0};end={-F-F/2,0,0};
    h=cast(box,s,end);assert(h.t==F-1&&!h.initial_overlap);
    miss(box,s,s.center);
    s.center={0,0,0};h=cast(box,s,s.center);
    assert(h.t==0&&h.initial_overlap&&h.normal.x==F);
    // 90 degree rotation: local thin X becomes world Z.
    sat_obb3_t rotated=thin;
    rotated.axis[0]={0,0,-F};rotated.axis[2]={F,0,0};
    s.center={0,0,-10*F};end={0,0,10*F};
    h=cast(rotated,s,end);
    assert(near(h.t,SAT_FX16((10-.515625)/20),1)&&h.normal.z==-F);
    // Sub-grid collision: sphere and box one raw unit wide at high speed,
    // centered between internal samples, requiring the grazing fallback.
    thin=box;thin.half={1,1,1};thin.center.x=3;
    s={{-1024*F,0,0},1};end={1024*F,0,0};
    h=cast(thin,s,end);
    assert(h.conservative&&near(h.t,F/2,1));
    // Invalid arguments are transactional.
    uint8_t found=77;h.t=999;s.radius=0;
    assert(sat_obb3_sphere_cast(&box,&s,&end,&h,&found)==SAT_ERR_INVALID_ARG);
    assert(found==77&&h.t==999);
    s.radius=F;end.x=INT32_MAX;
    assert(sat_obb3_sphere_cast(&box,&s,&end,&h,&found)==SAT_ERR_INVALID_ARG);
    assert(found==77&&h.t==999);
    // Independent double-precision oracle, deterministic random segments,
    // using convex ternary minimization and then root bisection.
    for(int n=0;n<5000;++n){
        s={{coord(),coord(),coord()},F/2};end={coord(),coord(),coord()};
        const double rr=double(s.radius)*s.radius;
        double lo=0,hi=1;
        for(int i=0;i<80;++i){
            const double a=(2*lo+hi)/3,b=(lo+2*hi)/3;
            if(distance2(s,end,a)<distance2(s,end,b))hi=b;else lo=a;
        }
        const double tm=(lo+hi)/2;
        const bool initial=distance2(s,end,0)<=rr;
        const bool expected=initial||distance2(s,end,tm)<=rr;
        assert(sat_obb3_sphere_cast(&box,&s,&end,&h,&found)==SAT_OK);
        if(!expected){
            if(found){
                assert(h.conservative);
                assert(sqrt(distance2(s,end,tm))-s.radius<=3.0);
            }
            continue;
        }
        assert(found&&bool(h.initial_overlap)==initial);
        lo=0;hi=initial?0:tm;
        for(int i=0;i<60;++i){
            const double mid=(lo+hi)/2;
            if(distance2(s,end,mid)<=rr)hi=mid;else lo=mid;
        }
        const double exact=hi*F;
        assert(h.t<=exact+1e-5&&exact-h.t<=2.0);
    }
    puts("obb3 cast: OK (5000 reference segments)");
}
