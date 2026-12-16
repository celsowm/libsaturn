#include "saturn/contact3.h"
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


namespace {
bool dot_checked(const sat_vec3_t& a,const sat_vec3_t& b,sat_fx16_t& out) {
    // Each term is divided before addition: even full int32 inputs fit.
    return put(int64_t(a.x)*b.x/one+int64_t(a.y)*b.y/one+
        int64_t(a.z)*b.z/one,out);
}
uint64_t vector_norm2(const sat_vec3_t& v) {
    return uint64_t(int64_t(v.x)*v.x)+uint64_t(int64_t(v.y)*v.y)+
        uint64_t(int64_t(v.z)*v.z);
}
bool normalize_vector(const sat_vec3_t& v,sat_vec3_t& out) {
    uint64_t n=vector_norm2(v);
    if(!n)return false;
    int64_t x=v.x,y=v.y,z=v.z;
    while(n<uint64_t(one*one/4)){x*=2;y*=2;z*=2;n*=4;}
    const int64_t d=int64_t(isqrt(n));
    return put(x*one/d,out.x)&&put(y*one/d,out.y)&&put(z*one/d,out.z);
}
bool contact_normal(const sat_vec3_t& v,sat_vec3_t& out) {
    if(!bounded(v.x,one+one/512)||!bounded(v.y,one+one/512)||
       !bounded(v.z,one+one/512))return false;
    const uint64_t n=vector_norm2(v);
    return n>=uint64_t(one*one-one*one/512)&&
        n<=uint64_t(one*one+one*one/512)&&normalize_vector(v,out);
}
bool ratio(sat_fx16_t a,sat_fx16_t b,sat_fx16_t& out) {
    return b>0&&put(int64_t(a)*one/b,out);
}
bool inv_inertia_world(const sat_rigidbody3_t& b,const sat_vec3_t& j,
    sat_vec3_t& out) {
    sat_mat4_t m;rotation(b.orientation,m);
    sat_vec3_t local,scaled;
    return transform(m,j,true,local)&&mul(local.x,b.inverse_inertia.x,scaled.x)&&
        mul(local.y,b.inverse_inertia.y,scaled.y)&&mul(local.z,b.inverse_inertia.z,scaled.z)&&
        transform(m,scaled,false,out);
}
bool relative_velocity(const sat_rigidbody3_t& a,const sat_rigidbody3_t& b,
    const sat_vec3_t& ra,const sat_vec3_t& rb,sat_vec3_t& out) {
    sat_vec3_t wa,wb,va,vb;
    return cross(a.angular_velocity,ra,wa)&&cross(b.angular_velocity,rb,wb)&&
        vadd(a.velocity,wa,va)&&vadd(b.velocity,wb,vb)&&vsub(vb,va,out);
}
bool angular_mass(const sat_rigidbody3_t& b,const sat_vec3_t& r,
    const sat_vec3_t& axis,sat_fx16_t& out) {
    sat_vec3_t k,ik;
    if(!cross(r,axis,k)||!inv_inertia_world(b,k,ik)||!dot_checked(k,ik,out))
        return false;
    // A tiny negative value can arise from fixed-point roundoff.
    if(out < -8)return false;
    if(out<0)out=0;
    return true;
}
bool effective_mass(const sat_rigidbody3_t& a,const sat_rigidbody3_t& b,
    const sat_vec3_t& ra,const sat_vec3_t& rb,const sat_vec3_t& axis,
    sat_fx16_t& out) {
    sat_fx16_t ka,kb;
    return angular_mass(a,ra,axis,ka)&&angular_mass(b,rb,axis,kb)&&
        put(int64_t(a.inverse_mass)+b.inverse_mass+ka+kb,out);
}
bool impulse_pair(sat_rigidbody3_t& a,sat_rigidbody3_t& b,
    const sat_vec3_t& axis,sat_fx16_t magnitude,const sat_vec3_t& point) {
    sat_vec3_t j,opposite;
    const sat_vec3_t zero={};
    return scale(axis,magnitude,j)&&vsub(zero,j,opposite)&&
        sat_rigidbody3_apply_impulse(&a,&opposite,&point)==SAT_OK&&
        sat_rigidbody3_apply_impulse(&b,&j,&point)==SAT_OK;
}
bool fraction(sat_fx16_t v){return v>=0&&v<=one;}
}

