#include "saturn/obb3.h"
#include <stdint.h>

namespace {
constexpr int64_t one=65536;
constexpr int64_t extent_limit=128*one;
constexpr int64_t center_limit=1024*one;
constexpr int64_t tolerance=one/512;
int64_t abs64(int64_t v){return v<0?-v:v;}
bool bounded(const sat_vec3_t& v,int64_t lim){
    return abs64(v.x)<=lim&&abs64(v.y)<=lim&&abs64(v.z)<=lim;
}
int64_t dot(const sat_vec3_t& a,const sat_vec3_t& b){
    return (int64_t(a.x)*b.x+int64_t(a.y)*b.y+int64_t(a.z)*b.z)/one;
}
sat_vec3_t cross(const sat_vec3_t& a,const sat_vec3_t& b){
    return {sat_fx16_t((int64_t(a.y)*b.z-int64_t(a.z)*b.y)/one),
        sat_fx16_t((int64_t(a.z)*b.x-int64_t(a.x)*b.z)/one),
        sat_fx16_t((int64_t(a.x)*b.y-int64_t(a.y)*b.x)/one)};
}
sat_vec3_t difference(const sat_vec3_t& a,const sat_vec3_t& b){
    return {a.x-b.x,a.y-b.y,a.z-b.z};
}
sat_vec3_t neg(const sat_vec3_t& v){return {-v.x,-v.y,-v.z};}
uint64_t length2(const sat_vec3_t& v){
    return uint64_t(int64_t(v.x)*v.x)+uint64_t(int64_t(v.y)*v.y)+
        uint64_t(int64_t(v.z)*v.z);
}
uint64_t isqrt(uint64_t n){
    uint64_t bit=uint64_t(1)<<62, root=0;
    while(bit>n)bit>>=2;
    while(bit){
        if(n>=root+bit){n-=root+bit;root=(root>>1)+bit;}
        else root>>=1;
        bit>>=2;
    }
    return root;
}
sat_vec3_t normalized(const sat_vec3_t& v){
    // Rescale short vectors before sqrt to avoid amplification of rounding.
    // All callers have bounded components; products fit in int64.
    int64_t x=v.x,y=v.y,z=v.z;
    uint64_t n=length2(v);
    if(!n)return {};
    while(n<uint64_t(one*one/4)){x*=2;y*=2;z*=2;n*=4;}
    const int64_t d=int64_t(isqrt(n));
    return {sat_fx16_t(x*one/d),sat_fx16_t(y*one/d),sat_fx16_t(z*one/d)};
}
bool valid_half(const sat_vec3_t& h){
    return h.x>0&&h.y>0&&h.z>0&&bounded(h,extent_limit);
}
bool valid(const sat_obb3_t& b){
    if(!bounded(b.center,center_limit)||!valid_half(b.half))return false;
    for(int i=0;i<3;++i){
        if(!bounded(b.axis[i],one+tolerance)||
           abs64(dot(b.axis[i],b.axis[i])-one)>tolerance)return false;
        for(int j=0;j<i;++j)
            if(abs64(dot(b.axis[i],b.axis[j]))>tolerance)return false;
    }
    return dot(cross(b.axis[0],b.axis[1]),b.axis[2])>one-4*tolerance;
}
sat_vec3_t world_vector(const sat_obb3_t& b,const sat_vec3_t& v){
    return {
        sat_fx16_t((int64_t(b.axis[0].x)*v.x+int64_t(b.axis[1].x)*v.y+
            int64_t(b.axis[2].x)*v.z)/one),
        sat_fx16_t((int64_t(b.axis[0].y)*v.x+int64_t(b.axis[1].y)*v.y+
            int64_t(b.axis[2].y)*v.z)/one),
        sat_fx16_t((int64_t(b.axis[0].z)*v.x+int64_t(b.axis[1].z)*v.y+
            int64_t(b.axis[2].z)*v.z)/one)};
}
int64_t projected_radius(const sat_obb3_t& b,const sat_vec3_t& n){
    return (int64_t(b.half.x)*abs64(dot(b.axis[0],n))+
        int64_t(b.half.y)*abs64(dot(b.axis[1],n))+
        int64_t(b.half.z)*abs64(dot(b.axis[2],n)))/one;
}
bool test_axis(const sat_obb3_t& a,const sat_obb3_t& b,
    const sat_vec3_t& d,const sat_vec3_t& axis,uint8_t feature,
    sat_obb3_contact_t& best){
    if(length2(axis)<uint64_t((one/1024)*(one/1024)))return true;
    const sat_vec3_t n=normalized(axis);
    const int64_t signed_d=dot(d,n);
    const int64_t depth=projected_radius(a,n)+projected_radius(b,n)-abs64(signed_d);
    if(depth<0)return false;
    if(depth<best.depth){
        best.normal=signed_d<0?neg(n):n;
        best.depth=sat_fx16_t(depth);
        best.feature=feature;
    }
    return true;
}
}

