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


namespace {
sat_vec3_t plus(const sat_vec3_t& a,const sat_vec3_t& b){
    return {a.x+b.x,a.y+b.y,a.z+b.z};
}
sat_vec3_t scaled(const sat_vec3_t& a,int64_t s){
    return {sat_fx16_t(int64_t(a.x)*s/one),
        sat_fx16_t(int64_t(a.y)*s/one),sat_fx16_t(int64_t(a.z)*s/one)};
}
sat_vec3_t midpoint(const sat_vec3_t& a,const sat_vec3_t& b){
    return {sat_fx16_t((int64_t(a.x)+b.x)/2),
        sat_fx16_t((int64_t(a.y)+b.y)/2),sat_fx16_t((int64_t(a.z)+b.z)/2)};
}
int64_t half_at(const sat_obb3_t& b,int i){
    return i==0?b.half.x:(i==1?b.half.y:b.half.z);
}
int64_t clamp_extent(int64_t x,int64_t h){
    return x<-h?-h:(x>h?h:x);
}
sat_vec3_t support(const sat_obb3_t& b,const sat_vec3_t& n,int skip=-1){
    sat_vec3_t p=b.center;
    for(int i=0;i<3;++i)if(i!=skip)
        p=plus(p,scaled(b.axis[i],dot(b.axis[i],n)>=0?half_at(b,i):-half_at(b,i)));
    return p;
}
// Convex quad clipped by five planes has at most nine vertices.
// Extra slots allow duplicate/rounded boundary vertices before deduplication.
constexpr int clip_capacity=12;
bool same(const sat_vec3_t& a,const sat_vec3_t& b){
    return a.x==b.x&&a.y==b.y&&a.z==b.z;
}
bool push_unique(sat_vec3_t* out,int& count,const sat_vec3_t& p){
    if(count&&same(out[count-1],p))return true;
    if(count>=clip_capacity)return false;
    out[count++]=p;return true;
}
int clip_plane(const sat_vec3_t* in,int count,sat_vec3_t* out,
    const sat_vec3_t& origin,const sat_vec3_t& n,int64_t limit){
    if(!count)return 0;
    int used=0;
    sat_vec3_t p=in[count-1];
    int64_t dp=dot(difference(p,origin),n)-limit;
    for(int i=0;i<count;++i){
        const sat_vec3_t q=in[i];
        const int64_t dq=dot(difference(q,origin),n)-limit;
        if((dp<=0)!=(dq<=0)){
            // Exact signed ratio with wide intermediates, no float.
            const sat_vec3_t d=difference(q,p);
            const int64_t den=dp-dq;
            const sat_vec3_t x={sat_fx16_t(p.x+int64_t(d.x)*dp/den),
                sat_fx16_t(p.y+int64_t(d.y)*dp/den),
                sat_fx16_t(p.z+int64_t(d.z)*dp/den)};
            if(!push_unique(out,used,x))return -1;
        }
        if(dq<=0&&!push_unique(out,used,q))return -1;
        p=q;dp=dq;
    }
    if(used>1&&same(out[0],out[used-1]))--used;
    return used;
}
void reduce_points(const sat_obb3_manifold_point_t* p,int count,
    sat_obb3_manifold_t& out){
    bool chosen[clip_capacity]={};
    // Deepest first, then farthest from the nearest previously selected point.
    // Equal scores keep original clip order, for deterministic reduction.
    for(int k=0;k<SAT_OBB3_MANIFOLD_MAX&&k<count;++k){
        int best=-1;uint64_t best_score=0;
        for(int i=0;i<count;++i)if(!chosen[i]){
            uint64_t score=uint64_t(p[i].depth);
            if(k){
                score=UINT64_MAX;
                for(int j=0;j<k;++j){
                    const uint64_t d=length2(difference(p[i].point,out.points[j].point));
                    if(d<score)score=d;
                }
            }
            if(best<0||score>best_score){best=i;best_score=score;}
        }
        if(best<0||(k&&best_score==0))break;
        chosen[best]=true;out.points[out.count++]=p[best];
    }
}
bool face_points(const sat_obb3_t& ref,const sat_obb3_t& inc,int ri,
    const sat_vec3_t& normal,sat_obb3_manifold_t& out){
    const sat_vec3_t rn=dot(ref.axis[ri],normal)>=0?ref.axis[ri]:neg(ref.axis[ri]);
    const sat_vec3_t rc=plus(ref.center,scaled(rn,half_at(ref,ri)));
    int ii=0;
    for(int i=1;i<3;++i)
        if(abs64(dot(inc.axis[i],rn))>abs64(dot(inc.axis[ii],rn)))ii=i;
    const int64_t side=dot(inc.axis[ii],rn)>0?-half_at(inc,ii):half_at(inc,ii);
    const sat_vec3_t ic=plus(inc.center,scaled(inc.axis[ii],side));
    const int iu=(ii+1)%3,iv=(ii+2)%3,ru=(ri+1)%3,rv=(ri+2)%3;
    const sat_vec3_t u=scaled(inc.axis[iu],half_at(inc,iu));
    const sat_vec3_t v=scaled(inc.axis[iv],half_at(inc,iv));
    sat_vec3_t p[clip_capacity]={plus(plus(ic,u),v),plus(plus(ic,neg(u)),v),
        plus(plus(ic,neg(u)),neg(v)),plus(plus(ic,u),neg(v))};
    sat_vec3_t q[clip_capacity];
    int n=clip_plane(p,4,q,rc,ref.axis[ru],half_at(ref,ru));
    if(n<0)return false;
    n=clip_plane(q,n,p,rc,neg(ref.axis[ru]),half_at(ref,ru));
    if(n<0)return false;
    n=clip_plane(p,n,q,rc,ref.axis[rv],half_at(ref,rv));
    if(n<0)return false;
    n=clip_plane(q,n,p,rc,neg(ref.axis[rv]),half_at(ref,rv));
    if(n<0)return false;
    n=clip_plane(p,n,q,rc,rn,0);
    if(n<=0)return false;
    sat_obb3_manifold_point_t candidates[clip_capacity];
    int count=0;
    for(int i=0;i<n;++i){
        int64_t depth=-dot(difference(q[i],rc),rn);
        if(depth<0)depth=0; // sub-LSB clipping residue
        const sat_vec3_t point=plus(q[i],scaled(rn,depth/2));
        bool duplicate=false;
        for(int j=0;j<count;++j)if(same(candidates[j].point,point)){
            duplicate=true;break;
        }
        if(!duplicate)candidates[count++]={point,sat_fx16_t(depth)};
    }
    reduce_points(candidates,count,out);
    return out.count!=0;
}
struct edge_pair{
    sat_vec3_t a,b;
    uint64_t dist=UINT64_MAX;
};
void edge_candidate(const sat_vec3_t& ac,const sat_vec3_t& au,int64_t s,
    const sat_vec3_t& bc,const sat_vec3_t& bu,int64_t t,edge_pair& best){
    const sat_vec3_t a=plus(ac,scaled(au,s)),b=plus(bc,scaled(bu,t));
    const uint64_t d=length2(difference(a,b));
    if(d<best.dist){best.a=a;best.b=b;best.dist=d;}
}
sat_vec3_t edge_point(const sat_obb3_t& a,const sat_obb3_t& b,
    const sat_obb3_contact_t& hit){
    const int ai=(hit.feature-6)/3,bi=(hit.feature-6)%3;
    const sat_vec3_t ac=support(a,hit.normal,ai),bc=support(b,neg(hit.normal),bi);
    const sat_vec3_t au=a.axis[ai],bu=b.axis[bi],d=difference(ac,bc);
    const int64_t ha=half_at(a,ai),hb=half_at(b,bi);
    const int64_t aa=dot(au,au),bb=dot(au,bu),cc=dot(bu,bu);
    const int64_t dd=dot(au,d),ee=dot(bu,d);
    edge_pair best={};
    // Four boundary optima, including endpoints through clamping.
    for(int sign=-1;sign<=1;sign+=2){
        const int64_t s=sign*ha,t=sign*hb;
        edge_candidate(ac,au,s,bc,bu,clamp_extent((ee*one+bb*s)/cc,hb),best);
        edge_candidate(ac,au,clamp_extent((bb*t-dd*one)/aa,ha),bc,bu,t,best);
    }
    // Interior closest points of the two lines, if both lie on the segments.
    // Keep the determinant in Q32.32, skip near-parallel numerical degeneracy.
    const int64_t det=aa*cc-bb*bb;
    if(det>one*one/1048576){
        const int64_t s=(bb*ee-cc*dd)*one/det;
        const int64_t t=(aa*ee-bb*dd)*one/det;
        if(abs64(s)<=ha&&abs64(t)<=hb)edge_candidate(ac,au,s,bc,bu,t,best);
    }
    return midpoint(best.a,best.b);
}
}

