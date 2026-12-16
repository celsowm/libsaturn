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
