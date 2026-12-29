#include "saturn/obb3.h"
#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>

static constexpr int32_t F=SAT_FX16_ONE;
static const sat_obb3_t blade={{0,0,0},{4*F,F/4,F/12},{{F,0,0},{0,F,0},{0,0,F}}};
static const sat_vec3_t yaw={0,F/2,0},zero={};
static sat_obb3_rot_sphere_hit_t query(const sat_obb3_t& b,const sat_sphere_t& s,
    const sat_vec3_t& end,const sat_vec3_t& angular,uint8_t budget=128){
    sat_obb3_rot_sphere_hit_t h={};uint8_t found=0;
    assert(sat_obb3_sphere_cast_rotating(&b,&s,&end,&angular,budget,&h,&found)==SAT_OK);
    assert(found&&h.hit.t>=0&&h.hit.t<=F&&h.samples<=budget);
    return h;
}
static void miss(const sat_obb3_t& b,const sat_sphere_t& s,const sat_vec3_t& end,
    const sat_vec3_t& angular){
    sat_obb3_rot_sphere_hit_t h={};h.hit.t=123;h.samples=77;uint8_t found=99;
    assert(sat_obb3_sphere_cast_rotating(&b,&s,&end,&angular,128,&h,&found)==SAT_OK);
    assert(!found&&h.hit.t==123&&h.samples==77);
}
// Independent double precision reference: inverse axis-angle rotation of
// the relative center, then local sphere-to-box squared distance.
static double distance2(const sat_obb3_t& b,const sat_sphere_t& s,
    const sat_vec3_t& end,const sat_vec3_t& angular,double t){
    const double a[3]={double(angular.x)/F,double(angular.y)/F,double(angular.z)/F};
    const double w=sqrt(a[0]*a[0]+a[1]*a[1]+a[2]*a[2]);
    const double r[3]={double(s.center.x)-b.center.x+(double(end.x)-s.center.x)*t,
        double(s.center.y)-b.center.y+(double(end.y)-s.center.y)*t,
        double(s.center.z)-b.center.z+(double(end.z)-s.center.z)*t};
    double v[3]={r[0],r[1],r[2]};
    if(w){
        const double k[3]={a[0]/w,a[1]/w,a[2]/w};
        const double theta=-2*atan(w*t/2),cs=cos(theta),sn=sin(theta);
        const double d=k[0]*r[0]+k[1]*r[1]+k[2]*r[2];
        for(int i=0;i<3;++i)
            v[i]=cs*r[i]+sn*(k[(i+1)%3]*r[(i+2)%3]-k[(i+2)%3]*r[(i+1)%3])+
                (1-cs)*k[i]*d;
    }
    const int32_t h[3]={b.half.x,b.half.y,b.half.z};
    double sq=0;
    for(int i=0;i<3;++i){
        const double p=(v[0]*b.axis[i].x+v[1]*b.axis[i].y+v[2]*b.axis[i].z)/F;
        const double gap=fabs(p)-h[i];
        if(gap>0)sq+=gap*gap;
    }
    return sq;
}
static double first_reference(const sat_obb3_t& b,const sat_sphere_t& s,
    const sat_vec3_t& end,const sat_vec3_t& angular){
    const double rr=double(s.radius)*s.radius;
    if(distance2(b,s,end,angular,0)<=rr)return 0;
    // This oracle certifies sampled intersections, NOT absence of an
    // arbitrarily short contact between samples.
    for(int i=1;i<=512;++i){
        double hi=double(i)/512;
        if(distance2(b,s,end,angular,hi)<=rr){
            double lo=double(i-1)/512;
            for(int j=0;j<45;++j){
                double mid=(lo+hi)/2;
                if(distance2(b,s,end,angular,mid)<=rr)hi=mid;else lo=mid;
            }
            return hi;
        }
    }
    return -1;
}
static uint32_t rng=0xc0ffeeu;
static int32_t random_range(int32_t limit){
    rng=rng*1664525u+1013904223u;
    return int32_t(rng%uint32_t(2*limit+1))-limit;
}
int main(){
    // Only the rotating blade hits; BOTH endpoints are disjoint.
    sat_sphere_t s={{F*3,0,SAT_FX16(-.76)},F/12};
    sat_vec3_t end=s.center;
    const double rr=double(s.radius)*s.radius;
    assert(distance2(blade,s,end,yaw,0)>rr&&distance2(blade,s,end,yaw,1)>rr);
    auto h=query(blade,s,end,yaw);
    const double expected=first_reference(blade,s,end,yaw);
    assert(expected>0);
    assert(h.hit.t<=expected*F&&expected*F-h.hit.t<100);
    assert(!h.budget_exhausted&&h.hit.conservative&&!h.hit.initial_overlap);
    assert(h.hit.normal.z<0);
    // Query a suffix of the SAME trajectory rather than restarting the
    // Euler rotation at the interval boundary. Convert normalized TOI
    // back to the original tick and compare to the independent oracle.
    sat_obb3_rot_sphere_hit_t interval={};uint8_t interval_found=0;
    assert(sat_obb3_sphere_cast_rotating_interval(&blade,&s,&end,&yaw,
        F/4,F/2,128,&interval,&interval_found)==SAT_OK&&interval_found);
    const double absolute=0.25+0.5*double(interval.hit.t)/F;
    assert(absolute<=expected&&expected-absolute<0.002);
    // An interval wholly after the rotation-only crossing is a miss.
    interval_found=77;interval.hit.t=999;
    assert(sat_obb3_sphere_cast_rotating_interval(&blade,&s,&end,&yaw,
        3*F/4,F/4,128,&interval,&interval_found)==SAT_OK&&!interval_found);
    assert(interval.hit.t==999);
    interval_found=77;
    assert(sat_obb3_sphere_cast_rotating_interval(&blade,&s,&end,&yaw,
        F/2,F,128,&interval,&interval_found)==SAT_ERR_INVALID_ARG);
    assert(interval.hit.t==999&&interval_found==77);
    // Opposite spin misses the same stationary sphere.
    sat_vec3_t reverse={0,-F/2,0};
    miss(blade,s,end,reverse);
    // Extremely low budget must never turn uncertainty into a miss.
    h=query(blade,s,end,yaw,1);
    assert(h.budget_exhausted&&h.hit.conservative&&h.samples==1&&h.hit.t==0);
    // Initial overlap and true stationary miss.
    s.center={0,0,0};end=s.center;
    h=query(blade,s,end,yaw);
    assert(h.hit.initial_overlap&&!h.hit.conservative&&h.hit.t==0);
    s.center={0,5*F,0};end=s.center;miss(blade,s,end,yaw);
    // Zero rotation reuses the exact translational query and metadata.
    s={{-10*F,0,0},F/2};end={10*F,0,0};
    sat_obb3_sphere_hit_t linear={};uint8_t found=0;
    assert(sat_obb3_sphere_cast(&blade,&s,&end,&linear,&found)==SAT_OK&&found);
    h=query(blade,s,end,zero);
    assert(h.samples==0&&!h.budget_exhausted&&h.hit.t==linear.t&&
        h.hit.normal.x==linear.normal.x&&h.hit.point.x==linear.point.x&&
        h.hit.conservative==linear.conservative);
    // Translating sphere, rotated initial basis, compound world rotation.
    sat_obb3_t turned=blade;turned.center={F,0,0};
    turned.axis[0]={0,0,-F};turned.axis[2]={F,0,0};
    sat_vec3_t compound={F/4,F/2,-F/4};
    s={{-6*F,0,-2*F},F/3};end={6*F,0,-2*F};
    double ref=first_reference(turned,s,end,compound);
    assert(ref>0);
    h=query(turned,s,end,compound);
    assert(h.hit.t<=ref*F&&ref*F-h.hit.t<120&&!h.budget_exhausted);
    // Largest center/angle envelope: signed products are bounded.
    sat_obb3_t far=blade;far.center={1024*F,1024*F,1024*F};
    s={{-1024*F,-1024*F,-1024*F},F};end={-1024*F,-1024*F,1024*F};
    sat_vec3_t extreme={F/2,-F/2,F/2};miss(far,s,end,extreme);
    // Invalid arguments must leave all outputs unchanged.
    h.hit.t=111;h.samples=22;found=77;
    extreme.x=F/2+1;
    assert(sat_obb3_sphere_cast_rotating(&far,&s,&end,&extreme,128,&h,&found)==SAT_ERR_INVALID_ARG);
    assert(h.hit.t==111&&h.samples==22&&found==77);
    assert(sat_obb3_sphere_cast_rotating(&blade,&s,&end,&yaw,0,&h,&found)==SAT_ERR_INVALID_ARG);
    assert(h.hit.t==111&&found==77);
    // Random segments with arbitrary 3-axis motion. Every reference hit
    // must be reported, no later than the first sampled/bracketed impact.
    unsigned reference_hits=0,uncertain_misses=0,budget_hits=0;
    for(int i=0;i<1800;++i){
        sat_obb3_t b=blade;b.half={F+random_range(F/2),F+random_range(F/2),F+random_range(F/2)};
        s={{random_range(4*F),random_range(4*F),random_range(4*F)},F/3};
        end={random_range(4*F),random_range(4*F),random_range(4*F)};
        const sat_vec3_t a={random_range(F/2),random_range(F/2),random_range(F/2)};
        ref=first_reference(b,s,end,a);
        assert(sat_obb3_sphere_cast_rotating(&b,&s,&end,&a,128,&h,&found)==SAT_OK);
        if(ref>=0){
            ++reference_hits;assert(found&&h.hit.t<=ref*F+1e-5);
            if(h.budget_exhausted)++budget_hits;
        }else if(found){
            ++uncertain_misses;assert(h.hit.conservative);
        }
    }
    assert(reference_hits>100);
    printf("obb3 rotational cast: OK (%u reference hits; %u uncertain misses; %u budget hits)\n",
        reference_hits,uncertain_misses,budget_hits);
}