sat_result_t sat_obb3_manifold(const sat_obb3_t* a,const sat_obb3_t* b,
    sat_obb3_manifold_t* out,uint8_t* found){
    if(!out||!found)return SAT_ERR_INVALID_ARG;
    sat_obb3_manifold_t m={};uint8_t hit=0;
    const sat_result_t st=sat_obb3_contact(a,b,&m.axis,&hit);
    if(st!=SAT_OK)return st;
    if(!hit){*found=0;return SAT_OK;}
    if(m.axis.feature<6){
        const bool ref_a=m.axis.feature<3;
        if(!face_points(ref_a?*a:*b,ref_a?*b:*a,m.axis.feature%3,
                ref_a?m.axis.normal:neg(m.axis.normal),m)){
            m.approximate=1;m.count=1;
            m.points[0]={midpoint(support(*a,m.axis.normal),
                support(*b,neg(m.axis.normal))),m.axis.depth};
        }
    }else{
        m.count=1;m.points[0]={edge_point(*a,*b,m.axis),m.axis.depth};
    }
    *out=m;*found=1;return SAT_OK;
}


// Squared distance from a moving point to an AABB is convex in time.
// Work in projected local space, with 24 time-fraction bits; split products
// at that radix instead of relying on __int128 (not portable to SH-2).
namespace {
constexpr int64_t cast_one=int64_t(1)<<24;
constexpr int64_t cast_square=cast_one*cast_one;
struct cast_axis { int64_t start, delta, half; };

int64_t cast_gap(const cast_axis& a,int64_t t){
    const int64_t p=a.start*cast_one+a.delta*t;
    const int64_t h=a.half*cast_one;
    return p<-h?p+h:(p>h?p-h:0);
}

// Sign of half the distance derivative. Compute exactly at grid times.
int cast_slope(const cast_axis* a,int64_t t){
    int64_t whole=0,frac=0;
    for(int i=0;i<3;++i){
        const int64_t g=cast_gap(a[i],t);
        whole+=(g/cast_one)*a[i].delta;
        frac+=(g%cast_one)*a[i].delta;
    }
    whole+=frac/cast_one;
    const int64_t rem=frac%cast_one;
    return whole<0?-1:(whole>0?1:(rem<0?-1:(rem>0?1:0)));
}

// Exact squared-distance comparison for the projected segment at t.
// g=(hi+lo/cast_one), so the scaled square splits into three terms.
bool cast_inside(const cast_axis* a,int64_t t,int64_t radius){
    int64_t whole=0,frac=0;
    for(int i=0;i<3;++i){
        const int64_t g=abs64(cast_gap(a[i],t));
        const int64_t hi=g/cast_one,lo=g%cast_one;
        const int64_t mixed=2*hi*lo;
        whole+=hi*hi+mixed/cast_one;
        frac+=(mixed%cast_one)*cast_one+lo*lo;
    }
    whole+=frac/cast_square;
    const int64_t limit=radius*radius;
    return whole<limit||(whole==limit&&frac%cast_square==0);
}

void cast_geometry(const sat_obb3_t& b,const cast_axis* a,int64_t t,
    sat_obb3_sphere_hit_t& hit){
    int64_t local[3],clamped[3];
    for(int i=0;i<3;++i){
        local[i]=(a[i].start*cast_one+a[i].delta*t)/cast_one;
        clamped[i]=clamp_extent(local[i],a[i].half);
    }
    const sat_vec3_t delta={sat_fx16_t(local[0]-clamped[0]),
        sat_fx16_t(local[1]-clamped[1]),sat_fx16_t(local[2]-clamped[2])};
    if(length2(delta)){
        hit.normal=normalized(world_vector(b,normalized(delta)));
    }else{
        int i=0;
        for(int j=1;j<3;++j)
            if(a[j].half-abs64(local[j])<a[i].half-abs64(local[i]))i=j;
        const bool plus_side=local[i]>=0;
        clamped[i]=plus_side?a[i].half:-a[i].half;
        hit.normal=normalized(plus_side?b.axis[i]:neg(b.axis[i]));
    }
    hit.point=plus(b.center,world_vector(b,{sat_fx16_t(clamped[0]),
        sat_fx16_t(clamped[1]),sat_fx16_t(clamped[2])}));
}
}

