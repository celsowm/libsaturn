#include "saturn/rigidbody3.h"
#include <assert.h>
#include <stdint.h>
#include <stdio.h>

static bool near(sat_fx16_t a,sat_fx16_t b,int tolerance=8) {
    int64_t d=int64_t(a)-b;return d>=-tolerance&&d<=tolerance;
}
int main() {
    sat_rigidbody3_t b{};
    const sat_vec3_t inertia={SAT_FX16(0.5),SAT_FX16(0.25),SAT_FX16(0.125)};
    const sat_vec3_t zero={};
    assert(sat_rigidbody3_init(&b,SAT_FX16(0.5),&inertia)==SAT_OK);
    assert(b.orientation.w==SAT_FX16_ONE);
    const sat_vec3_t j={SAT_FX16_ONE,0,0}, p={0,SAT_FX16_ONE,0};
    assert(sat_rigidbody3_apply_impulse(&b,&j,&p)==SAT_OK);
    assert(b.velocity.x==SAT_FX16(0.5));
    assert(b.angular_velocity.z==-SAT_FX16(0.125));
    assert(sat_rigidbody3_step(&b,&zero)==SAT_OK);
    assert(b.position.x==SAT_FX16(0.5));
    assert(b.orientation.z<0);
    sat_mat4_t m{};
    assert(sat_rigidbody3_model_matrix(&b,&m)==SAT_OK);
    assert(m.m[4]<0&&m.m[3]==b.position.x&&m.m[15]==SAT_FX16_ONE);
    const sat_physics3_quat_t tiny={1,1,0,0};
    sat_physics3_quat_t q{};
    assert(sat_rigidbody3_normalize_quat(&tiny,&q)==SAT_OK);
    assert(near(q.x,SAT_FX16(0.70710678))&&q.x==q.y);
    // World Y axis maps to body X under a positive quarter-turn about Z.
    b.orientation={0,0,SAT_FX16(0.70710678),SAT_FX16(0.70710678)};
    b.angular_velocity=zero;
    const sat_vec3_t jy={0,SAT_FX16(0.5),0};
    assert(sat_rigidbody3_apply_angular_impulse(&b,&jy)==SAT_OK);
    assert(near(b.angular_velocity.y,SAT_FX16(0.25)));
    assert(near(b.angular_velocity.x,0));
    // A range failure must not partially apply the linear impulse.
    const sat_vec3_t bad={INT32_MAX,0,0};
    const sat_rigidbody3_t old=b;
    assert(sat_rigidbody3_apply_impulse(&b,&bad,&p)==SAT_ERR_CAPACITY);
    assert(b.velocity.x==old.velocity.x&&b.angular_velocity.y==old.angular_velocity.y);
    b.position.x=INT32_MAX;
    assert(sat_rigidbody3_step(&b,&zero)==SAT_ERR_CAPACITY);
    assert(b.position.x==INT32_MAX);
    // Long repeated integration retains a valid unit rotation.
    assert(sat_rigidbody3_init(&b,SAT_FX16_ONE,&inertia)==SAT_OK);
    b.angular_velocity={SAT_FX16(0.025),SAT_FX16(0.01),-SAT_FX16(0.02)};
    for(int i=0;i<100000;++i) assert(sat_rigidbody3_step(&b,&zero)==SAT_OK);
    assert(sat_rigidbody3_model_matrix(&b,&m)==SAT_OK);
    puts("rigidbody3: OK");
}