sat_result_t sat_contact3_solve(sat_rigidbody3_t* a,sat_rigidbody3_t* b,
    const sat_contact3_constraint_t* c,sat_contact3_result_t* out) {
    sat_vec3_t n;
    if(!a||!b||a==b||!c||!valid(*a)||!valid(*b)||
       !angular_range(a->angular_velocity)||!angular_range(b->angular_velocity)||
       !contact_normal(c->normal,n)||c->depth<0||c->bounce_threshold<0||
       c->penetration_slop<0||!fraction(c->restitution)||!fraction(c->friction)||
       !fraction(c->correction_fraction))return SAT_ERR_INVALID_ARG;
    sat_rigidbody3_t na=*a,nb=*b;
    sat_contact3_result_t result={};
    sat_vec3_t ra,rb,rv;
    sat_fx16_t vn;
    if(!vsub(c->point,na.position,ra)||!vsub(c->point,nb.position,rb)||
       !relative_velocity(na,nb,ra,rb,rv)||!dot_checked(rv,n,vn))
        return SAT_ERR_CAPACITY;
    if(vn<0) {
        sat_fx16_t denom;
        if(!effective_mass(na,nb,ra,rb,n,denom))return SAT_ERR_CAPACITY;
        if(denom>0){
            const sat_fx16_t e=int64_t(vn)<-int64_t(c->bounce_threshold)?c->restitution:0;
            sat_fx16_t j;
            if(!put((-int64_t(vn))*(one+e)/denom,j)||
               !impulse_pair(na,nb,n,j,c->point))return SAT_ERR_CAPACITY;
            result.normal_impulse=j;
            if(j>0&&c->friction>0){
                // Recompute slip after the normal impulse, including rotation.
                sat_vec3_t normal_v,slip,t;
                if(!relative_velocity(na,nb,ra,rb,rv)||!dot_checked(rv,n,vn)||
                   !scale(n,vn,normal_v)||!vsub(rv,normal_v,slip))
                    return SAT_ERR_CAPACITY;
                if(vector_norm2(slip)>16 && normalize_vector(slip,t)){
                    sat_fx16_t vt,kt,max_j;
                    if(!dot_checked(rv,t,vt)||!effective_mass(na,nb,ra,rb,t,kt)||
                       !mul(c->friction,j,max_j))return SAT_ERR_CAPACITY;
                    if(vt>0&&kt>0&&max_j>0){
                        // Clamp before narrowing, since unconstrained jt may overflow.
                        const int64_t requested=int64_t(vt)*one/kt;
                        const sat_fx16_t jt=requested>max_j?max_j:sat_fx16_t(requested);
                        if(!impulse_pair(na,nb,t,-jt,c->point))return SAT_ERR_CAPACITY;
                        result.friction_impulse=jt;
                    }
                }
            }
        }
    }
    if(c->depth>c->penetration_slop&&c->correction_fraction>0){
        sat_fx16_t total;
        if(!add(na.inverse_mass,nb.inverse_mass,total))return SAT_ERR_CAPACITY;
        if(total>0){
            sat_fx16_t depth,weight,da,db;
            sat_vec3_t shift_a,shift_b;
            if(!mul(c->depth-c->penetration_slop,c->correction_fraction,depth)||
               !ratio(na.inverse_mass,total,weight)||!mul(depth,weight,da)||
               !sub(depth,da,db)||!scale(n,da,shift_a)||!scale(n,db,shift_b)||
               !vsub(na.position,shift_a,na.position)||
               !vadd(nb.position,shift_b,nb.position))return SAT_ERR_CAPACITY;
            result.corrected_depth=depth;
        }
    }
    *a=na;*b=nb;if(out)*out=result;
    return SAT_OK;
}