sat_result_t sat_obb3_sphere_cast(const sat_obb3_t* b,
    const sat_sphere_t* s,const sat_vec3_t* end,
    sat_obb3_sphere_hit_t* out,uint8_t* found){
    if(!b||!s||!end||!out||!found||!valid(*b)||
       !bounded(s->center,center_limit)||!bounded(*end,center_limit)||
       s->radius<=0||s->radius>extent_limit)return SAT_ERR_INVALID_ARG;
    const sat_vec3_t start_d=difference(s->center,b->center);
    const sat_vec3_t end_d=difference(*end,b->center);
    cast_axis a[3];
    int64_t travel=0;
    for(int i=0;i<3;++i){
        const int64_t start=dot(start_d,b->axis[i]);
        const int64_t finish=dot(end_d,b->axis[i]);
        a[i]={start,finish-start,half_at(*b,i)};
        travel+=abs64(a[i].delta);
    }
    const int64_t radius=s->radius;
    sat_obb3_sphere_hit_t hit={};
    if(cast_inside(a,0,radius)){
        hit.initial_overlap=1;cast_geometry(*b,a,0,hit);
        *out=hit;*found=1;return SAT_OK;
    }
    // Cheap expanded-box reject, and reject motion away from the box.
    for(int i=0;i<3;++i){
        const int64_t start=a[i].start,finish=start+a[i].delta;
        const int64_t bound=a[i].half+radius;
        if((start>bound&&finish>bound)||(start<-bound&&finish<-bound)){
            *found=0;return SAT_OK;
        }
    }
    if(cast_slope(a,0)>=0){*found=0;return SAT_OK;}
    // Find the first grid point where the convex derivative is nonnegative.
    // If the derivative is still negative at the end, the minimum is there.
    int64_t minimum=cast_one;
    const bool turns=cast_slope(a,cast_one)>=0;
    if(turns){
        int64_t lo=0,hi=cast_one;
        while(hi-lo>1){
            const int64_t mid=(lo+hi)/2;
            if(cast_slope(a,mid)<0)lo=mid;else hi=mid;
        }
        minimum=hi;
    }
    int64_t search_radius=radius;
    if(!cast_inside(a,minimum,radius)){
        // The continuous minimum may lie between grid points. Test its
        // other neighbor first, then allow <= one grid step of L1 travel
        // as a conservative grazing bound. Never inflate endpoint minima.
        if(turns&&cast_inside(a,minimum-1,radius))--minimum;
        else if(turns&&cast_slope(a,minimum)>0){
            search_radius+= (travel+cast_one-1)/cast_one;
            if(!cast_inside(a,minimum,search_radius)){
                *found=0;return SAT_OK;
            }
            hit.conservative=1;
        }else{*found=0;return SAT_OK;}
    }
    // The contact sublevel set is an interval, so the first inside grid
    // point can be found by bisection even for a pass-through collision.
    int64_t lo=0,hi=minimum;
    if(cast_inside(a,0,search_radius))hi=0;
    else while(hi-lo>1){
        const int64_t mid=(lo+hi)/2;
        if(cast_inside(a,mid,search_radius))hi=mid;else lo=mid;
    }
    // A grid contact can be up to one internal step late. Preserve a lower
    // bound in the caller's Q16 fraction, while reporting finer geometry.
    hit.t=sat_fx16_t(hi?(hi-1)/(cast_one/one):0);
    cast_geometry(*b,a,hi,hit);
    *out=hit;*found=1;return SAT_OK;
}


