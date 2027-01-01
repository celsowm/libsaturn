#ifndef SATURN_DETAIL_DIVU_SH2_H
#define SATURN_DETAIL_DIVU_SH2_H

/* One base register covers DVSR, DVDNTH and DVDNTL. Keep the scaled
 * dividend in registers and read the quotient from the start register. */
#define SAT_DETAIL_SH2_CODE(...) #__VA_ARGS__

static inline int32_t sat_detail_divu_scaled(int32_t a) {
    uint32_t high;
    __asm__ volatile(SAT_DETAIL_SH2_CODE(
        swap.w %[a],%[high];
        exts.w %[high],%[high];
        mov.l %[high],@(16,%[base]);
        shll16 %[a];
        mov.l %[a],@(20,%[base]);
        mov.l @(20,%[base]),%[a]
    ) : [a] "+&r"(a), [high] "=&r"(high)
      : [base] "r"(SAT_DETAIL_DIVU_DIVISOR)
      : "memory");
    return a;
}

#undef SAT_DETAIL_SH2_CODE
#endif