sat_result_t sat_obb3_from_matrix(const sat_mat4_t* m,
    const sat_vec3_t* h,sat_obb3_t* out){
    if(!m||!h||!out||m->m[12]||m->m[13]||m->m[14]||
       m->m[15]!=SAT_FX16_ONE)return SAT_ERR_INVALID_ARG;
    const sat_obb3_t b={{m->m[3],m->m[7],m->m[11]},*h,
        {{m->m[0],m->m[4],m->m[8]},
         {m->m[1],m->m[5],m->m[9]},
         {m->m[2],m->m[6],m->m[10]}}};
    if(!valid(b))return SAT_ERR_INVALID_ARG;
    *out=b;return SAT_OK;
}

sat_result_t sat_obb3_sphere_contact(const sat_obb3_t* b,
    const sat_sphere_t* s,sat_obb3_contact_t* out,
    sat_vec3_t* point,uint8_t* found){
    if(!b||!s||!out||!found||!valid(*b)||!bounded(s->center,center_limit)||
       s->radius<=0||s->radius>extent_limit)return SAT_ERR_INVALID_ARG;
    const sat_vec3_t d=difference(s->center,b->center);
    const sat_fx16_t l[3]={sat_fx16_t(dot(d,b->axis[0])),
        sat_fx16_t(dot(d,b->axis[1])),sat_fx16_t(dot(d,b->axis[2]))};
    const sat_fx16_t h[3]={b->half.x,b->half.y,b->half.z};
    sat_fx16_t c[3];
    for(int i=0;i<3;++i)c[i]=l[i]<-h[i]?-h[i]:(l[i]>h[i]?h[i]:l[i]);
    const sat_vec3_t delta={l[0]-c[0],l[1]-c[1],l[2]-c[2]};
    const uint64_t sq=length2(delta);
    if(sq>uint64_t(int64_t(s->radius)*s->radius)){*found=0;return SAT_OK;}
    sat_obb3_contact_t hit={};
    if(sq){
        hit.normal=normalized(world_vector(*b,normalized(delta)));
        hit.depth=s->radius-sat_fx16_t(isqrt(sq));
        hit.feature=6;
    }else{
        int i=0;
        for(int j=1;j<3;++j)
            if(h[j]-abs64(l[j])<h[i]-abs64(l[i]))i=j;
        const bool plus=l[i]>=0;
        c[i]=plus?h[i]:-h[i];
        hit.normal=normalized(plus?b->axis[i]:neg(b->axis[i]));
        hit.depth=sat_fx16_t(int64_t(s->radius)+h[i]-abs64(l[i]));
        hit.feature=uint8_t(2*i+(plus?1:0));
    }
    if(point){
        const sat_vec3_t w=world_vector(*b,{c[0],c[1],c[2]});
        *point={b->center.x+w.x,b->center.y+w.y,b->center.z+w.z};
    }
    *out=hit;*found=1;return SAT_OK;
}

sat_result_t sat_obb3_contact(const sat_obb3_t* a,const sat_obb3_t* b,
    sat_obb3_contact_t* out,uint8_t* found){
    if(!a||!b||!out||!found||!valid(*a)||!valid(*b))return SAT_ERR_INVALID_ARG;
    const sat_vec3_t d=difference(b->center,a->center);
    sat_obb3_contact_t best={};best.depth=INT32_MAX;
    for(int i=0;i<3;++i)
        if(!test_axis(*a,*b,d,a->axis[i],uint8_t(i),best)){
            *found=0;return SAT_OK;
        }
    for(int i=0;i<3;++i)
        if(!test_axis(*a,*b,d,b->axis[i],uint8_t(3+i),best)){
            *found=0;return SAT_OK;
        }
    for(int i=0;i<3;++i)for(int j=0;j<3;++j)
        if(!test_axis(*a,*b,d,cross(a->axis[i],b->axis[j]),
                uint8_t(6+3*i+j),best)){
            *found=0;return SAT_OK;
        }
    *out=best;*found=1;return SAT_OK;
}
