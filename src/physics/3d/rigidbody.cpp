#include "saturn/rigidbody3.h"
#include <stdint.h>

namespace {
constexpr int64_t one = 65536;
bool put(int64_t v, sat_fx16_t& out) {
    if (v < INT32_MIN || v > INT32_MAX) return false;
    out = static_cast<sat_fx16_t>(v);
    return true;
}
bool add(sat_fx16_t a, sat_fx16_t b, sat_fx16_t& out) {
    return put(int64_t(a)+b, out);
}
bool sub(sat_fx16_t a, sat_fx16_t b, sat_fx16_t& out) {
    return put(int64_t(a)-b, out);
}
bool mul(sat_fx16_t a, sat_fx16_t b, sat_fx16_t& out) {
    return put(int64_t(a)*b/one, out);
}
bool vadd(const sat_vec3_t& a, const sat_vec3_t& b, sat_vec3_t& out) {
    return add(a.x,b.x,out.x)&&add(a.y,b.y,out.y)&&add(a.z,b.z,out.z);
}
bool vsub(const sat_vec3_t& a, const sat_vec3_t& b, sat_vec3_t& out) {
    return sub(a.x,b.x,out.x)&&sub(a.y,b.y,out.y)&&sub(a.z,b.z,out.z);
}
bool scale(const sat_vec3_t& v, sat_fx16_t s, sat_vec3_t& out) {
    return mul(v.x,s,out.x)&&mul(v.y,s,out.y)&&mul(v.z,s,out.z);
}
bool cross(const sat_vec3_t& a,const sat_vec3_t& b,sat_vec3_t& out) {
    // Divide individual products before subtracting to avoid int64 overflow.
    return put(int64_t(a.y)*b.z/one-int64_t(a.z)*b.y/one,out.x)
        && put(int64_t(a.z)*b.x/one-int64_t(a.x)*b.z/one,out.y)
        && put(int64_t(a.x)*b.y/one-int64_t(a.y)*b.x/one,out.z);
}
bool bounded(sat_fx16_t v,int64_t limit) {
    return int64_t(v)>=-limit && int64_t(v)<=limit;
}
bool norm2(const sat_physics3_quat_t& q,uint64_t& n) {
    if (!bounded(q.x,2*one)||!bounded(q.y,2*one)||
        !bounded(q.z,2*one)||!bounded(q.w,2*one)) return false;
    n=uint64_t(int64_t(q.x)*q.x)+uint64_t(int64_t(q.y)*q.y)
        +uint64_t(int64_t(q.z)*q.z)+uint64_t(int64_t(q.w)*q.w);
    return n!=0;
}
uint64_t isqrt(uint64_t n) {
    uint64_t bit=uint64_t(1)<<62, root=0;
    while (bit>n) bit>>=2;
    while (bit) {
        if(n>=root+bit){n-=root+bit;root=(root>>1)+bit;}
        else root>>=1;
        bit>>=2;
    }
    return root;
}
bool unit(const sat_physics3_quat_t& q) {
    uint64_t n=0;
    return norm2(q,n) && n>=one*one-one*one/128 &&
        n<=one*one+one*one/128;
}
bool valid(const sat_rigidbody3_t& b) {
    return b.inverse_mass>=0 && b.inverse_inertia.x>=0 &&
        b.inverse_inertia.y>=0 && b.inverse_inertia.z>=0 && unit(b.orientation);
}
bool angular_range(const sat_vec3_t& a) {
    return bounded(a.x,one/2)&&bounded(a.y,one/2)&&bounded(a.z,one/2);
}
void rotation(const sat_physics3_quat_t& q,sat_mat4_t& m) {
    // All products bounded by validated unit quaternion.
    const int64_t x=q.x,y=q.y,z=q.z,w=q.w;
    m={};
    m.m[0]=one-2*(y*y+z*z)/one;
    m.m[1]=2*(x*y-z*w)/one; m.m[2]=2*(x*z+y*w)/one;
    m.m[4]=2*(x*y+z*w)/one; m.m[5]=one-2*(x*x+z*z)/one;
    m.m[6]=2*(y*z-x*w)/one;
    m.m[8]=2*(x*z-y*w)/one; m.m[9]=2*(y*z+x*w)/one;
    m.m[10]=one-2*(x*x+y*y)/one; m.m[15]=one;
}
bool transform(const sat_mat4_t& m,const sat_vec3_t& v,bool transpose,sat_vec3_t& out) {
    sat_fx16_t r[3];
    for(int i=0;i<3;++i) {
        const int a=transpose?i:4*i, stride=transpose?4:1;
        if(!put((int64_t(m.m[a])*v.x+int64_t(m.m[a+stride])*v.y+
                 int64_t(m.m[a+2*stride])*v.z)/one,r[i])) return false;
    }
    out={r[0],r[1],r[2]};
    return true;
}
bool angular_kick(sat_rigidbody3_t& b,const sat_vec3_t& j) {
    sat_mat4_t r; rotation(b.orientation,r);
    sat_vec3_t local,delta,world,next;
    if(!transform(r,j,true,local) ||
       !mul(local.x,b.inverse_inertia.x,delta.x) ||
       !mul(local.y,b.inverse_inertia.y,delta.y) ||
       !mul(local.z,b.inverse_inertia.z,delta.z) ||
       !transform(r,delta,false,world) ||
       !vadd(b.angular_velocity,world,next) || !angular_range(next)) return false;
    b.angular_velocity=next;
    return true;
}
}

