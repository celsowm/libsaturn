#ifndef SATURN_CORE_MATH_TRIG_HPP
#define SATURN_CORE_MATH_TRIG_HPP

#include "saturn/math_trig.h"

namespace saturn::core::trig {

static inline sat_fx16_t sin8(sat_angle_t a) { return sat_sin8(a); }
static inline sat_fx16_t cos8(sat_angle_t a) { return sat_cos8(a); }
static inline sat_fx16_t sin16(sat_angle16_t a) { return sat_sin16(a); }
static inline sat_fx16_t cos16(sat_angle16_t a) { return sat_cos16(a); }
static inline void sincos16(sat_angle16_t a, sat_fx16_t* sine, sat_fx16_t* cosine) {
    sat_sincos16(a, sine, cosine);
}

inline sat_angle16_t angle_from_degrees(sat_fx16_t degrees) {
    // The Q16 scale cancels the 65536 steps per turn. Use unsigned magnitude
    // so the rounding bias also fits at both ends of the signed range.
    const uint32_t raw = static_cast<uint32_t>(degrees);
    const uint32_t magnitude = degrees < 0 ? 0u - raw : raw;
    const uint32_t steps = (magnitude + 180u) / 360u;
    return static_cast<sat_angle16_t>(degrees < 0 ? 0u - steps : steps);
}

}

#endif
