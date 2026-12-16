#include "saturn/sphere3_ccd.h"
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static constexpr int32_t F=SAT_FX16_ONE;
static const sat_vec3_t zero={};
static sat_rigidbody3_t body(sat_fx16_t mass_inverse,const sat_vec3_t& position,
    const sat_vec3_t& velocity,const sat_vec3_t& inertia=zero){
    sat_rigidbody3_t b={};
    assert(sat_rigidbody3_init(&b,mass_inverse,&inertia)==SAT_OK);
    b.position=position;b.velocity=velocity;return b;
}
static sat_sphere3_ccd_pair_params_t parameters(){
    return {{F/2,F,0,128,8},{F,F,F},F,0,128,128};
}
static bool near(int64_t a,int64_t b,int tolerance=128){
    int64_t d=a-b;return d>=-tolerance&&d<=tolerance;
}
static bool complete(const sat_sphere3_ccd_pair_result_t& r){
    return !r.remaining&&!r.exhausted&&!r.blocked_reason;
}
int main(){
    auto p=parameters();sat_sphere3_ccd_pair_result_t r={};
    // Equal masses, elastic head-on: swap linear velocities even though
    // the sphere's discrete endpoint would have crossed the whole box.
    auto ball=body(F,{-5*F,0,0},{10*F,0,0});
    auto car=body(F,zero,zero);
    assert(sat_sphere3_ccd_step_pair(&ball,&car,&zero,&zero,&p,&r)==SAT_OK);
    assert(complete(r)&&r.impacts==1&&r.elapsed==F);
    assert(ball.velocity.x==0&&car.velocity.x==10*F);
    assert(near(ball.position.x,SAT_FX16(-1.5),256)&&near(car.position.x,SAT_FX16(6.5),256));
    assert(r.last_contact.normal_impulse==10*F);
    // Unequal masses and opposite velocities: momentum of mass 1 + mass 2
    // is conserved to fixed-point precision.
    ball=body(F,{-5*F,0,0},{6*F,0,0});car=body(F/2,zero,{-2*F,0,0});
    assert(sat_sphere3_ccd_step_pair(&ball,&car,&zero,&zero,&p,&r)==SAT_OK);
    assert(complete(r)&&r.impacts==1);
    assert(near(ball.velocity.x,SAT_FX16(-14.0/3),4)&&near(car.velocity.x,SAT_FX16(10.0/3),4));
    assert(near(int64_t(ball.velocity.x)+2*int64_t(car.velocity.x),2*F,4));
    // Inelastic equal-mass collision: common velocity, no tunnelling.
    p.restitution=0;
    ball=body(F,{-5*F,0,0},{10*F,0,0});car=body(F,zero,zero);
    assert(sat_sphere3_ccd_step_pair(&ball,&car,&zero,&zero,&p,&r)==SAT_OK);
    assert(complete(r)&&r.impacts==1&&ball.velocity.x==5*F&&car.velocity.x==5*F);
    assert(car.position.x-ball.position.x>=SAT_FX16(1.5)-4);
    // Off-center hit transfers angular impulse to the box; radial normal
    // should not spin the sphere. Check total linear momentum.
    p=parameters();const sat_vec3_t inertia={F/16,F/16,F/16};
    ball=body(F,{-4*F,F/2,0},{5*F,0,0},inertia);
    car=body(F,zero,zero,inertia);
    assert(sat_sphere3_ccd_step_pair(&ball,&car,&zero,&zero,&p,&r)==SAT_OK);
    assert(complete(r)&&r.impacts>=1&&car.angular_velocity.z<0);
    assert(near(ball.angular_velocity.z,0,4));
    assert(near(int64_t(ball.velocity.x)+car.velocity.x,5*F,8));
    assert(car.orientation.z<0); // post-impact orientation really drifts
    // Friction transfers angular impulse and preserves total linear momentum.
    p.restitution=0;p.friction=F/2;
    ball=body(F,{-2*F,0,0},{F,F/4,0},inertia);
    car=body(F,zero,zero,inertia);
    assert(sat_sphere3_ccd_step_pair(&ball,&car,&zero,&zero,&p,&r)==SAT_OK);
    assert(complete(r)&&r.impacts>=1&&r.last_contact.friction_impulse>0);
    assert(ball.angular_velocity.z<0&&car.angular_velocity.z!=0);
    assert(near(int64_t(ball.velocity.x)+car.velocity.x,F,8));
    assert(near(int64_t(ball.velocity.y)+car.velocity.y,F/4,8));
    // Rotating dynamic blade launches a stationary sphere and loses
    // angular speed in return. There are no initial positional contacts.
    p=parameters();p.step.radius=F/12;p.box_half={4*F,F/4,F/12};
    ball=body(F,{3*F,0,SAT_FX16(-.76)},zero);
    car=body(F/8,zero,zero,{F/64,F/64,F/64});
    car.angular_velocity.y=F/2;
    assert(sat_sphere3_ccd_step_pair(&ball,&car,&zero,&zero,&p,&r)==SAT_OK);
    printf("dynamic blade: impacts=%u remaining=%d blocked=%u ball_vz=%d car_omega_y=%d\n",
        r.impacts,r.remaining,r.blocked_reason,ball.velocity.z,car.angular_velocity.y);
    assert(complete(r)&&r.impacts>=1&&ball.velocity.z < -F);
    assert(car.angular_velocity.y<F/2&&car.velocity.z>0);
    assert(near(int64_t(ball.velocity.z)+8*int64_t(car.velocity.z),0,16));
    // Rotational budget stops the pair without applying a remote impulse.
    ball=body(F,{3*F,0,SAT_FX16(-.76)},zero);
    car=body(F/8,zero,zero,{F/64,F/64,F/64});car.angular_velocity.y=F/2;
    auto old_ball=ball,old_car=car;p.max_samples=1;
    assert(sat_sphere3_ccd_step_pair(&ball,&car,&zero,&zero,&p,&r)==SAT_OK);
    assert(r.blocked_reason==SAT_SPHERE3_CCD_PAIR_BLOCK_BUDGET&&r.remaining==F&&!r.impacts);
    assert(memcmp(&ball,&old_ball,sizeof(ball))==0&&memcmp(&car,&old_car,sizeof(car))==0);
    // With zero separation bias the rotating surface can keep reporting a
    // zero-time candidate. The impact budget must stop unchecked drift.
    p.max_samples=128;p.step.max_impacts=1;p.step.separation_bias=0;p.restitution=0;
    ball=old_ball;car=old_car;
    assert(sat_sphere3_ccd_step_pair(&ball,&car,&zero,&zero,&p,&r)==SAT_OK);
    assert(r.exhausted&&r.impacts==1&&r.remaining>0&&r.elapsed+r.remaining==F);
    // Retrying from returned dynamic bodies with a usable bias is bounded.
    p.step.duration=r.remaining;p.step.max_impacts=8;p.step.separation_bias=128;
    assert(sat_sphere3_ccd_step_pair(&ball,&car,&zero,&zero,&p,&r)==SAT_OK);
    assert(r.elapsed+r.remaining==p.step.duration&&r.impacts<=p.step.max_impacts);
    assert(complete(r)||r.exhausted||r.blocked_reason!=SAT_SPHERE3_CCD_PAIR_BLOCK_NONE);
    // Strict gap threshold stops a translational conservative cast early.
    // Resume both returned bodies, with zero kicks, and relaxed contact slop.
    p=parameters();p.contact_slop=0;
    ball=body(F,{-5*F,0,0},{9*F,0,0});car=body(F,zero,zero);
    const sat_vec3_t kick={F,0,0};
    assert(sat_sphere3_ccd_step_pair(&ball,&car,&kick,&zero,&p,&r)==SAT_OK);
    assert(r.blocked_reason==SAT_SPHERE3_CCD_PAIR_BLOCK_GAP&&r.remaining>0&&r.elapsed>0&&!r.impacts);
    assert(ball.velocity.x==10*F&&car.velocity.x==0);
    p.step.duration=r.remaining;p.contact_slop=128;
    assert(sat_sphere3_ccd_step_pair(&ball,&car,&zero,&zero,&p,&r)==SAT_OK);
    assert(complete(r)&&r.impacts==1&&car.velocity.x==10*F&&ball.velocity.x==0);
    // Initial penetration correction is mass weighted, separating velocity
    // is not impulsed; initial separating touch is ignored altogether.
    p=parameters();ball=body(F,{-F,0,0},{-F,0,0});car=body(F/2,zero,zero);
    assert(sat_sphere3_ccd_step_pair(&ball,&car,&zero,&zero,&p,&r)==SAT_OK);
    assert(complete(r)&&r.impacts==1&&ball.velocity.x==-F&&car.velocity.x==0);
    assert(ball.position.x<-2*F&&car.position.x>0);
    ball=body(F,{-SAT_FX16(1.5),0,0},{-F,0,0});car=body(F,zero,zero);
    assert(sat_sphere3_ccd_step_pair(&ball,&car,&zero,&zero,&p,&r)==SAT_OK);
    assert(complete(r)&&!r.impacts&&ball.position.x==-SAT_FX16(2.5));
    // Initial box orientation, with a quaternion within rigidbody tolerance
    // but not exactly unit; generating a normalized pose must work.
    p.box_half={2*F,F/4,F/4};
    car=body(F,zero,zero);car.orientation={0,SAT_FX16(.706),0,SAT_FX16(.706)};
    ball=body(F,{0,0,-4*F},{0,0,6*F});
    assert(sat_sphere3_ccd_step_pair(&ball,&car,&zero,&zero,&p,&r)==SAT_OK);
    assert(complete(r)&&r.impacts==1&&car.velocity.z>5*F);
    // No-contact step exactly follows individual fixed-tick integrators.
    p=parameters();ball=body(F,{-5*F,8*F,0},{F,0,0});car=body(F,zero,{0,F,0});
    ball.angular_velocity.y=F/4;car.angular_velocity.x=-F/4;
    old_ball=ball;old_car=car;
    assert(sat_rigidbody3_step(&old_ball,&kick)==SAT_OK&&sat_rigidbody3_step(&old_car,&zero)==SAT_OK);
    assert(sat_sphere3_ccd_step_pair(&ball,&car,&kick,&zero,&p,&r)==SAT_OK);
    assert(complete(r)&&!r.impacts&&memcmp(&ball,&old_ball,sizeof(ball))==0&&
        memcmp(&car,&old_car,sizeof(car))==0);
    // Late solver failure after drifting is atomic for both bodies.
    p=parameters();p.friction=F;p.restitution=0;
    ball=body(F,{-5*F,0,0},{10*F,2*F,0},{20*F,20*F,20*F});
    // Wide face keeps the hit at the contact despite tangential motion.
    p.box_half={F,4*F,F};
    car=body(F,zero,zero);old_ball=ball;old_car=car;r.elapsed=999;
    assert(sat_sphere3_ccd_step_pair(&ball,&car,&zero,&zero,&p,&r)==SAT_ERR_CAPACITY);
    assert(r.elapsed==999&&memcmp(&ball,&old_ball,sizeof(ball))==0&&memcmp(&car,&old_car,sizeof(car))==0);
    // Invalid reciprocal masses, shapes, and aliases.
    p.box_half.x=0;
    assert(sat_sphere3_ccd_step_pair(&ball,&car,&zero,&zero,&p,&r)==SAT_ERR_INVALID_ARG);
    p=parameters();
    assert(sat_sphere3_ccd_step_pair(&ball,&ball,&zero,&zero,&p,&r)==SAT_ERR_INVALID_ARG);
    car.inverse_mass=0;
    assert(sat_sphere3_ccd_step_pair(&ball,&car,&zero,&zero,&p,&r)==SAT_ERR_INVALID_ARG);
    assert(r.elapsed==999&&memcmp(&ball,&old_ball,sizeof(ball))==0);
    puts("sphere3 dynamic pair CCD: OK");
}
