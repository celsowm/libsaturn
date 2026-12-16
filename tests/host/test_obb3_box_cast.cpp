#include "saturn/obb3.h"
#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <algorithm>

static constexpr int32_t F=SAT_FX16_ONE;
static const sat_vec3_t zero={};
static sat_obb3_t box(){
    return {{0,0,0},{F,F,F},{{F,0,0},{0,F,0},{0,0,F}}};
}
static bool near(int64_t a,int64_t b,int tolerance=4){
    const int64_t d=a-b;return d>=-tolerance&&d<=tolerance;
}
static sat_obb3_cast_hit_t query(const sat_obb3_t& a,const sat_obb3_t& b,
    const sat_vec3_t& ea,const sat_vec3_t& eb,const sat_vec3_t& wa=zero,
    const sat_vec3_t& wb=zero,uint8_t budget=128){
    sat_obb3_cast_hit_t h={};uint8_t found=0;
    assert(sat_obb3_cast_rotating(&a,&b,&ea,&eb,&wa,&wb,budget,&h,&found)==SAT_OK&&found);
    assert(h.t>=0&&h.t<=F&&h.samples<=budget);
    return h;
}
static void miss(const sat_obb3_t& a,const sat_obb3_t& b,const sat_vec3_t& ea,
    const sat_vec3_t& eb,const sat_vec3_t& wa=zero,const sat_vec3_t& wb=zero){
    sat_obb3_cast_hit_t h={};h.t=123;h.axis.feature=77;uint8_t found=99;
    assert(sat_obb3_cast_rotating(&a,&b,&ea,&eb,&wa,&wb,128,&h,&found)==SAT_OK);
    assert(!found&&h.t==123&&h.axis.feature==77);
}

// Independent double precision oracle: Rodrigues axis-angle rotation
// of authored axes, then projections on the face and edge-cross axes.
struct V {double x,y,z;};
static V v(const sat_vec3_t& a){return {double(a.x)/F,double(a.y)/F,double(a.z)/F};}
static V add(V a,V b){return {a.x+b.x,a.y+b.y,a.z+b.z};}
static V sub(V a,V b){return {a.x-b.x,a.y-b.y,a.z-b.z};}
static V mul(V a,double s){return {a.x*s,a.y*s,a.z*s};}
static double dot(V a,V b){return a.x*b.x+a.y*b.y+a.z*b.z;}
static V cross(V a,V b){return {a.y*b.z-a.z*b.y,a.z*b.x-a.x*b.z,a.x*b.y-a.y*b.x};}
static V rotate(V a,V omega,double t){
    const double w=sqrt(dot(omega,omega));
    if(!w)return a;
    const V k=mul(omega,1/w);
    const double theta=2*atan(w*t/2);
    return add(add(mul(a,cos(theta)),mul(cross(k,a),sin(theta))),
        mul(k,dot(k,a)*(1-cos(theta))));
}
static void basis(const sat_obb3_t& b,const sat_vec3_t& w,double t,V* out){
    for(int i=0;i<3;++i)out[i]=rotate(v(b.axis[i]),v(w),t);
}
static V axis_at(const V* a,const V* b,int i){
    return i<3?a[i]:(i<6?b[i-3]:cross(a[(i-6)/3],b[(i-6)%3]));
}
static double radius(const sat_obb3_t& b,const V* basis,V n){
    return (b.half.x*fabs(dot(basis[0],n))+b.half.y*fabs(dot(basis[1],n))+
        b.half.z*fabs(dot(basis[2],n)))/F;
}
static double gap(const sat_obb3_t& a,const sat_obb3_t& b,const sat_vec3_t& ea,
    const sat_vec3_t& eb,const sat_vec3_t& wa,const sat_vec3_t& wb,double t){
    V ba[3],bb[3];basis(a,wa,t,ba);basis(b,wb,t,bb);
    const V start=sub(v(b.center),v(a.center)),end=sub(v(eb),v(ea));
    const V d=add(start,mul(sub(end,start),t));
    double best=-1e9;
    for(int i=0;i<15;++i){
        V n=axis_at(ba,bb,i);const double norm=sqrt(dot(n,n));
        if(norm<1e-10)continue;
        n=mul(n,1/norm);
        best=std::max(best,fabs(dot(d,n))-radius(a,ba,n)-radius(b,bb,n));
    }
    return best;
}
static double linear_ref(const sat_obb3_t& a,const sat_obb3_t& b,
    const sat_vec3_t& ea,const sat_vec3_t& eb){
    V ba[3],bb[3];basis(a,zero,0,ba);basis(b,zero,0,bb);
    const V start=sub(v(b.center),v(a.center)),delta=sub(sub(v(eb),v(ea)),start);
    double lo=0,hi=1;
    for(int i=0;i<15;++i){
        const V n=axis_at(ba,bb,i);
        if(dot(n,n)<1e-20)continue;
        const double r=radius(a,ba,n)+radius(b,bb,n);
        const double p=dot(start,n),speed=dot(delta,n);
        if(fabs(speed)<1e-12){if(fabs(p)>r)return -1;continue;}
        double x=(-r-p)/speed,y=(r-p)/speed;
        if(x>y)std::swap(x,y);
        lo=std::max(lo,x);hi=std::min(hi,y);
        if(lo>hi)return -1;
    }
    return lo;
}
static double rotating_ref(const sat_obb3_t& a,const sat_obb3_t& b,const sat_vec3_t& ea,
    const sat_vec3_t& eb,const sat_vec3_t& wa,const sat_vec3_t& wb){
    if(gap(a,b,ea,eb,wa,wb,0)<=0)return 0;
    // Unlike linear_ref, this only certifies sampled intersections;
    // arbitrarily short between-sample contacts can be missed by the oracle.
    for(int i=1;i<=256;++i){
        double hi=double(i)/256;
        if(gap(a,b,ea,eb,wa,wb,hi)<=0){
            double lo=double(i-1)/256;
            for(int j=0;j<40;++j){
                double mid=(lo+hi)/2;
                if(gap(a,b,ea,eb,wa,wb,mid)<=0)hi=mid;else lo=mid;
            }
            return hi;
        }
    }
    return -1;
}
static uint32_t rng=0xba5eba11u;
static int32_t random_in(int32_t bound){
    rng=rng*1664525u+1013904223u;
    return int32_t(rng%uint32_t(2*bound+1))-bound;
}