sat_result_t sat_rigidbody3_init(sat_rigidbody3_t* b,sat_fx16_t im,
    const sat_vec3_t* ii) {
    if(!b||!ii||im<0||ii->x<0||ii->y<0||ii->z<0) return SAT_ERR_INVALID_ARG;
    sat_rigidbody3_t n={};
    n.orientation.w=SAT_FX16_ONE; n.inverse_mass=im; n.inverse_inertia=*ii;
    *b=n; return SAT_OK;
}
sat_result_t sat_rigidbody3_normalize_quat(const sat_physics3_quat_t* q,
    sat_physics3_quat_t* out) {
    uint64_t n=0;
    if(!q||!out||!norm2(*q,n)) return SAT_ERR_INVALID_ARG;
    // Scale tiny inputs before taking the integer root, preserving precision.
    int64_t x=q->x,y=q->y,z=q->z,w=q->w;
    while(n<uint64_t(one*one/4)) {x*=2;y*=2;z*=2;w*=2;n*=4;}
    const int64_t d=static_cast<int64_t>(isqrt(n));
    sat_physics3_quat_t r={sat_fx16_t(x*one/d),sat_fx16_t(y*one/d),
        sat_fx16_t(z*one/d),sat_fx16_t(w*one/d)};
    *out=r; return SAT_OK;
}
sat_result_t sat_rigidbody3_model_matrix(const sat_rigidbody3_t* b,sat_mat4_t* out) {
    if(!b||!out||!valid(*b)) return SAT_ERR_INVALID_ARG;
    sat_mat4_t m; rotation(b->orientation,m);
    m.m[3]=b->position.x;m.m[7]=b->position.y;m.m[11]=b->position.z;
    *out=m;return SAT_OK;
}
sat_result_t sat_rigidbody3_apply_angular_impulse(sat_rigidbody3_t* b,const sat_vec3_t* j) {
    if(!b||!j||!valid(*b)||!angular_range(b->angular_velocity)) return SAT_ERR_INVALID_ARG;
    sat_rigidbody3_t n=*b;
    if(!angular_kick(n,*j)) return SAT_ERR_CAPACITY;
    *b=n;return SAT_OK;
}
sat_result_t sat_rigidbody3_apply_impulse(sat_rigidbody3_t* b,const sat_vec3_t* j,
    const sat_vec3_t* p) {
    if(!b||!j||!p||!valid(*b)||!angular_range(b->angular_velocity)) return SAT_ERR_INVALID_ARG;
    sat_rigidbody3_t n=*b; sat_vec3_t r,torque,dv;
    if(!vsub(*p,b->position,r)||!cross(r,*j,torque)||
       !scale(*j,b->inverse_mass,dv)||!vadd(b->velocity,dv,n.velocity)||
       !angular_kick(n,torque)) return SAT_ERR_CAPACITY;
    *b=n;return SAT_OK;
}
sat_result_t sat_rigidbody3_step(sat_rigidbody3_t* b,const sat_vec3_t* dv) {
    if(!b||!dv||!valid(*b)||!angular_range(b->angular_velocity)) return SAT_ERR_INVALID_ARG;
    sat_rigidbody3_t n=*b;
    if(!vadd(b->velocity,*dv,n.velocity)||!vadd(b->position,n.velocity,n.position))
        return SAT_ERR_CAPACITY;
    const auto& q=b->orientation;const auto& a=b->angular_velocity;
    const int64_t x=a.x,y=a.y,z=a.z;
    // qdot = 0.5 * (world_omega,0) * q.
    sat_physics3_quat_t next;
    if(!put(q.x+(x*q.w+y*q.z-z*q.y)/(2*one),next.x)||
       !put(q.y+(y*q.w+z*q.x-x*q.z)/(2*one),next.y)||
       !put(q.z+(z*q.w+x*q.y-y*q.x)/(2*one),next.z)||
       !put(q.w-(x*q.x+y*q.y+z*q.z)/(2*one),next.w))
        return SAT_ERR_CAPACITY;
    if(sat_rigidbody3_normalize_quat(&next,&n.orientation)!=SAT_OK)
        return SAT_ERR_CAPACITY;
    *b=n;return SAT_OK;
}
