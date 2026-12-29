#include "saturn/contact3.h"
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
static bool near(int32_t a,int32_t b,int t=32){
    int64_t d=int64_t(a)-b;return d>=-t&&d<=t;
}
static sat_rigidbody3_t body(sat_fx16_t im,sat_fx16_t ii){
    sat_rigidbody3_t b={};const sat_vec3_t i={ii,ii,ii};
    assert(sat_rigidbody3_init(&b,im,&i)==SAT_OK);return b;
}
static sat_contact3_patch_t patch(){
    sat_contact3_patch_t p={};
    p.normal.y=SAT_FX16_ONE;p.count=4;p.iterations=16;
    p.points[0].point={-SAT_FX16_ONE,0,-SAT_FX16_ONE};
    p.points[1].point={ SAT_FX16_ONE,0, SAT_FX16_ONE};
    p.points[2].point={ SAT_FX16_ONE,0,-SAT_FX16_ONE};
    p.points[3].point={-SAT_FX16_ONE,0, SAT_FX16_ONE};
    return p;
}
int main(){
    auto a=body(0,0),b=body(SAT_FX16_ONE,SAT_FX16_ONE);
    auto p=patch();sat_contact3_patch_result_t r={};
    b.position.y=SAT_FX16_ONE;b.velocity.y=-SAT_FX16(0.125);
    assert(sat_contact3_solve_patch(&a,&b,&p,&r)==SAT_OK);
    assert(near(b.velocity.y,0,64)&&near(b.angular_velocity.x,0,64)&&near(b.angular_velocity.z,0,64));
    int64_t sum=0;for(int i=0;i<4;++i){assert(r.normal_impulse[i]>=0);sum+=r.normal_impulse[i];}
    assert(near(int32_t(sum),SAT_FX16(0.125),64));
    // Frozen restitution target: no repeated bounce energy across iterations.
    b=body(SAT_FX16_ONE,SAT_FX16_ONE);b.position.y=SAT_FX16_ONE;
    b.velocity.y=-SAT_FX16(0.125);p.restitution=SAT_FX16(0.5);
    assert(sat_contact3_solve_patch(&a,&b,&p,&r)==SAT_OK);
    assert(near(b.velocity.y,SAT_FX16(0.0625),64));
    // Diagonal slip with locked inertia isolates the two-tangent disk.
    b=body(SAT_FX16_ONE,0);p=patch();p.count=1;p.friction=SAT_FX16(0.5);
    b.velocity={SAT_FX16(0.5),-SAT_FX16(0.25),SAT_FX16(0.5)};
    assert(sat_contact3_solve_patch(&a,&b,&p,&r)==SAT_OK);
    const auto j=r.friction_impulse[0];
    assert(j.x<0&&j.z<0&&near(j.x,j.z));
    assert(int64_t(j.x)*j.x+int64_t(j.z)*j.z<=int64_t(SAT_FX16(0.125))*SAT_FX16(0.125));
    // Correct deepest penetration once, not once per point or iteration.
    b=body(SAT_FX16_ONE,0);p=patch();p.correction_fraction=SAT_FX16(0.5);
    for(int i=0;i<4;++i)p.points[i].depth=SAT_FX16(0.25);
    assert(sat_contact3_solve_patch(&a,&b,&p,&r)==SAT_OK);
    assert(b.position.y==SAT_FX16(0.125)&&r.corrected_depth==SAT_FX16(0.125));
    // Repeated gravity kicks at a fixed support patch, no warm start.
    b=body(SAT_FX16_ONE,SAT_FX16_ONE);b.position.y=SAT_FX16_ONE;p=patch();
    for(int i=0;i<1000;++i){
        b.velocity.y-=SAT_FX16(0.002);
        assert(sat_contact3_solve_patch(&a,&b,&p,&r)==SAT_OK);
        assert(near(b.velocity.y,0,64)&&near(b.angular_velocity.x,0,64)&&near(b.angular_velocity.z,0,64));
    }
    // Invalid duplicate and iteration limit leave bodies/result untouched.
    p.points[1]=p.points[0];r.corrected_depth=123;
    const auto saved=b;
    assert(sat_contact3_solve_patch(&a,&b,&p,&r)==SAT_ERR_INVALID_ARG);
    assert(r.corrected_depth==123&&b.velocity.y==saved.velocity.y);
    p=patch();p.iterations=17;
    assert(sat_contact3_solve_patch(&a,&b,&p,&r)==SAT_ERR_INVALID_ARG);
    // A very large off-center impact exceeds angular cap atomically.
    b=body(SAT_FX16_ONE,SAT_FX16_ONE);p=patch();p.count=1;
    b.velocity.y=-SAT_FX16(8);
    assert(sat_contact3_solve_patch(&a,&b,&p,&r)==SAT_ERR_CAPACITY);
    assert(b.velocity.y==-SAT_FX16(8)&&b.angular_velocity.x==0&&r.corrected_depth==123);
    puts("contact3 patch: OK");
}
