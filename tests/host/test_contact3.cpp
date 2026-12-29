#include "saturn/contact3.h"
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
static const sat_vec3_t zero={};
static bool near(int32_t a,int32_t b,int t=12){
    const int64_t d=int64_t(a)-b;return d>=-t&&d<=t;
}
static sat_rigidbody3_t body(sat_fx16_t im,sat_fx16_t ii=0){
    sat_rigidbody3_t b={};const sat_vec3_t i={ii,ii,ii};
    assert(sat_rigidbody3_init(&b,im,&i)==SAT_OK);return b;
}
static sat_contact3_constraint_t contact(){
    sat_contact3_constraint_t c={};
    c.normal.x=SAT_FX16_ONE;return c;
}
int main(){
    auto a=body(SAT_FX16_ONE),b=body(SAT_FX16_ONE);
    auto c=contact();sat_contact3_result_t r={};
    a.velocity.x=SAT_FX16(0.5);c.restitution=SAT_FX16_ONE;
    assert(sat_contact3_solve(&a,&b,&c,&r)==SAT_OK);
    assert(a.velocity.x==0&&b.velocity.x==SAT_FX16(0.5));
    assert(r.normal_impulse==SAT_FX16(0.5));
    // Inelastic impact against fixed wall, with Coulomb-limited slip.
    a=body(SAT_FX16_ONE);b=body(0);c=contact();
    a.velocity={SAT_FX16(0.5),SAT_FX16(0.5),0};c.friction=SAT_FX16(0.25);
    assert(sat_contact3_solve(&a,&b,&c,&r)==SAT_OK);
    assert(a.velocity.x==0&&a.velocity.y==SAT_FX16(0.375));
    assert(r.friction_impulse==SAT_FX16(0.125)&&b.velocity.y==0);
    // Off-center impact: angular effective mass = 1 + 1.
    a=body(SAT_FX16_ONE,SAT_FX16_ONE);b=body(0);c=contact();
    a.velocity.x=SAT_FX16(0.5);c.point.y=SAT_FX16_ONE;
    assert(sat_contact3_solve(&a,&b,&c,&r)==SAT_OK);
    assert(near(r.normal_impulse,SAT_FX16(0.25)));
    assert(near(a.velocity.x,SAT_FX16(0.25)));
    assert(near(a.angular_velocity.z,SAT_FX16(0.25)));
    // Restitution threshold and mass-weighted correction.
    a=body(SAT_FX16_ONE);b=body(SAT_FX16(0.5));c=contact();
    a.velocity.x=SAT_FX16(0.125);c.restitution=SAT_FX16_ONE;
    c.bounce_threshold=SAT_FX16(0.25);
    c.depth=SAT_FX16(0.5);c.penetration_slop=SAT_FX16(0.125);
    c.correction_fraction=SAT_FX16_ONE;
    assert(sat_contact3_solve(&a,&b,&c,&r)==SAT_OK);
    assert(near(a.velocity.x,b.velocity.x));
    assert(near(a.position.x,-SAT_FX16(0.25))&&near(b.position.x,SAT_FX16(0.125)));
    // Separating and immovable pairs.
    a=body(SAT_FX16_ONE);b=body(0);c=contact();a.velocity.x=-SAT_FX16_ONE;
    assert(sat_contact3_solve(&a,&b,&c,&r)==SAT_OK&&r.normal_impulse==0);
    a=body(0);b=body(0);a.velocity.x=SAT_FX16_ONE;
    assert(sat_contact3_solve(&a,&b,&c,&r)==SAT_OK&&r.normal_impulse==0);
    // Prescribed wall velocity transfers motion without changing wall.
    a=body(SAT_FX16_ONE);b=body(0);b.velocity.x=-SAT_FX16(0.25);
    assert(sat_contact3_solve(&a,&b,&c,&r)==SAT_OK);
    assert(a.velocity.x==b.velocity.x);
    // Failed angular kick leaves BOTH bodies and result unchanged.
    a=body(SAT_FX16_ONE,SAT_FX16_ONE);b=body(0);c=contact();
    a.velocity.x=SAT_FX16(4);c.point.y=SAT_FX16_ONE;r.normal_impulse=123;
    assert(sat_contact3_solve(&a,&b,&c,&r)==SAT_ERR_CAPACITY);
    assert(a.velocity.x==SAT_FX16(4)&&a.angular_velocity.z==0&&
        b.velocity.x==0&&r.normal_impulse==123);
    c.normal=zero;
    assert(sat_contact3_solve(&a,&b,&c,&r)==SAT_ERR_INVALID_ARG);
    puts("contact3: OK");
}
