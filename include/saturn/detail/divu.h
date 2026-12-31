#ifndef SATURN_DETAIL_DIVU_H
#define SATURN_DETAIL_DIVU_H

#include <stdint.h>

/* SH7604 register layout shared by the public inline math and the SDK. */
#define SAT_DETAIL_DIVU_DIVISOR 0xFFFFFF00u
#define SAT_DETAIL_DIVU_WORD    0xFFFFFF04u
#define SAT_DETAIL_DIVU_CONTROL 0xFFFFFF08u
#define SAT_DETAIL_DIVU_HIGH    0xFFFFFF10u
#define SAT_DETAIL_DIVU_LOW     0xFFFFFF14u

#if defined(__sh__)
#include "saturn/detail/divu_sh2.h"

static inline void sat_detail_divu_start(uint32_t high, uint32_t low, int32_t divisor) {
    *(volatile uint32_t*)SAT_DETAIL_DIVU_DIVISOR = (uint32_t)divisor;
    *(volatile uint32_t*)SAT_DETAIL_DIVU_HIGH = high;
    *(volatile uint32_t*)SAT_DETAIL_DIVU_LOW = low;
    __asm__ volatile("" ::: "memory");
}

static inline int32_t sat_detail_divu_quotient(void) {
    return (int32_t)*(volatile uint32_t*)SAT_DETAIL_DIVU_LOW;
}
#endif

#endif
