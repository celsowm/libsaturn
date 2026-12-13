#ifndef SATURN_INSNBENCH_H
#define SATURN_INSNBENCH_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Instruction costs on the console itself, one kind of instruction at a time, which emulators do
 * not reproduce (docs/REAL_HARDWARE.md: the console runs the same code about twice as slow as
 * Ymir). A program runs these on each CPU on real hardware and shows the numbers.
 *
 * sat_insnbench_run runs `groups` passes of a loop whose body is 8 units of one operation, with
 * this CPU's interrupts masked, and returns the time in FRT ticks. Every loop has the same frame
 * (two register moves, dt, bf/s with a nop slot, the top aligned to 4 bytes), so a run of
 * SAT_INSNBENCH_LOOP is the baseline to subtract: sat_insnbench_ns10 does that.
 *
 * Units, 8 a pass:
 *   NOP                   nop
 *   ADD, SHLL2, SWAPW     a dependent chain through r0
 *   MULSW                 muls.w r1,r2 followed by sts macl,r0
 *   MACW, MACL            mac.w / mac.l @r6+,@r7+ over the scratch buffer
 *   LOADW, LOADL          mov.w / mov.l @r6+,r0 over the scratch buffer
 *   STOREW, STOREL        mov.w / mov.l r0,@(disp,r7) over the scratch buffer
 *   BRANCH_NOT_TAKEN      bf with T set (one cmp/eq a pass sets it)
 *   BRANCH_TAKEN          bra to the next instruction, with a nop in the delay slot
 *   BRANCH_TAKEN_FILLED   the same with an add in the delay slot
 *   CALL_RETURN           jsr to a leaf that is rts, nop
 * The scratch buffer needs 32 bytes at a multiple of 4; the reads and writes hit its cache line,
 * so point it at High WRAM, Low WRAM or a cache-through address to price each. Keep a run under
 * the FRT's wrap (about 70 ms): 4000 passes is a few ms. On a build that is not for the SH-2 the
 * run returns 0. */
typedef enum sat_insnbench_op {
    SAT_INSNBENCH_LOOP = 0,
    SAT_INSNBENCH_NOP,
    SAT_INSNBENCH_ADD,
    SAT_INSNBENCH_SHLL2,
    SAT_INSNBENCH_SWAPW,
    SAT_INSNBENCH_MULSW,
    SAT_INSNBENCH_MACW,
    SAT_INSNBENCH_MACL,
    SAT_INSNBENCH_LOADW,
    SAT_INSNBENCH_LOADL,
    SAT_INSNBENCH_STOREW,
    SAT_INSNBENCH_STOREL,
    SAT_INSNBENCH_BRANCH_NOT_TAKEN,
    SAT_INSNBENCH_BRANCH_TAKEN,
    SAT_INSNBENCH_BRANCH_TAKEN_FILLED,
    SAT_INSNBENCH_CALL_RETURN,
    SAT_INSNBENCH_OPS
} sat_insnbench_op_t;

/* FRT ticks for the run, or 0 if `op` is out of range, `groups` is 0 or `scratch` is not 4-aligned. */
uint32_t sat_insnbench_run(sat_insnbench_op_t op, uintptr_t scratch, uint32_t groups);

/* Nanoseconds per unit, times 10, from a run's ticks and the LOOP run's ticks (0 if the run is
 * not longer than its baseline). */
uint32_t sat_insnbench_ns10(uint32_t ticks, uint32_t baseline_ticks, uint32_t groups);

/* A short name, at most 8 characters, or "" for an out-of-range op. */
const char* sat_insnbench_name(sat_insnbench_op_t op);

#ifdef __cplusplus
}
#endif

#endif
