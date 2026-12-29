#include "saturn/sphere3_ccd.h"
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static constexpr int32_t F=SAT_FX16_ONE;
static const sat_vec3_t zero={};
static sat_sphere3_ccd_collider_t wall(int x){
    return {{{x*F,0,0},{F/4,8*F,8*F},{{F,0,0},{0,F,0},{0,0,F}}},zero,F,0};
}
static sat_rigidbody3_t ball(int x,int vx){
    sat_rigidbody3_t b;
    assert(sat_rigidbody3_init(&b,F,&zero)==SAT_OK);
    b.position.x=x*F;b.velocity.x=vx*F;return b;
}
static sat_sphere3_ccd_params_t parameters(){
    return {F/2,F,0,4,8};
}
static bool near(int32_t a,int32_t b,int tolerance=64){
    const int64_t d=int64_t(a)-b;return d>=-tolerance&&d<=tolerance;
}
int main(){
    auto p=parameters();
    sat_sphere3_ccd_result_t result={};
    // Same free body integration as the existing fixed tick.
    auto b=ball(0,2);b.angular_velocity.y=F/4;
    auto expected=b;const sat_vec3_t kick={F,-F,0};
    assert(sat_rigidbody3_step(&expected,&kick)==SAT_OK);
    assert(sat_sphere3_ccd_step(&b,&kick,nullptr,0,&p,&result)==SAT_OK);
    assert(memcmp(&b,&expected,sizeof(b))==0&&result.elapsed==F&&
        !result.remaining&&!result.impacts&&result.last_collider==SAT_SPHERE3_CCD_NO_COLLIDER);
    // A single high-speed bounce. Endpoint is far beyond the wall.
    auto right=wall(5);b=ball(0,10);
    assert(sat_sphere3_ccd_step(&b,&zero,&right,1,&p,&result)==SAT_OK);
    assert(result.impacts==1&&!result.remaining&&b.velocity.x==-10*F);
    assert(near(b.position.x,SAT_FX16(-1.5),64));
    // Multiple impacts in one tick; input order is NOT time order.
    const sat_sphere3_ccd_collider_t corridor[]={wall(-5),wall(5)};
    b=ball(0,20);
    assert(sat_sphere3_ccd_step(&b,&zero,corridor,2,&p,&result)==SAT_OK);
    assert(result.impacts==2&&result.last_collider==0&&!result.remaining);
    assert(b.velocity.x==20*F&&near(b.position.x,3*F,128));
    // Exhausted budget returns a safe partial step, and can be resumed.
    auto full=b;b=ball(0,20);p.max_impacts=1;
    assert(sat_sphere3_ccd_step(&b,&zero,corridor,2,&p,&result)==SAT_OK);
    assert(result.exhausted&&result.impacts==1&&result.last_collider==1);
    assert(result.remaining>0&&result.remaining+result.elapsed==F);
    assert(b.position.x<5*F&&b.velocity.x==-20*F);
    p.duration=result.remaining;
    assert(sat_sphere3_ccd_step(&b,&zero,corridor,2,&p,&result)==SAT_OK);
    assert(!result.exhausted&&!result.remaining&&result.impacts==1);
    assert(near(b.position.x,full.position.x,2)&&b.velocity.x==full.velocity.x);
    // Kinematic box approaching a stationary sphere transfers velocity.
    p=parameters();right=wall(5);right.velocity.x=-6*F;b=ball(0,0);
    assert(sat_sphere3_ccd_step(&b,&zero,&right,1,&p,&result)==SAT_OK);
    assert(result.impacts==1&&b.velocity.x==-12*F);
    assert(near(b.position.x,SAT_FX16(-3.5),64));
    // Initial overlap is corrected even when moving away; touching and
    // moving away does not consume impact budget.
    right=wall(5);b=ball(4,-1);
    b.position.x=SAT_FX16(4.5);
    assert(sat_sphere3_ccd_step(&b,&zero,&right,1,&p,&result)==SAT_OK);
    assert(result.impacts==1&&b.velocity.x==-F&&b.position.x<SAT_FX16(3.25));
    b=ball(4,-1);b.position.x=SAT_FX16(4.25);
    assert(sat_sphere3_ccd_step(&b,&zero,&right,1,&p,&result)==SAT_OK);
    assert(!result.impacts&&b.position.x==SAT_FX16(3.25));
    // Friction on an off-axis hit transfers tangential momentum to spin.
    right.friction=F/2;right.restitution=0;
    b=ball(4,1);b.velocity.y=F/4;b.inverse_inertia={F/2,F/2,F/2};
    assert(sat_sphere3_ccd_step(&b,&zero,&right,1,&p,&result)==SAT_OK);
    assert(result.impacts==1&&b.velocity.x==0&&b.velocity.y<F/4&&b.angular_velocity.z<0);
    // Equal-time corner constraints: deterministic lower index first.
    auto top=wall(5);top.box.center={0,5*F,0};
    top.box.half={8*F,F/4,8*F};top.friction=0;
    right=wall(5);
    sat_sphere3_ccd_collider_t corner[]={top,right};
    b=ball(0,6);b.velocity.y=6*F;p.max_impacts=1;
    assert(sat_sphere3_ccd_step(&b,&zero,corner,2,&p,&result)==SAT_OK);
    assert(result.exhausted&&result.last_collider==0&&b.velocity.y==-6*F);
    // Zero bias + zero restitution is bounded even if a rounding contact
    // cannot be resolved; no unverified drift past an obstacle.
    p=parameters();p.separation_bias=0;p.max_impacts=2;
    right=wall(5);right.restitution=0;b=ball(0,10);
    assert(sat_sphere3_ccd_step(&b,&zero,&right,1,&p,&result)==SAT_OK);
    assert(b.position.x<=SAT_FX16(4.25)&&result.impacts<=2);
    // Transactionality for late invalid collider and runtime overflow.
    b=ball(0,20);auto old=b;result.elapsed=123;
    auto invalid=wall(5);invalid.box.axis[0]={0,0,0};
    const sat_sphere3_ccd_collider_t malformed[]={right,invalid};
    assert(sat_sphere3_ccd_step(&b,&zero,malformed,2,&p,&result)==SAT_ERR_INVALID_ARG);
    assert(memcmp(&old,&b,sizeof(b))==0&&result.elapsed==123);
    const sat_vec3_t huge={INT32_MAX,0,0};
    assert(sat_sphere3_ccd_step(&b,&huge,&right,1,&p,&result)==SAT_ERR_CAPACITY);
    assert(memcmp(&old,&b,sizeof(b))==0&&result.elapsed==123);
    // A friction impulse beyond the angular limit fails after the impact
    // drift; the original body and result must still be unchanged.
    p=parameters();right=wall(5);right.friction=F;right.restitution=0;
    b=ball(0,10);b.velocity.y=2*F;b.inverse_inertia={20*F,20*F,20*F};old=b;
    assert(sat_sphere3_ccd_step(&b,&zero,&right,1,&p,&result)==SAT_ERR_CAPACITY);
    assert(memcmp(&old,&b,sizeof(b))==0&&result.elapsed==123);
    // A partial duration uses full-tick velocities and moves a kinematic
    // wall only over that duration.
    p.duration=F/2;right=wall(5);right.velocity.x=-12*F;b=ball(0,0);
    assert(sat_sphere3_ccd_step(&b,&zero,&right,1,&p,&result)==SAT_OK);
    assert(result.elapsed==F/2&&!result.remaining&&result.impacts==1);
    assert(b.velocity.x==-24*F&&near(b.position.x,SAT_FX16(-3.5),96));
    // 1000 gravity kicks against a floor, no tunnelling or energy buildup.
    auto floor=top;floor.box.center.y=0;floor.restitution=0;
    p=parameters();b=ball(0,0);b.position.y=SAT_FX16(2);
    const sat_vec3_t gravity={0,-F/8,0};
    for(int i=0;i<1000;++i){
        assert(sat_sphere3_ccd_step(&b,&gravity,&floor,1,&p,&result)==SAT_OK);
        assert(!result.exhausted&&b.position.y>=SAT_FX16(.75)-1);
    }
    assert(near(b.position.y,SAT_FX16(.75),32)&&b.velocity.y==0);
    puts("sphere3 CCD step: OK");
}
