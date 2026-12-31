#ifndef SATURN_DETAIL_SINCOS_SH2_H
#define SATURN_DETAIL_SINCOS_SH2_H

/* Keep the two multiplies in the caller. GNU as accepts semicolons
 * between SH-2 instructions, so the entire block can be stringified. */
#define SAT_DETAIL_SH2_CODE(...) #__VA_ARGS__

static inline void sat_detail_sincos16_sh2(const sat_detail_sine_sample_t* pair,
                                          int32_t fraction, sat_fx16_t* sine,
                                          sat_fx16_t* cosine) {
    int32_t s, c, delta;
    __asm__(SAT_DETAIL_SH2_CODE(
        mov.l @(4,%[pair]),%[delta];
        muls.w %[fraction],%[delta];
        mov.l @%[pair],%[s];
        mov.l @(12,%[pair]),%[delta];
        sts macl,%[c];
        muls.w %[fraction],%[delta];
        shlr8 %[c];
        exts.w %[c],%[c];
        add %[c],%[s];
        mov.l @(8,%[pair]),%[c];
        sts macl,%[delta];
        shlr8 %[delta];
        exts.w %[delta],%[delta];
        add %[delta],%[c]
    ) : [s] "=&r"(s), [c] "=&r"(c), [delta] "=&r"(delta)
      : [pair] "r"(pair), [fraction] "r"(fraction)
      : "macl", "memory");
    *sine = s;
    *cosine = c;
}

#undef SAT_DETAIL_SH2_CODE
#endif
