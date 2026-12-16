#include "saturn/sphere3_ccd.h"
#include <stdint.h>

namespace {
constexpr int64_t one=65536, center_limit=1024*one, radius_limit=128*one;
using V=sat_vec3_t;
using F=sat_fx16_t;
bool narrow(int64_t v,F& out){
    if(v<INT32_MIN||v>INT32_MAX)return false;
    out=F(v);return true;
}
bool add(const V& a,const V& b,V& out){
    return narrow(int64_t(a.x)+b.x,out.x)&&narrow(int64_t(a.y)+b.y,out.y)&&
        narrow(int64_t(a.z)+b.z,out.z);
}
bool sub(const V& a,const V& b,V& out){
    return narrow(int64_t(a.x)-b.x,out.x)&&narrow(int64_t(a.y)-b.y,out.y)&&
        narrow(int64_t(a.z)-b.z,out.z);
}
V scaled(const V& v,F t){
    return {F(int64_t(v.x)*t/one),F(int64_t(v.y)*t/one),F(int64_t(v.z)*t/one)};
}
bool inside_envelope(const V& v){
    return v.x>=-center_limit&&v.x<=center_limit&&v.y>=-center_limit&&
        v.y<=center_limit&&v.z>=-center_limit&&v.z<=center_limit;
}
bool fraction(F v){return v>=0&&v<=one;}
bool angular_ok(const V& v){
    return v.x>=-one/2&&v.x<=one/2&&v.y>=-one/2&&v.y<=one/2&&
        v.z>=-one/2&&v.z<=one/2;
}
bool pose(const sat_sphere3_ccd_collider_t& c,F t,sat_obb3_t& box){
    box=c.box;
    return add(c.box.center,scaled(c.velocity,t),box.center)&&inside_envelope(box.center);
}
// Drift for a fractional tick using the same quaternion integration as the
// published rigidbody API. Never change the per-tick linear/angular speeds.
sat_result_t drift(sat_rigidbody3_t& body,F t){
    if(!t)return SAT_OK;
    sat_rigidbody3_t next=body;
    next.velocity=scaled(body.velocity,t);
    next.angular_velocity=scaled(body.angular_velocity,t);
    const V zero={};
    const sat_result_t r=sat_rigidbody3_step(&next,&zero);
    if(r!=SAT_OK)return r;
    if(!inside_envelope(next.position))return SAT_ERR_CAPACITY;
    next.velocity=body.velocity;next.angular_velocity=body.angular_velocity;
    body=next;return SAT_OK;
}
// Use the actual radial sphere surface rather than a box point at the
// finer internal TOI. A normal impulse should not spin an ideal sphere.
bool closing(const V& sphere,const V& box,const V& normal){
    return (int64_t(sphere.x)-box.x)*normal.x+
        (int64_t(sphere.y)-box.y)*normal.y+
        (int64_t(sphere.z)-box.z)*normal.z<0;
}
struct candidate {
    sat_obb3_sphere_hit_t hit;
    F depth, advance;
    uint16_t index;
    uint8_t rotating, blocked;
};
bool spinning(const V& v){return v.x||v.y||v.z;}

// q(t)=normalize((t*omega/2,1)) has instantaneous world angular
// velocity omega/(1+|t*omega/2|^2), not a constant angular velocity.
V instantaneous_spin(const V& omega,F time){
    const int64_t x=int64_t(omega.x)*time/(2*one);
    const int64_t y=int64_t(omega.y)*time/(2*one);
    const int64_t z=int64_t(omega.z)*time/(2*one);
    const int64_t den=one*one+x*x+y*y+z*z;
    return {F(int64_t(omega.x)*one*one/den),F(int64_t(omega.y)*one*one/den),
        F(int64_t(omega.z)*one*one/den)};
}


sat_result_t step_impl(sat_rigidbody3_t* body,const V* kick,
    const sat_sphere3_ccd_collider_t* colliders,const V* angular,uint16_t count,
    const sat_sphere3_ccd_params_t* p,F start_time,F contact_slop,
    uint8_t max_samples,sat_sphere3_ccd_rotating_result_t* out){
    if(!body||!kick||!p||!out||(count&&!colliders)||
       count>SAT_SPHERE3_CCD_MAX_COLLIDERS||
       p->radius<=0||p->radius>radius_limit||p->duration<=0||
       p->duration>one||start_time<0||int64_t(start_time)+p->duration>one||
       contact_slop<0||contact_slop>one/16||
       !max_samples||max_samples>SAT_OBB3_ROT_CAST_MAX_SAMPLES||
       p->bounce_threshold<0||p->separation_bias<0||
       p->separation_bias>one/64||!p->max_impacts||
       p->max_impacts>SAT_SPHERE3_CCD_MAX_IMPACTS||
       body->inverse_mass<=0||!inside_envelope(body->position)||
       !angular_ok(body->angular_velocity))return SAT_ERR_INVALID_ARG;
    sat_mat4_t matrix;
    if(sat_rigidbody3_model_matrix(body,&matrix)!=SAT_OK)return SAT_ERR_INVALID_ARG;
    // Eager validation also covers colliders not reached before budget
    // exhaustion. The collider sweep stays within the envelope by convexity.
    const sat_sphere_t initial={body->position,p->radius};
    for(uint16_t i=0;i<count;++i){
        const auto& c=colliders[i];
        sat_obb3_contact_t contact;uint8_t found;
        sat_obb3_t begin,end;
        if(!fraction(c.restitution)||!fraction(c.friction)||
           (angular&&!angular_ok(angular[i]))||!pose(c,start_time,begin)||
           !pose(c,start_time+p->duration,end)||
           sat_obb3_sphere_contact(&c.box,&initial,&contact,nullptr,&found)!=SAT_OK)
            return SAT_ERR_INVALID_ARG;
    }

    sat_rigidbody3_t ball=*body;
    if(!add(ball.velocity,*kick,ball.velocity))return SAT_ERR_CAPACITY;
    sat_sphere3_ccd_rotating_result_t full={};
    full.blocked_collider=SAT_SPHERE3_CCD_NO_COLLIDER;
    auto& result=full.step;
    result.last_collider=SAT_SPHERE3_CCD_NO_COLLIDER;
    result.remaining=p->duration;
    while(result.remaining>0){
        V endpoint;
        if(!add(ball.position,scaled(ball.velocity,result.remaining),endpoint)||
           !inside_envelope(endpoint))return SAT_ERR_CAPACITY;
        const sat_sphere_t sphere={ball.position,p->radius};
        candidate best={};bool any=false;
        for(uint16_t i=0;i<count;++i){
            const auto& c=colliders[i];
            sat_obb3_t box,box_end;
            V displacement,relative_end;
            if(!pose(c,start_time+result.elapsed,box)||!pose(c,start_time+p->duration,box_end)||
               !sub(box_end.center,box.center,displacement)||
               !sub(endpoint,displacement,relative_end)||
               !inside_envelope(relative_end))return SAT_ERR_CAPACITY;
            candidate next={};uint8_t found=0;
            sat_result_t r;
            if(angular&&spinning(angular[i])){
                sat_obb3_rot_sphere_hit_t rotating={};
                r=sat_obb3_sphere_cast_rotating_interval(&box,&sphere,&relative_end,
                    &angular[i],start_time+result.elapsed,result.remaining,
                    max_samples,&rotating,&found);
                next.hit=rotating.hit;
                next.rotating=1;
                next.blocked=rotating.budget_exhausted;
            }else{
                r=sat_obb3_sphere_cast(&box,&sphere,&relative_end,&next.hit,&found);
            }
            if(r!=SAT_OK)return r;
            if(!found)continue;
            if(!next.rotating&&next.hit.initial_overlap){
                sat_obb3_contact_t contact;
                r=sat_obb3_sphere_contact(&box,&sphere,&contact,nullptr,&found);
                if(r!=SAT_OK)return r;
                if(!found)return SAT_ERR_CAPACITY;
                next.depth=contact.depth;
                next.hit.normal=contact.normal;
                // Tangent/separating touches cannot re-enter a convex box
                // with constant relative translation. Do correct penetration.
                if(!next.depth&&!closing(ball.velocity,c.velocity,next.hit.normal))continue;
            }
            next.index=i;
            next.advance=F(int64_t(result.remaining)*next.hit.t/one);
            // Compare normalized TOIs before rounding the partial tick.
            if(!any||next.hit.t<best.hit.t){best=next;any=true;}
        }
        if(!any){
            const sat_result_t r=drift(ball,result.remaining);
            if(r!=SAT_OK)return r;
            result.elapsed=p->duration;result.remaining=0;break;
        }
        // Never drift unchecked after reaching the impact budget.
        if(result.impacts==p->max_impacts){result.exhausted=1;break;}
        sat_result_t r=drift(ball,best.advance);
        if(r!=SAT_OK)return r;
        result.elapsed+=best.advance;
        result.remaining-=best.advance;

        const auto& c=colliders[best.index];
        sat_obb3_t current;
        const F absolute=start_time+result.elapsed;
        if(!pose(c,absolute,current))return SAT_ERR_CAPACITY;
        if(best.blocked){
            full.blocked_collider=best.index;
            full.blocked_reason=SAT_SPHERE3_CCD_ROT_BLOCK_BUDGET;
            break;
        }
        if(best.rotating){
            // Re-evaluate at the actual rounded-down drift time rather
            // than applying stale geometry from the finer sweep sample.
            const sat_sphere_t at_impact={ball.position,p->radius};
            sat_obb3_rot_sphere_sample_t sample={};
            r=sat_obb3_sphere_rotating_sample(&current,&at_impact,
                &angular[best.index],absolute,&sample);
            if(r!=SAT_OK)return r;
            if(sample.signed_gap>contact_slop){
                full.blocked_collider=best.index;
                full.blocked_reason=SAT_SPHERE3_CCD_ROT_BLOCK_GAP;
                break;
            }
            best.hit.normal=sample.normal;
            best.depth=sample.signed_gap<0?-sample.signed_gap:0;
        }
        sat_rigidbody3_t kinematic={};
        const V zero={};
        r=sat_rigidbody3_init(&kinematic,0,&zero);
        if(r!=SAT_OK)return r;
        kinematic.position=current.center;
        kinematic.velocity=c.velocity;
        if(best.rotating)kinematic.angular_velocity=instantaneous_spin(angular[best.index],absolute);
        sat_contact3_constraint_t contact={};
        contact.normal=best.hit.normal;
        if(!sub(ball.position,scaled(contact.normal,p->radius),contact.point)||
           !narrow(int64_t(best.depth)+p->separation_bias,contact.depth))
            return SAT_ERR_CAPACITY;
        contact.restitution=c.restitution;contact.friction=c.friction;
        contact.bounce_threshold=p->bounce_threshold;
        contact.correction_fraction=SAT_FX16_ONE;
        r=sat_contact3_solve(&kinematic,&ball,&contact,nullptr);
        if(r!=SAT_OK)return r;
        if(!inside_envelope(ball.position))return SAT_ERR_CAPACITY;
        ++result.impacts;
        if(best.hit.conservative)++result.conservative_hits;
        result.last_collider=best.index;
    }
    *body=ball;*out=full;return SAT_OK;
}
}