// Rotational CCD. Unlike a translating OBB, its distance function need not
// be convex. Bound the change in distance instead of bisecting its minimum.
namespace {
constexpr int64_t rot_one=int64_t(1)<<30;
// Covers Q30 Cayley matrix coefficient error, Q16 interpolated center,
// inverse rotation and the final Q16 local projection under the envelope.
constexpr int64_t rot_distance_error=32;
struct rot_matrix { int64_t m[3][3]; };

// Rodrigues/Cayley matrix from q=(t*omega/2,1)/|q|. No trig, no sqrt,
// no 128-bit products. |u_i| <= 2^28, denominator >= 2^30.
// Absolute tick time is Q32, avoiding a second Q16 time rounding
// when an interval is a fractional part of the original trajectory.
rot_matrix rot_at(const sat_vec3_t& angular,int64_t time32){
    const int64_t x=int64_t(angular.x)*time32/(8*one);
    const int64_t y=int64_t(angular.y)*time32/(8*one);
    const int64_t z=int64_t(angular.z)*time32/(8*one);
    const int64_t d=rot_one+(x*x+y*y+z*z)/rot_one;
    return {{{rot_one-2*(y*y+z*z)/d,2*(x*y-z*rot_one)/d,2*(x*z+y*rot_one)/d},
        {2*(x*y+z*rot_one)/d,rot_one-2*(x*x+z*z)/d,2*(y*z-x*rot_one)/d},
        {2*(x*z-y*rot_one)/d,2*(y*z+x*rot_one)/d,rot_one-2*(x*x+y*y)/d}}};
}

sat_vec3_t rot_apply(const rot_matrix& m,const sat_vec3_t& v,bool inverse){
    sat_fx16_t r[3];
    for(int i=0;i<3;++i){
        const int64_t x=inverse?m.m[0][i]:m.m[i][0];
        const int64_t y=inverse?m.m[1][i]:m.m[i][1];
        const int64_t z=inverse?m.m[2][i]:m.m[i][2];
        r[i]=sat_fx16_t((x*v.x+y*v.y+z*v.z)/rot_one);
    }
    return {r[0],r[1],r[2]};
}

int64_t ceil_length(const sat_vec3_t& v){
    const uint64_t sq=length2(v),root=isqrt(sq);
    return int64_t(root+(root*root<sq?1:0));
}

struct rot_sample {
    rot_matrix matrix;
    cast_axis a[3];
    uint64_t sq;
};
rot_sample rot_eval(const sat_obb3_t& b,const sat_vec3_t& start,
    const sat_vec3_t& delta,const sat_vec3_t& angular,int64_t t,int64_t time32){
    rot_sample sample={};
    sample.matrix=rot_at(angular,time32);
    const sat_vec3_t rel=plus(start,scaled(delta,t));
    const sat_vec3_t local_world=rot_apply(sample.matrix,rel,true);
    for(int i=0;i<3;++i){
        const int64_t p=dot(local_world,b.axis[i]),h=half_at(b,i);
        sample.a[i]={p,0,h};
        const int64_t gap=p-clamp_extent(p,h);
        sample.sq+=uint64_t(gap*gap);
    }
    return sample;
}
void rot_geometry(const sat_obb3_t& b,const rot_sample& sample,
    sat_obb3_sphere_hit_t& hit){
    sat_obb3_t pose=b;
    for(int i=0;i<3;++i)pose.axis[i]=rot_apply(sample.matrix,b.axis[i],false);
    cast_geometry(pose,sample.a,0,hit);
}
}

