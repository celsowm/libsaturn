#ifndef SATURN_MATH_TRIG_H
#define SATURN_MATH_TRIG_H

#include "saturn/core.h"

#ifdef __cplusplus
extern "C" {
#endif

/* One turn is 256 or 65536 steps. */
typedef uint8_t sat_angle_t;
typedef uint16_t sat_angle16_t;

/* Each entry holds the value and the difference to the next sample. */
typedef struct sat_detail_sine_sample {
    sat_fx16_t value;
    int32_t delta;
} sat_detail_sine_sample_t;

/* Each row contains the sine sample and the sample a quarter turn later. */
typedef struct sat_detail_sine_table {
    sat_detail_sine_sample_t samples[256][2];
} sat_detail_sine_table_t;

extern const sat_detail_sine_table_t sat_detail_sine_table;

/* Q16.16 table values for the 8-bit angle. */
static inline sat_fx16_t sat_sin8(sat_angle_t angle) {
    return sat_detail_sine_table.samples[angle][0].value;
}

static inline sat_fx16_t sat_cos8(sat_angle_t angle) {
    return sat_sin8((sat_angle_t)(angle + 64u));
}

static inline sat_fx16_t sat_detail_interpolate_sine(sat_detail_sine_sample_t sample, int32_t fraction) {
    const int32_t product = sample.delta * fraction;
#if defined(__sh__)
    /* The scaled delta fits in 16 bits. SHLR8 and EXTS.W implement the
     * arithmetic shift without a call to the signed-shift helper. */
    return sample.value + (int16_t)((uint32_t)product >> 8);
#else
    return sample.value + (product >> 8);
#endif
}

/* Q16.16 results from linear interpolation of the shared 256-entry table. */
static inline sat_fx16_t sat_sin16(sat_angle16_t angle) {
    return sat_detail_interpolate_sine(sat_detail_sine_table.samples[angle >> 8][0], angle & 255);
}

static inline sat_fx16_t sat_cos16(sat_angle16_t angle) {
    return sat_sin16((sat_angle16_t)(angle + 16384u));
}

#if defined(__sh__)
#include "saturn/detail/sincos_sh2.h"
#endif

/* Both outputs are optional. Use distinct destinations for both results. */
static inline void sat_sincos16(sat_angle16_t angle, sat_fx16_t* sine, sat_fx16_t* cosine) {
    const sat_angle_t index = (sat_angle_t)(angle >> 8);
    const int32_t fraction = angle & 255;
    const sat_detail_sine_sample_t* pair = sat_detail_sine_table.samples[index];
#if defined(__sh__)
    if (sine && cosine) {
        sat_detail_sincos16_sh2(pair, fraction, sine, cosine);
        return;
    }
#endif
    if (sine) *sine = sat_detail_interpolate_sine(pair[0], fraction);
    if (cosine) *cosine = sat_detail_interpolate_sine(pair[1], fraction);
}

#ifdef __cplusplus
}
#endif

#endif