sat_result_t sat_sphere3_ccd_step(sat_rigidbody3_t* body,const V* kick,
    const sat_sphere3_ccd_collider_t* colliders,uint16_t count,
    const sat_sphere3_ccd_params_t* p,sat_sphere3_ccd_result_t* out){
    if(!out)return SAT_ERR_INVALID_ARG;
    sat_sphere3_ccd_rotating_result_t result={};
    const sat_result_t r=step_impl(body,kick,colliders,nullptr,count,p,
        0,0,SAT_OBB3_ROT_CAST_MAX_SAMPLES,&result);
    if(r==SAT_OK)*out=result.step;
    return r;
}

sat_result_t sat_sphere3_ccd_step_rotating(sat_rigidbody3_t* body,const V* kick,
    const sat_sphere3_ccd_collider_t* colliders,const V* angular,uint16_t count,
    const sat_sphere3_ccd_rotating_params_t* p,sat_sphere3_ccd_rotating_result_t* out){
    if(!p||(count&&!angular))return SAT_ERR_INVALID_ARG;
    return step_impl(body,kick,colliders,angular,count,&p->step,p->start_time,
        p->contact_slop,p->max_samples,out);
}


namespace {
// The rigidbody quaternion's accepted squared-length tolerance is looser
// than the OBB basis tolerance. Normalize a copy before generating axes.
sat_result_t dynamic_box(const sat_rigidbody3_t& body,const V& half,sat_obb3_t& out){
    sat_rigidbody3_t unit=body;
    sat_result_t r=sat_rigidbody3_normalize_quat(&body.orientation,&unit.orientation);
    if(r!=SAT_OK)return r;
    sat_mat4_t matrix;
    r=sat_rigidbody3_model_matrix(&unit,&matrix);
    if(r!=SAT_OK)return r;
    return sat_obb3_from_matrix(&matrix,&half,&out);
}

sat_result_t drift_pair(sat_rigidbody3_t& sphere,sat_rigidbody3_t& box,F t){
    const sat_result_t r=drift(sphere,t);
    return r==SAT_OK?drift(box,t):r;
}

bool valid_body(const sat_rigidbody3_t& body){
    sat_mat4_t matrix;
    return body.inverse_mass>0&&inside_envelope(body.position)&&
        angular_ok(body.angular_velocity)&&sat_rigidbody3_model_matrix(&body,&matrix)==SAT_OK;
}
}