sat_result_t sat_obb3_sphere_cast_rotating_interval(const sat_obb3_t* b,
    const sat_sphere_t* s,const sat_vec3_t* end,const sat_vec3_t* angular,
    sat_fx16_t start_time,sat_fx16_t duration,uint8_t max_samples,
    sat_obb3_rot_sphere_hit_t* out,uint8_t* found){
    if(!b||!s||!end||!angular||!out||!found||!valid(*b)||
       !bounded(s->center,center_limit)||!bounded(*end,center_limit)||
       s->radius<=0||s->radius>extent_limit||!bounded(*angular,one/2)||
       start_time<0||duration<=0||int64_t(start_time)+duration>one||
       !max_samples||max_samples>SAT_OBB3_ROT_CAST_MAX_SAMPLES)return SAT_ERR_INVALID_ARG;
    sat_obb3_rot_sphere_hit_t result={};
    if(!length2(*angular)){
        uint8_t hit=0;
        const sat_result_t r=sat_obb3_sphere_cast(b,s,end,&result.hit,&hit);
        if(r!=SAT_OK)return r;
        if(hit)*out=result;
        *found=hit;return SAT_OK;
    }
    // The accepted basis has Gram eigenvalues <= 1+3*(1/512+1/65536).
    // ||A^T|| <= 65/64. The ideal normalized-Euler path has angular
    // speed <= |omega|. The relative center norm is convex along the
    // segment and bounded by the larger endpoint norm. Therefore:
    // |d(local(t))/dt| <= ||A^T||*(|delta|+|omega|*max(|rel|)).
    const sat_vec3_t start=difference(s->center,b->center);
    const sat_vec3_t finish=difference(*end,b->center);
    const sat_vec3_t delta=difference(finish,start);
    const int64_t start_len=ceil_length(start),end_len=ceil_length(finish);
    const int64_t far=start_len>end_len?start_len:end_len;
    const int64_t spin=(ceil_length(*angular)*duration+one-1)/one;
    const int64_t linear=ceil_length(delta);
    const int64_t speed=(65*(linear+(spin*far+one-1)/one)+63)/64;
    const int64_t radius=s->radius;
    const uint64_t radius_sq=uint64_t(radius*radius);
    int64_t t=0;
    while(result.samples<max_samples){
        const rot_sample sample=rot_eval(*b,start,delta,*angular,t,
            int64_t(start_time)*one+int64_t(duration)*t);
        ++result.samples;
        const int64_t distance=int64_t(isqrt(sample.sq));
        // At absolute t=0 this matches the existing discrete predicate.
        const bool overlap=sample.sq<=radius_sq;
        if(distance<=radius+rot_distance_error){
            result.hit.t=sat_fx16_t(t);
            result.hit.initial_overlap=uint8_t(t==0&&overlap);
            result.hit.conservative=uint8_t(!result.hit.initial_overlap);
            rot_geometry(*b,sample,result.hit);
            *out=result;*found=1;return SAT_OK;
        }
        if(t==one||!speed){*found=0;return SAT_OK;}
        // A strictly positive lower bound on the separation at this time.
        // No contact can occur before clearance/speed elapses. Floor the
        // advance so never skip across the first possible impact.
        const int64_t clearance=distance-radius-rot_distance_error;
        const int64_t step=clearance*one/speed;
        if(step>one-t){*found=0;return SAT_OK;}
        if(!step||result.samples==max_samples){
            result.hit.t=sat_fx16_t(t);
            result.hit.conservative=1;
            result.budget_exhausted=uint8_t(step!=0);
            rot_geometry(*b,sample,result.hit);
            *out=result;*found=1;return SAT_OK;
        }
        t+=step;
    }
    return SAT_ERR_CAPACITY; // unreachable: every exhausted budget returns above
}