namespace {
struct patch_row {
    sat_vec3_t ra,rb;
    sat_fx16_t kn,ku,kv,target;
    sat_fx16_t jn,ju,jv;
};
int64_t magnitude_raw(sat_fx16_t x){return x<0?-int64_t(x):int64_t(x);}
bool tangent_basis(const sat_vec3_t& n,sat_vec3_t& u,sat_vec3_t& v){
    // Choose least aligned cardinal axis, stable ties X,Y,Z.
    const int64_t x=magnitude_raw(n.x),y=magnitude_raw(n.y),z=magnitude_raw(n.z);
    const sat_vec3_t seed=x<=y&&x<=z?sat_vec3_t{SAT_FX16_ONE,0,0}:
        (y<=z?sat_vec3_t{0,SAT_FX16_ONE,0}:sat_vec3_t{0,0,SAT_FX16_ONE});
    sat_vec3_t c;
    return cross(n,seed,c)&&normalize_vector(c,u)&&cross(n,u,c)&&normalize_vector(c,v);
}
bool patch_speed(const sat_rigidbody3_t& a,const sat_rigidbody3_t& b,
    const patch_row& r,const sat_vec3_t& axis,sat_fx16_t& speed){
    sat_vec3_t rv;
    return relative_velocity(a,b,r.ra,r.rb,rv)&&dot_checked(rv,axis,speed);
}
bool delta_impulse(sat_rigidbody3_t& a,sat_rigidbody3_t& b,const sat_vec3_t& axis,
    sat_fx16_t old_j,sat_fx16_t new_j,const sat_vec3_t& point){
    sat_fx16_t delta;
    return sub(new_j,old_j,delta)&&(!delta||impulse_pair(a,b,axis,delta,point));
}
bool clamp_disk(sat_fx16_t& u,sat_fx16_t& v,sat_fx16_t limit){
    const uint64_t sq=uint64_t(int64_t(u)*u)+uint64_t(int64_t(v)*v);
    if(sq<=uint64_t(int64_t(limit)*limit))return true;
    // Round length UP: projection never exceeds the requested disk radius.
    uint64_t d=isqrt(sq);
    if(d*d<sq)++d;
    return put(int64_t(u)*limit/int64_t(d),u)&&
        put(int64_t(v)*limit/int64_t(d),v);
}
bool tangent_candidate(sat_fx16_t old_j,sat_fx16_t speed,sat_fx16_t k,
    sat_fx16_t limit,sat_fx16_t& next){
    int64_t j=old_j;
    if(k>0)j-=int64_t(speed)*one/k;
    // Component clamp before disk projection bounds extreme impulses.
    if(j>limit)j=limit;
    if(j<-int64_t(limit))j=-int64_t(limit);
    return put(j,next);
}
bool correct_patch(sat_rigidbody3_t& a,sat_rigidbody3_t& b,const sat_vec3_t& n,
    sat_fx16_t depth,sat_fx16_t fraction_,sat_fx16_t slop,sat_fx16_t& corrected){
    if(depth<=slop||!fraction_)return true;
    sat_fx16_t total,weight,da,db;
    sat_vec3_t sa,sb;
    if(!add(a.inverse_mass,b.inverse_mass,total))return false;
    if(!total)return true;
    return mul(depth-slop,fraction_,corrected)&&ratio(a.inverse_mass,total,weight)&&
        mul(corrected,weight,da)&&sub(corrected,da,db)&&
        scale(n,da,sa)&&scale(n,db,sb)&&vsub(a.position,sa,a.position)&&
        vadd(b.position,sb,b.position);
}
}