sat_result_t sat_sphere3_ccd_step_pair(sat_rigidbody3_t* sphere_body,
    sat_rigidbody3_t* box_body,const V* sphere_kick,const V* box_kick,
    const sat_sphere3_ccd_pair_params_t* p,sat_sphere3_ccd_pair_result_t* out){
    if(!sphere_body||!box_body||sphere_body==box_body||!sphere_kick||!box_kick||!p||!out||
       !valid_body(*sphere_body)||!valid_body(*box_body)||
       p->step.radius<=0||p->step.radius>radius_limit||p->step.duration<=0||p->step.duration>one||
       p->step.bounce_threshold<0||p->step.separation_bias<0||p->step.separation_bias>one/64||
       !p->step.max_impacts||p->step.max_impacts>SAT_SPHERE3_CCD_MAX_IMPACTS||
       !fraction(p->restitution)||!fraction(p->friction)||p->contact_slop<0||
       p->contact_slop>one/16||!p->max_samples||
       p->max_samples>SAT_OBB3_ROT_CAST_MAX_SAMPLES)return SAT_ERR_INVALID_ARG;
    sat_obb3_t box;
    if(dynamic_box(*box_body,p->box_half,box)!=SAT_OK)return SAT_ERR_INVALID_ARG;
    sat_rigidbody3_t ball=*sphere_body,car=*box_body;
    if(!add(ball.velocity,*sphere_kick,ball.velocity)||
       !add(car.velocity,*box_kick,car.velocity))return SAT_ERR_CAPACITY;
    sat_sphere3_ccd_pair_result_t result={};
    result.remaining=p->step.duration;
    const V zero={};
    while(result.remaining>0){
        sat_result_t r=dynamic_box(car,p->box_half,box);
        if(r!=SAT_OK)return r;
        V sphere_end,box_end,relative_end;
        const V box_delta=scaled(car.velocity,result.remaining);
        if(!add(ball.position,scaled(ball.velocity,result.remaining),sphere_end)||
           !add(car.position,box_delta,box_end)||!inside_envelope(sphere_end)||
           !inside_envelope(box_end)||!sub(sphere_end,box_delta,relative_end)||
           !inside_envelope(relative_end))return SAT_ERR_CAPACITY;
        const V angular_delta=scaled(car.angular_velocity,result.remaining);
        const bool rotates=spinning(angular_delta);
        const sat_sphere_t sphere={ball.position,p->step.radius};
        sat_obb3_rot_sphere_hit_t hit={};
        uint8_t found=0;
        // Zero angular delta delegates to the exact translational cast.
        r=sat_obb3_sphere_cast_rotating(&box,&sphere,&relative_end,&angular_delta,
            p->max_samples,&hit,&found);
        if(r!=SAT_OK)return r;
        if(found&&!rotates&&hit.hit.initial_overlap){
            sat_obb3_contact_t contact={};
            uint8_t overlapping=0;
            r=sat_obb3_sphere_contact(&box,&sphere,&contact,nullptr,&overlapping);
            if(r!=SAT_OK)return r;
            if(!overlapping)return SAT_ERR_CAPACITY;
            // With fixed orientation and linear relative motion, a
            // separating/tangential touch cannot re-enter the box.
            if(!contact.depth&&!closing(ball.velocity,car.velocity,contact.normal))found=0;
        }
        if(!found){
            r=drift_pair(ball,car,result.remaining);
            if(r!=SAT_OK)return r;
            result.elapsed=p->step.duration;result.remaining=0;break;
        }
        if(result.impacts==p->step.max_impacts){result.exhausted=1;break;}
        const F advance=F(int64_t(result.remaining)*hit.hit.t/one);
        r=drift_pair(ball,car,advance);
        if(r!=SAT_OK)return r;
        result.elapsed+=advance;
        result.remaining-=advance;
        if(hit.budget_exhausted){
            result.blocked_reason=SAT_SPHERE3_CCD_PAIR_BLOCK_BUDGET;break;
        }

        // Rebuild the actual pose and sample contact geometry at the
        // rounded-down drift time. Both bodies have been advanced together.
        r=dynamic_box(car,p->box_half,box);
        if(r!=SAT_OK)return r;
        const sat_sphere_t at_impact={ball.position,p->step.radius};
        sat_obb3_rot_sphere_sample_t sample={};
        r=sat_obb3_sphere_rotating_sample(&box,&at_impact,&zero,0,&sample);
        if(r!=SAT_OK)return r;
        if(sample.signed_gap>p->contact_slop){
            result.blocked_reason=SAT_SPHERE3_CCD_PAIR_BLOCK_GAP;break;
        }
        sat_contact3_constraint_t contact={};
        contact.normal=sample.normal;
        // Share a single radial sphere surface point for both impulses.
        // Normal force has no intended sphere torque, but a box lever
        // arm can generate torque on the now-dynamic box.
        if(!sub(ball.position,scaled(sample.normal,p->step.radius),contact.point)||
           !narrow(int64_t(sample.signed_gap<0?-sample.signed_gap:0)+
               p->step.separation_bias,contact.depth))return SAT_ERR_CAPACITY;
        contact.restitution=p->restitution;
        contact.friction=p->friction;
        contact.bounce_threshold=p->step.bounce_threshold;
        contact.correction_fraction=SAT_FX16_ONE;
        // Use the stored physical angular velocities for the impulse.
        // The normalized-Euler path is an integration approximation,
        // not an artificial damping of either body's angular momentum.
        r=sat_contact3_solve(&car,&ball,&contact,&result.last_contact);
        if(r!=SAT_OK)return r;
        if(!inside_envelope(ball.position)||!inside_envelope(car.position))return SAT_ERR_CAPACITY;
        ++result.impacts;
        if(hit.hit.conservative||sample.signed_gap>0)++result.conservative_hits;
    }
    *sphere_body=ball;*box_body=car;*out=result;return SAT_OK;
}
