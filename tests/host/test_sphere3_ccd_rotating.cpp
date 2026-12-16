#include "saturn/sphere3_ccd.h"
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static constexpr int32_t F=SAT_FX16_ONE;
static const sat_vec3_t zero={},yaw={0,F/2,0};
static const sat_sphere3_ccd_collider_t blade={
    {{0,0,0},{4*F,F/4,F/12},{{F,0,0},{0,F,0},{0,0,F}}},
    zero,F,0};
static sat_sphere3_ccd_rotating_params_t params(){
    return {{F/12,F,0,128,8},0,128,128};
}
static sat_rigidbody3_t ball(){
    sat_rigidbody3_t b={};
    assert(sat_rigidbody3_init(&b,F,&zero)==SAT_OK);
    b.position={3*F,0,SAT_FX16(-.76)};return b;
}
static bool near(int32_t a,int32_t b,int tolerance=64){
    int64_t d=int64_t(a)-b;return d>=-tolerance&&d<=tolerance;
}
int main(){
    auto p=params();auto b=ball();
    sat_sphere3_ccd_rotating_result_t r={};
    // Rotation-only transient hit with stationary sphere, no endpoints
    // overlap. The kinematic angular surface velocity launches the ball.
    assert(sat_sphere3_ccd_step_rotating(&b,&zero,&blade,&yaw,1,&p,&r)==SAT_OK);
    printf("rotating blade: impacts=%u elapsed=%d remaining=%d block=%u vx=%d vz=%d\n",
        r.step.impacts,r.step.elapsed,r.step.remaining,r.blocked_reason,b.velocity.x,b.velocity.z);
    assert(r.step.impacts==1&&r.step.remaining==0&&!r.blocked_reason);
    assert(b.velocity.z < -2*F&&b.position.z < -2*F);
    assert(r.step.conservative_hits==1);
    // Zero-angular wrapper must be bit-identical to the previous step.
    auto wall=blade;wall.box.center={5*F,0,0};wall.box.half={F/4,8*F,8*F};
    b=ball();b.position={0,0,0};b.velocity={10*F,0,0};
    auto old=b;sat_sphere3_ccd_result_t previous={};
    assert(sat_sphere3_ccd_step(&old,&zero,&wall,1,&p.step,&previous)==SAT_OK);
    assert(sat_sphere3_ccd_step_rotating(&b,&zero,&wall,&zero,1,&p,&r)==SAT_OK);
    assert(memcmp(&b,&old,sizeof(b))==0&&r.step.elapsed==previous.elapsed&&
        r.step.impacts==previous.impacts&&r.step.remaining==previous.remaining);
    // Budget exhaustion does not apply a remote impulse.
    b=ball();old=b;p.max_samples=1;
    assert(sat_sphere3_ccd_step_rotating(&b,&zero,&blade,&yaw,1,&p,&r)==SAT_OK);
    assert(r.blocked_reason==SAT_SPHERE3_CCD_ROT_BLOCK_BUDGET&&
        r.blocked_collider==0&&r.step.remaining==F&&!r.step.impacts);
    assert(memcmp(&b,&old,sizeof(b))==0);
    // Retry same original path with a larger budget.
    p.max_samples=128;
    assert(sat_sphere3_ccd_step_rotating(&b,&zero,&blade,&yaw,1,&p,&r)==SAT_OK);
    assert(r.step.impacts==1&&!r.step.remaining);
    // Strict gap policy blocks speculative impulse at an early sample.
    b=ball();p.contact_slop=0;
    assert(sat_sphere3_ccd_step_rotating(&b,&zero,&blade,&yaw,1,&p,&r)==SAT_OK);
    assert(r.blocked_reason==SAT_SPHERE3_CCD_ROT_BLOCK_GAP&&
        r.step.elapsed>0&&r.step.remaining>0&&!r.step.impacts&&b.velocity.z==0);
    // Resume from nonzero elapsed using original basis and center.
    p.contact_slop=128;p.start_time=r.step.elapsed;p.step.duration=r.step.remaining;
    assert(sat_sphere3_ccd_step_rotating(&b,&zero,&blade,&yaw,1,&p,&r)==SAT_OK);
    assert(r.step.impacts==1&&!r.step.remaining&&b.velocity.z < -2*F);
    // A partial step at nonzero time must preserve full-tick angle and
    // angular surface speed, even if a separate collider was resolved.
    auto resumed=b;
    b=ball();p=params();p.step.duration=F/4;
    assert(sat_sphere3_ccd_step_rotating(&b,&zero,&blade,&yaw,1,&p,&r)==SAT_OK);
    assert(!r.step.impacts&&!r.step.remaining);
    p.start_time=F/4;p.step.duration=3*F/4;
    assert(sat_sphere3_ccd_step_rotating(&b,&zero,&blade,&yaw,1,&p,&r)==SAT_OK);
    assert(r.step.impacts==1&&!r.step.remaining);
    assert(near(b.velocity.z,resumed.velocity.z,128)&&near(b.position.z,resumed.position.z,256));
    // Two impacts in the same tick: moving blade launches the sphere,
    // then a stationary wall stops it. Wall is listed first.
    auto back=blade;back.box.center={0,0,-2*F};
    back.box.half={8*F,8*F,F/8};back.restitution=0;
    sat_sphere3_ccd_collider_t arena[]={back,blade};
    const sat_vec3_t spins[]={zero,yaw};
    p=params();b=ball();
    assert(sat_sphere3_ccd_step_rotating(&b,&zero,arena,spins,2,&p,&r)==SAT_OK);
    assert(r.step.impacts==2&&r.step.last_collider==0&&!r.step.remaining&&!r.blocked_reason);
    assert(near(b.velocity.z,0,8)&&near(b.position.z,SAT_FX16(-2+0.125+1.0/12),256));
    // Simultaneous translation and rotation. A box carrying the sphere
    // start frame's linear velocity still delivers an angular kick.
    auto translating=blade;translating.velocity.x=F;
    p=params();b=ball();b.velocity.x=F;
    assert(sat_sphere3_ccd_step_rotating(&b,&zero,&translating,&yaw,1,&p,&r)==SAT_OK);
    assert(r.step.impacts==1&&!r.step.remaining&&b.velocity.z < -2*F);
    // Sample geometry at absolute time gives signed penetration and
    // separation without a discrete intersection requirement.
    sat_sphere_t s={ball().position,F/12};
    sat_obb3_rot_sphere_sample_t sample={};
    assert(sat_obb3_sphere_rotating_sample(&blade.box,&s,&yaw,0,&sample)==SAT_OK&&sample.signed_gap>0);
    assert(sat_obb3_sphere_rotating_sample(&blade.box,&s,&yaw,F/2,&sample)==SAT_OK&&sample.signed_gap<0);
    assert(sat_obb3_sphere_rotating_sample(&blade.box,&s,&yaw,F,&sample)==SAT_OK&&sample.signed_gap>0);
    // Validate all angular inputs and original time range transactionally.
    p=params();b=ball();old=b;const sat_vec3_t bad={0,F/2+1,0};
    r.step.elapsed=777;
    assert(sat_sphere3_ccd_step_rotating(&b,&zero,&blade,&bad,1,&p,&r)==SAT_ERR_INVALID_ARG);
    assert(memcmp(&b,&old,sizeof(b))==0&&r.step.elapsed==777);
    p.start_time=1;
    assert(sat_sphere3_ccd_step_rotating(&b,&zero,&blade,&yaw,1,&p,&r)==SAT_ERR_INVALID_ARG);
    assert(memcmp(&b,&old,sizeof(b))==0&&r.step.elapsed==777);
    puts("sphere3 rotating CCD step: OK");
}