sat_result_t sat_obb3_sphere_cast_rotating(const sat_obb3_t* b,
    const sat_sphere_t* s,const sat_vec3_t* end,const sat_vec3_t* angular,
    uint8_t max_samples,sat_obb3_rot_sphere_hit_t* out,uint8_t* found){
    return sat_obb3_sphere_cast_rotating_interval(b,s,end,angular,0,SAT_FX16_ONE,
        max_samples,out,found);
}

sat_result_t sat_obb3_sphere_rotating_sample(const sat_obb3_t* b,
    const sat_sphere_t* s,const sat_vec3_t* angular,sat_fx16_t time,
    sat_obb3_rot_sphere_sample_t* out){
    if(!b||!s||!angular||!out||!valid(*b)||
       !bounded(s->center,center_limit)||s->radius<=0||s->radius>extent_limit||
       !bounded(*angular,one/2)||time<0||time>one)return SAT_ERR_INVALID_ARG;
    const sat_vec3_t zero={};
    const rot_sample sample=rot_eval(*b,difference(s->center,b->center),zero,
        *angular,0,int64_t(time)*one);
    sat_obb3_sphere_hit_t geometry={};
    rot_geometry(*b,sample,geometry);
    int64_t gap=int64_t(isqrt(sample.sq))-s->radius;
    if(!sample.sq){
        // Center in box: nearest face clearance is part of penetration.
        int64_t nearest=sample.a[0].half-abs64(sample.a[0].start);
        for(int i=1;i<3;++i){
            const int64_t d=sample.a[i].half-abs64(sample.a[i].start);
            if(d<nearest)nearest=d;
        }
        gap-=nearest;
    }
    *out={geometry.point,geometry.normal,sat_fx16_t(gap)};
    return SAT_OK;
}