sat_result_t sat_contact3_solve_patch(sat_rigidbody3_t* a,sat_rigidbody3_t* b,
    const sat_contact3_patch_t* p,sat_contact3_patch_result_t* out){
    sat_vec3_t n,u,v;
    if(!a||!b||a==b||!p||!valid(*a)||!valid(*b)||
       !angular_range(a->angular_velocity)||!angular_range(b->angular_velocity)||
       !p->count||p->count>SAT_CONTACT3_PATCH_MAX||!p->iterations||
       p->iterations>SAT_CONTACT3_PGS_MAX_ITERATIONS||
       !contact_normal(p->normal,n)||!fraction(p->restitution)||
       !fraction(p->friction)||!fraction(p->correction_fraction)||
       p->bounce_threshold<0||p->penetration_slop<0)return SAT_ERR_INVALID_ARG;
    for(unsigned i=0;i<p->count;++i){
        if(p->points[i].depth<0)return SAT_ERR_INVALID_ARG;
        for(unsigned j=0;j<i;++j){
            const auto& x=p->points[i].point;const auto& y=p->points[j].point;
            if(x.x==y.x&&x.y==y.y&&x.z==y.z)return SAT_ERR_INVALID_ARG;
        }
    }
    if(!tangent_basis(n,u,v))return SAT_ERR_CAPACITY;
    sat_rigidbody3_t na=*a,nb=*b;
    sat_contact3_patch_result_t result={};
    patch_row rows[SAT_CONTACT3_PATCH_MAX]={};
    sat_fx16_t deepest=0;
    // Setup only once: pose and lever arms remain fixed in velocity passes.
    for(unsigned i=0;i<p->count;++i){
        auto& r=rows[i];const auto& pt=p->points[i];
        sat_fx16_t speed;
        if(!vsub(pt.point,na.position,r.ra)||!vsub(pt.point,nb.position,r.rb)||
           !effective_mass(na,nb,r.ra,r.rb,n,r.kn)||
           !patch_speed(na,nb,r,n,speed))return SAT_ERR_CAPACITY;
        if(p->friction&&(!effective_mass(na,nb,r.ra,r.rb,u,r.ku)||
           !effective_mass(na,nb,r.ra,r.rb,v,r.kv)))return SAT_ERR_CAPACITY;
        if(int64_t(speed)<-int64_t(p->bounce_threshold)&&
           !put(-int64_t(speed)*p->restitution/one,r.target))return SAT_ERR_CAPACITY;
        if(pt.depth>deepest)deepest=pt.depth;
    }
    for(unsigned iter=0;iter<p->iterations;++iter){
        for(unsigned i=0;i<p->count;++i){
            auto& r=rows[i];const auto& point=p->points[i].point;
            if(r.kn<=0)continue;
            sat_fx16_t speed,next;
            if(!patch_speed(na,nb,r,n,speed))return SAT_ERR_CAPACITY;
            const int64_t j=int64_t(r.jn)+(int64_t(r.target)-speed)*one/r.kn;
            if(!put(j<0?0:j,next)||!delta_impulse(na,nb,n,r.jn,next,point))
                return SAT_ERR_CAPACITY;
            r.jn=next;
            if(!p->friction)continue;
            sat_fx16_t limit,vu,vv,nu,nv;
            if(!mul(p->friction,r.jn,limit)||!patch_speed(na,nb,r,u,vu)||
               !patch_speed(na,nb,r,v,vv)||
               !tangent_candidate(r.ju,vu,r.ku,limit,nu)||
               !tangent_candidate(r.jv,vv,r.kv,limit,nv)||
               !clamp_disk(nu,nv,limit)||
               !delta_impulse(na,nb,u,r.ju,nu,point)||
               !delta_impulse(na,nb,v,r.jv,nv,point))return SAT_ERR_CAPACITY;
            r.ju=nu;r.jv=nv;
        }
    }
    for(unsigned i=0;i<p->count;++i){
        auto& r=rows[i];sat_vec3_t a_u,a_v;
        result.normal_impulse[i]=r.jn;
        if(!scale(u,r.ju,a_u)||!scale(v,r.jv,a_v)||
           !vadd(a_u,a_v,result.friction_impulse[i]))return SAT_ERR_CAPACITY;
    }
    if(!correct_patch(na,nb,n,deepest,p->correction_fraction,
        p->penetration_slop,result.corrected_depth))return SAT_ERR_CAPACITY;
    *a=na;*b=nb;if(out)*out=result;
    return SAT_OK;
}
