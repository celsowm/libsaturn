#include "saturn/obb3.h"
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
static bool near(int32_t a,int32_t b,int t=16){
    const int64_t d=int64_t(a)-b;return d>=-t&&d<=t;
}
static sat_obb3_t box(sat_fx16_t x=0){
    return {{x,0,0},{SAT_FX16_ONE,SAT_FX16_ONE,SAT_FX16_ONE},
        {{SAT_FX16_ONE,0,0},{0,SAT_FX16_ONE,0},{0,0,SAT_FX16_ONE}}};
}
int main(){
    sat_obb3_t a=box(),b=box(SAT_FX16(1.5));
    sat_obb3_contact_t h={};uint8_t found=0;
    assert(sat_obb3_contact(&a,&b,&h,&found)==SAT_OK&&found);
    assert(h.normal.x==SAT_FX16_ONE&&h.depth==SAT_FX16(0.5)&&h.feature==0);
    assert(sat_obb3_contact(&b,&a,&h,&found)==SAT_OK&&found);
    assert(h.normal.x==-SAT_FX16_ONE);
    b.center.x=SAT_FX16(2);assert(sat_obb3_contact(&a,&b,&h,&found)==SAT_OK&&found&&h.depth==0);
    b.center.x+=1;assert(sat_obb3_contact(&a,&b,&h,&found)==SAT_OK&&!found);
    // Y-axis rotation, matrix columns rather than rows.
    const sat_fx16_t c=SAT_FX16(0.70710678);
    sat_mat4_t m={};m.m[0]=c;m.m[2]=c;m.m[5]=SAT_FX16_ONE;
    m.m[8]=-c;m.m[10]=c;m.m[15]=SAT_FX16_ONE;m.m[3]=SAT_FX16(2.2);
    assert(sat_obb3_from_matrix(&m,&a.half,&b)==SAT_OK);
    assert(b.axis[0].z==-c&&b.center.x==m.m[3]);
    assert(sat_obb3_contact(&a,&b,&h,&found)==SAT_OK&&found);
    assert(near(h.depth,SAT_FX16(0.21421356)));
    b.center.x=SAT_FX16(2.5);
    assert(sat_obb3_contact(&a,&b,&h,&found)==SAT_OK&&!found);
    // Sphere exterior face, edge, corner, interior, exact tangent and miss.
    sat_sphere_t s={{SAT_FX16(1.25),0,0},SAT_FX16(0.5)};
    sat_vec3_t point={};
    assert(sat_obb3_sphere_contact(&a,&s,&h,&point,&found)==SAT_OK&&found);
    assert(h.normal.x==SAT_FX16_ONE&&h.depth==SAT_FX16(0.25)&&point.x==SAT_FX16_ONE);
    s.center.y=SAT_FX16(1.25);
    assert(sat_obb3_sphere_contact(&a,&s,&h,&point,&found)==SAT_OK&&found);
    assert(near(h.normal.x,c)&&near(h.normal.y,c)&&near(h.depth,SAT_FX16(0.1464466)));
    s.center.z=SAT_FX16(1.25);
    assert(sat_obb3_sphere_contact(&a,&s,&h,&point,&found)==SAT_OK&&found);
    assert(near(h.depth,SAT_FX16(0.0669873)));
    s.center={0,0,0};
    assert(sat_obb3_sphere_contact(&a,&s,&h,&point,&found)==SAT_OK&&found);
    assert(h.feature==1&&h.depth==SAT_FX16(1.5)&&point.x==SAT_FX16_ONE);
    s.center={SAT_FX16(1.5),0,0};
    assert(sat_obb3_sphere_contact(&a,&s,&h,nullptr,&found)==SAT_OK&&found&&h.depth==0);
    s.center.x+=1;assert(sat_obb3_sphere_contact(&a,&s,&h,nullptr,&found)==SAT_OK&&!found);
    // A sphere in the rotated box's local +X direction.
    b.center={0,0,0};s.center={SAT_FX16(0.883883),0,-SAT_FX16(0.883883)};
    assert(sat_obb3_sphere_contact(&b,&s,&h,&point,&found)==SAT_OK&&found);
    assert(near(h.normal.x,c)&&near(h.normal.z,-c)&&near(h.depth,SAT_FX16(0.25)));
    // Invalid basis/reflection and range errors must leave outputs unchanged.
    b.axis[2].x=-b.axis[2].x;b.axis[2].z=-b.axis[2].z;
    found=42;assert(sat_obb3_contact(&a,&b,&h,&found)==SAT_ERR_INVALID_ARG&&found==42);
    s.center.x=INT32_MIN;
    assert(sat_obb3_sphere_contact(&a,&s,&h,&point,&found)==SAT_ERR_INVALID_ARG&&found==42);
    m.m[0]=SAT_FX16(2);assert(sat_obb3_from_matrix(&m,&a.half,&b)==SAT_ERR_INVALID_ARG);
    puts("obb3: OK");
}