// Box/box swept SAT and nonconvex rotational CCD. Projections use higher
// precision than the discrete SAT; only the output time/geometry is Q16.
namespace {
constexpr int64_t axis_one=int64_t(1)<<22;
constexpr int64_t axis_scale=axis_one/one;
constexpr int64_t box_cast_error=64; // raw Q16 distance units
struct cast_basis {
    sat_vec3_t hi[3];  // Q22, used for conservative projection radii
    sat_vec3_t low[3]; // Q16, sufficient for choosing arbitrary SAT axes
};
int64_t raw_dot(const sat_vec3_t& a,const sat_vec3_t& b){
    return int64_t(a.x)*b.x+int64_t(a.y)*b.y+int64_t(a.z)*b.z;
}
int64_t floor_div(int64_t n,int64_t d){
    const int64_t q=n/d;
    return q-(n<0&&n%d!=0?1:0);
}
int64_t ceil_div(int64_t n,int64_t d){
    const int64_t q=n/d;
    return q+(n>0&&n%d!=0?1:0);
}
cast_basis moving_basis(const sat_obb3_t& b,const sat_vec3_t& angular,int64_t t){
    cast_basis pose={};
    if(!t||!length2(angular)){
        for(int i=0;i<3;++i){
            const auto& v=b.axis[i];
            pose.hi[i]={sat_fx16_t(v.x*axis_scale),sat_fx16_t(v.y*axis_scale),
                sat_fx16_t(v.z*axis_scale)};
            pose.low[i]=v;
        }
        return pose;
    }
    const rot_matrix m=rot_at(angular,t*one);
    for(int i=0;i<3;++i){
        const auto& v=b.axis[i];
        sat_fx16_t r[3];
        for(int j=0;j<3;++j)
            r[j]=sat_fx16_t((m.m[j][0]*v.x+m.m[j][1]*v.y+m.m[j][2]*v.z)/
                (rot_one/axis_scale));
        pose.hi[i]={r[0],r[1],r[2]};
        pose.low[i]={sat_fx16_t(r[0]/axis_scale),sat_fx16_t(r[1]/axis_scale),
            sat_fx16_t(r[2]/axis_scale)};
    }
    return pose;
}
sat_vec3_t sweep_axis(const cast_basis& a,const cast_basis& b,int feature){
    if(feature<3)return a.low[feature];
    if(feature<6)return b.low[feature-3];
    return cross(a.low[(feature-6)/3],b.low[(feature-6)%3]);
}
bool usable_axis(const sat_vec3_t& axis){
    return length2(axis)>=uint64_t((one/1024)*(one/1024));
}
// Q32 projected radius, rounded outward. Each Q22*Q16 projection times
// a Q16 half extent fits signed int64 (<= ~2^62); divide BEFORE adding.
int64_t wide_radius(const sat_obb3_t& b,const cast_basis& basis,const sat_vec3_t& n){
    int64_t radius=0;
    for(int i=0;i<3;++i)
        radius+=ceil_div(half_at(b,i)*abs64(raw_dot(basis.hi[i],n)),axis_one);
    return radius;
}
struct gap_result {
    int64_t gap;
    sat_vec3_t normal;
    uint8_t feature;
};
gap_result strongest_gap(const sat_obb3_t& a,const sat_obb3_t& b,
    const cast_basis& ba,const cast_basis& bb,const sat_vec3_t& d){
    gap_result best={INT64_MIN,{},0};
    for(int i=0;i<15;++i){
        const sat_vec3_t axis=sweep_axis(ba,bb,i);
        if(!usable_axis(axis))continue;
        const sat_vec3_t n=normalized(axis);
        const int64_t p=raw_dot(d,n);
        const int64_t gap=abs64(p)-wide_radius(a,ba,n)-wide_radius(b,bb,n);
        if(gap>best.gap)best={gap,p<0?neg(n):n,uint8_t(i)};
    }
    return best;
}
sat_obb3_separation_t gap_output(const gap_result& g){
    return {g.normal,sat_fx16_t(floor_div(g.gap,one)),g.feature};
}
bool valid_cast(const sat_obb3_t* a,const sat_obb3_t* b,
    const sat_vec3_t* ea,const sat_vec3_t* eb){
    return a&&b&&ea&&eb&&valid(*a)&&valid(*b)&&bounded(*ea,center_limit)&&bounded(*eb,center_limit);
}
int64_t box_radius_upper(const sat_obb3_t& b){
    // Authored near-orthonormal basis spectral norm is <=65/64.
    return ceil_div(65*ceil_length(b.half),64);
}
}

sat_result_t sat_obb3_separation(const sat_obb3_t* a,const sat_obb3_t* b,
    sat_obb3_separation_t* out){
    if(!a||!b||!out||!valid(*a)||!valid(*b))return SAT_ERR_INVALID_ARG;
    const sat_vec3_t zero={};
    const cast_basis ba=moving_basis(*a,zero,0),bb=moving_basis(*b,zero,0);
    *out=gap_output(strongest_gap(*a,*b,ba,bb,difference(b->center,a->center)));
    return SAT_OK;
}

