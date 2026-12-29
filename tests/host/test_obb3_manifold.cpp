#include "saturn/obb3.h"
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
static bool near(int32_t a,int32_t b,int t=24){
    const int64_t d=int64_t(a)-b;return d>=-t&&d<=t;
}
static sat_obb3_t box(){
    return {{0,0,0},{SAT_FX16_ONE,SAT_FX16_ONE,SAT_FX16_ONE},
        {{SAT_FX16_ONE,0,0},{0,SAT_FX16_ONE,0},{0,0,SAT_FX16_ONE}}};
}
static void distinct(const sat_obb3_manifold_t& m){
    for(int i=0;i<m.count;++i)for(int j=0;j<i;++j){
        const auto a=m.points[i].point,b=m.points[j].point;
        assert(a.x!=b.x||a.y!=b.y||a.z!=b.z);
    }
}
int main(){
    auto a=box(),b=box();b.center.y=SAT_FX16(1.5);
    sat_obb3_manifold_t m={};uint8_t found=0;
    assert(sat_obb3_manifold(&a,&b,&m,&found)==SAT_OK&&found);
    assert(m.count==4&&!m.approximate&&m.axis.normal.y==SAT_FX16_ONE);
    distinct(m);
    for(int i=0;i<m.count;++i){
        const auto p=m.points[i];
        assert(p.point.y==SAT_FX16(0.75)&&p.depth==SAT_FX16(0.5));
        assert(p.point.x==SAT_FX16_ONE||p.point.x==-SAT_FX16_ONE);
        assert(p.point.z==SAT_FX16_ONE||p.point.z==-SAT_FX16_ONE);
    }
    assert(sat_obb3_manifold(&b,&a,&m,&found)==SAT_OK&&found&&m.count==4);
    assert(m.axis.normal.y==-SAT_FX16_ONE&&m.points[0].point.y==SAT_FX16(0.75));
    // Partial overlap must clip to the shared patch, not the full incident quad.
    b.center.x=SAT_FX16(0.5);
    assert(sat_obb3_manifold(&a,&b,&m,&found)==SAT_OK&&found&&m.count==4);
    for(int i=0;i<m.count;++i)
        assert(m.points[i].point.x>=-SAT_FX16(0.5)&&m.points[i].point.x<=SAT_FX16_ONE);
    // Rotate around normal, producing an octagonal face intersection.
    const sat_fx16_t c=SAT_FX16(0.70710678);
    b.center.x=0;b.axis[0]={c,0,-c};b.axis[2]={c,0,c};
    assert(sat_obb3_manifold(&a,&b,&m,&found)==SAT_OK&&found);
    assert(m.count==4&&!m.approximate);distinct(m);
    auto first=m;
    assert(sat_obb3_manifold(&a,&b,&m,&found)==SAT_OK&&found);
    for(int i=0;i<m.count;++i){
        assert(m.points[i].point.x==first.points[i].point.x&&
            m.points[i].point.z==first.points[i].point.z);
        assert(near(m.points[i].point.y,SAT_FX16(0.75)));
        assert(m.points[i].point.x<=SAT_FX16_ONE+2&&m.points[i].point.x>=-SAT_FX16_ONE-2);
        assert(m.points[i].point.z<=SAT_FX16_ONE+2&&m.points[i].point.z>=-SAT_FX16_ONE-2);
    }
    // Touching and separated.
    b=box();b.center.y=SAT_FX16(2);
    assert(sat_obb3_manifold(&a,&b,&m,&found)==SAT_OK&&found&&m.count==4);
    assert(m.points[0].depth==0);
    b.center.y+=1;
    assert(sat_obb3_manifold(&a,&b,&m,&found)==SAT_OK&&!found&&m.count==4);
    // Two long skew rods: selected cross axis must yield finite edge contact.
    a=box();b=box();
    a.half=b.half={SAT_FX16(4),SAT_FX16(0.2),SAT_FX16(0.2)};
    b.axis[0]={0,c,c};b.axis[1]={c,SAT_FX16(0.5),-SAT_FX16(0.5)};
    b.axis[2]={-c,SAT_FX16(0.5),-SAT_FX16(0.5)};
    b.center={0,-SAT_FX16(0.35355339),SAT_FX16(0.35355339)};
    assert(sat_obb3_manifold(&a,&b,&m,&found)==SAT_OK&&found);
    assert(m.axis.feature>=6&&m.count==1&&!m.approximate&&m.points[0].depth>0);
    assert(near(m.points[0].point.x,0,64));
    // Invalid input transactional.
    b.axis[0]={};found=42;
    assert(sat_obb3_manifold(&a,&b,&m,&found)==SAT_ERR_INVALID_ARG&&found==42&&m.count==1);
    puts("obb3 manifold: OK");
}