int main(){
    auto a=box(),b=box();a.center.x=-10*F;b.center.x=10*F;
    sat_vec3_t ea={10*F,0,0},eb={-10*F,0,0};
    auto h=query(a,b,ea,eb);
    assert(h.t==SAT_FX16(.45)&&h.axis.normal.x==F&&h.axis.signed_gap>=0);
    assert(!h.samples&&!h.initial_overlap&&h.conservative&&!h.budget_exhausted);
    // Swapping both boxes and the trajectories flips the normal, not TOI.
    auto swapped=query(b,a,eb,ea);
    assert(swapped.t==h.t&&swapped.axis.normal.x==-F);
    // Initial contact, initial penetration, endpoint touching.
    a=box();b=box();b.center.x=2*F;
    h=query(a,b,a.center,b.center);assert(h.initial_overlap&&h.t==0&&h.axis.signed_gap==0);
    b.center.x=F;h=query(a,b,a.center,b.center);
    assert(h.initial_overlap&&h.axis.signed_gap==-F);
    b.center.x=3*F;h=query(a,b,a.center,{2*F,0,0});assert(h.t==F);
    // Swept intervals on individual axes need to overlap in TIME.
    b.center={-4*F,-9*F,0};miss(a,b,a.center,{8*F,3*F,0});
    b.center={-5*F,2*F+1,0};miss(a,b,a.center,{5*F,2*F+1,0});
    b.center.y=2*F;h=query(a,b,a.center,{5*F,2*F,0});
    assert(near(h.t,SAT_FX16(.3),1));
    // A skew-rod contact requires an edge-cross separating axis.
    a=box();b=box();a.half=b.half={4*F,F/5,F/5};
    const sat_fx16_t c=SAT_FX16(.70710678);
    b.axis[0]={0,c,c};b.axis[1]={c,F/2,-F/2};b.axis[2]={-c,F/2,-F/2};
    b.center={0,-F,F};
    sat_obb3_separation_t sep={};
    assert(sat_obb3_separation(&a,&b,&sep)==SAT_OK&&sep.signed_gap>0&&sep.feature>=6);
    h=query(a,b,a.center,{0,F,-F});
    assert(h.axis.feature>=6&&h.t>0&&h.t<F/2);
    // Rotation-only transient: disjoint start and end, box hits between.
    a=box();a.half={4*F,F/4,F/12};b=box();
    b.half={F/12,F/12,F/12};b.center={3*F,0,SAT_FX16(-.76)};
    ea=a.center;eb=b.center;
    const sat_vec3_t yaw={0,F/2,0},reverse={0,-F/2,0},spin={F/8,-F/4,F/8};
    assert(gap(a,b,ea,eb,yaw,spin,0)>0&&gap(a,b,ea,eb,yaw,spin,1)>0);
    const double exact=rotating_ref(a,b,ea,eb,yaw,spin);
    assert(exact>0);
    h=query(a,b,ea,eb,yaw,spin);
    assert(h.t<=exact*F&&exact*F-h.t<150&&!h.budget_exhausted&&h.conservative);
    miss(a,b,ea,eb,reverse,spin);
    h=query(a,b,ea,eb,yaw,spin,1);
    assert(h.samples==1&&h.budget_exhausted&&h.t==0&&h.conservative);
    // Values at both numeric envelopes (signed wide intermediate checks).
    a=box();b=box();a.half=b.half={128*F,128*F,128*F};
    a.center={-1024*F,-1024*F,-1024*F};b.center={1024*F,1024*F,1024*F};
    ea=b.center;eb=a.center;
    h=query(a,b,ea,eb);assert(h.t==SAT_FX16(.4375));
    const sat_vec3_t max_spin={F/2,-F/2,F/2};
    h=query(a,b,ea,eb,max_spin,spin);assert(h.t>0&&h.t<F/2);
    // Transactional invalid inputs.
    uint8_t found=77;h.t=999;auto bad=b;bad.half.x=0;
    assert(sat_obb3_cast(&a,&bad,&ea,&eb,&h,&found)==SAT_ERR_INVALID_ARG);
    assert(h.t==999&&found==77);
    assert(sat_obb3_cast_rotating(&a,&b,&ea,&eb,&yaw,&spin,0,&h,&found)==SAT_ERR_INVALID_ARG);
    assert(h.t==999&&found==77);
    sep.signed_gap=888;
    assert(sat_obb3_separation(&a,&bad,&sep)==SAT_ERR_INVALID_ARG&&sep.signed_gap==888);

    unsigned linear_hits=0,linear_uncertain=0,rot_hits=0,rot_uncertain=0,rot_budget=0;
    for(int i=0;i<1600;++i){
        a=box();b=box();
        a.half={F+random_in(3*F/4),F+random_in(3*F/4),F+random_in(3*F/4)};
        b.half={F+random_in(3*F/4),F+random_in(3*F/4),F+random_in(3*F/4)};
        a.center={random_in(4*F),random_in(4*F),random_in(4*F)};
        b.center={random_in(4*F),random_in(4*F),random_in(4*F)};
        ea={random_in(4*F),random_in(4*F),random_in(4*F)};
        eb={random_in(4*F),random_in(4*F),random_in(4*F)};
        if(i&1){b.axis[0]={0,0,-F};b.axis[2]={F,0,0};}
        const double linear=linear_ref(a,b,ea,eb);
        assert(sat_obb3_cast(&a,&b,&ea,&eb,&h,&found)==SAT_OK);
        if(linear>=0){++linear_hits;assert(found&&h.t<=linear*F+1e-5&&linear*F-h.t<=1.01);}
        else if(found){++linear_uncertain;assert(h.conservative);}
        const sat_vec3_t wa={random_in(F/2),random_in(F/2),random_in(F/2)};
        const sat_vec3_t wb={random_in(F/2),random_in(F/2),random_in(F/2)};
        const double rot=rotating_ref(a,b,ea,eb,wa,wb);
        assert(sat_obb3_cast_rotating(&a,&b,&ea,&eb,&wa,&wb,128,&h,&found)==SAT_OK);
        if(rot>=0){
            ++rot_hits;assert(found&&h.t<=rot*F+1e-5);
            if(h.budget_exhausted)++rot_budget;
        }else if(found){++rot_uncertain;assert(h.conservative);}
    }
    assert(linear_hits>100&&rot_hits>100);
    printf("obb3 box cast: OK (%u linear hits, %u linear uncertain; %u rotational hits, %u rotational uncertain, %u budget hits)\n",
        linear_hits,linear_uncertain,rot_hits,rot_uncertain,rot_budget);
}