sat_result_t sat_obb3_cast(const sat_obb3_t* a,const sat_obb3_t* b,
    const sat_vec3_t* ea,const sat_vec3_t* eb,sat_obb3_cast_hit_t* out,uint8_t* found){
    if(!out||!found||!valid_cast(a,b,ea,eb))return SAT_ERR_INVALID_ARG;
    const sat_vec3_t zero={};
    const cast_basis ba=moving_basis(*a,zero,0),bb=moving_basis(*b,zero,0);
    const sat_vec3_t start=difference(b->center,a->center);
    const sat_vec3_t end=difference(*eb,*ea);
    const sat_vec3_t delta=difference(end,start);
    int64_t entry=0,exit=one;
    gap_result initial={INT64_MIN,{},0};
    // Each axis yields the interval |p+v*t| <= r. Intersect all 15
    // intervals, rounding the lower endpoint down and upper endpoint up.
    // Products with Q16 time fit int64 under the center envelope.
    for(int i=0;i<15;++i){
        const sat_vec3_t axis=sweep_axis(ba,bb,i);
        if(!usable_axis(axis))continue;
        const sat_vec3_t n=normalized(axis);
        const int64_t radius=wide_radius(*a,ba,n)+wide_radius(*b,bb,n);
        int64_t p=raw_dot(start,n),v=raw_dot(delta,n);
        const int64_t gap=abs64(p)-radius;
        if(gap>initial.gap)initial={gap,p<0?neg(n):n,uint8_t(i)};
        const int64_t finish=p+v;
        // Exact monotonic rejection on this axis avoids a rounding-only
        // time-zero hit when both endpoints are outside the same slab.
        if((p>radius&&finish>radius)||(p<-radius&&finish<-radius)){
            *found=0;return SAT_OK;
        }
        if(!v)continue;
        if(v<0){v=-v;p=-p;}
        const int64_t lo=floor_div((-radius-p)*one,v);
        const int64_t hi=ceil_div((radius-p)*one,v);
        if(lo>entry)entry=lo;
        if(hi<exit)exit=hi;
        if(entry>exit){*found=0;return SAT_OK;}
    }
    sat_obb3_cast_hit_t hit={};
    hit.t=sat_fx16_t(entry);
    hit.initial_overlap=uint8_t(initial.gap<=0);
    hit.conservative=uint8_t(!hit.initial_overlap);
    hit.axis=gap_output(entry?strongest_gap(*a,*b,ba,bb,plus(start,scaled(delta,entry))):initial);
    *out=hit;*found=1;return SAT_OK;
}

sat_result_t sat_obb3_cast_rotating(const sat_obb3_t* a,const sat_obb3_t* b,
    const sat_vec3_t* ea,const sat_vec3_t* eb,const sat_vec3_t* wa,const sat_vec3_t* wb,
    uint8_t max_samples,sat_obb3_cast_hit_t* out,uint8_t* found){
    if(!out||!found||!wa||!wb||!valid_cast(a,b,ea,eb)||
       !bounded(*wa,one/2)||!bounded(*wb,one/2)||!max_samples||
       max_samples>SAT_OBB3_ROT_CAST_MAX_SAMPLES)return SAT_ERR_INVALID_ARG;
    if(!length2(*wa)&&!length2(*wb))return sat_obb3_cast(a,b,ea,eb,out,found);
    const sat_vec3_t start=difference(b->center,a->center);
    const sat_vec3_t delta=difference(difference(*eb,*ea),start);
    // Separation along ANY fixed axis remains a valid lower bound.
    // A box point can move no faster than |linear|+|omega|*circumradius.
    // The additional 65/64 bounds the norm of the Q16 sampled axis.
    const int64_t speed=ceil_div(65*(ceil_length(delta)+
        ceil_div(ceil_length(*wa)*box_radius_upper(*a),one)+
        ceil_div(ceil_length(*wb)*box_radius_upper(*b),one)),64);
    sat_obb3_cast_hit_t hit={};
    int64_t t=0;
    while(hit.samples<max_samples){
        const cast_basis ba=moving_basis(*a,*wa,t),bb=moving_basis(*b,*wb,t);
        const gap_result sample=strongest_gap(*a,*b,ba,bb,plus(start,scaled(delta,t)));
        ++hit.samples;
        hit.t=sat_fx16_t(t);hit.axis=gap_output(sample);
        hit.initial_overlap=uint8_t(t==0&&sample.gap<=0);
        hit.conservative=uint8_t(!hit.initial_overlap);
        // Q22 rotated axes, outward radius rounding and relative Q16
        // center interpolation are covered by this fixed error allowance.
        const int64_t clearance=floor_div(sample.gap,one)-box_cast_error;
        if(clearance<=0){*out=hit;*found=1;return SAT_OK;}
        if(t==one||!speed){*found=0;return SAT_OK;}
        const int64_t step=clearance*one/speed;
        if(step>one-t){*found=0;return SAT_OK;}
        if(!step||hit.samples==max_samples){
            hit.budget_exhausted=uint8_t(step!=0);
            *out=hit;*found=1;return SAT_OK;
        }
        t+=step;
    }
    return SAT_ERR_CAPACITY; // unreachable
}
