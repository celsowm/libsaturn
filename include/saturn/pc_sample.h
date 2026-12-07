#ifndef SATURN_PC_SAMPLE_H
#define SATURN_PC_SAMPLE_H

#include <stdint.h>

#include "saturn/core.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Statistical profiler: where a CPU spends its time on real hardware.
 *
 * A timer interrupt on the calling SH-2 (its watchdog timer, as an interval
 * timer) reads the
 * program counter it interrupted and adds one to a histogram of fixed-size
 * blocks of code. After a few seconds the busiest blocks are where the time
 * goes, cache misses and bus waits included, which an emulator's timing does
 * not show. Map a block back to functions with the program's link map
 * (tools/pc_sample_report.py).
 *
 * Each CPU starts and stops its own sampler: call sat_pc_sample_start on the
 * Master for the Master and from a Slave task for the Slave. A sampler costs
 * about 70 cycles a sample. The handler runs from the cache-through alias and
 * reads and writes the sampler only through it, so it leaves the caches as they
 * were, and the other CPU may read or clear a sampler at any time.
 *
 * Interrupt use: the CPU's watchdog timer in interval mode (start fails with
 * SAT_ERR_BUSY if it runs as a watchdog), its interrupt at priority 15 (IPRA;
 * an SCU interrupt setup that clears IPRA afterwards stops the sampler), and on
 * the Slave an SR mask of 14 while sampling. The FRT is left alone.
 * sat_pc_sample_stop puts all of it back. A
 * sample falls on the first instruction after a stretch run with the SR mask at
 * 15 (a critical section), not inside it. */

typedef struct sat_pc_sample {
    uint16_t* blocks;           /* counts, one per block; a count stops at 0xFFFF */
    uint32_t base;              /* first address sampled */
    uint32_t limit;             /* bytes sampled from base: count << shift */
    uint32_t shift;             /* log2 of the block size, 1..15 */
    volatile uint32_t total;    /* samples taken */
    volatile uint32_t outside;  /* samples outside [base, base + limit) */
    uint16_t period;            /* timer counts between samples (64 CPU clocks each) */
    uint16_t reload;            /* the handler's counter write */
    uint32_t count;             /* blocks */
} sat_pc_sample_t;

/* Starts sampling on the calling CPU into `sampler`, which keeps `blocks` (count
 * entries, caller-owned). `period`, 16 to 256, is in 64 CPU clocks: 192 is
 * about 2,300 samples a second, 256 about 1,700. Clears the counts. Fails if
 * this CPU already samples or an argument is out of range. */
sat_result_t sat_pc_sample_start(sat_pc_sample_t* sampler, uint16_t* blocks, uint32_t count,
                                 uint32_t base, unsigned shift, uint16_t period);

/* Stops the calling CPU's sampler and puts its interrupt state back. */
void sat_pc_sample_stop(void);

/* Zeroes the counts, from either CPU. */
void sat_pc_sample_clear(sat_pc_sample_t* sampler);

/* The `n` busiest blocks, busiest first: their indices and counts. Returns how
 * many it found (blocks with no sample are left out). Reads through the
 * cache-through alias, so it sees the other CPU's counts. */
uint32_t sat_pc_sample_top(const sat_pc_sample_t* sampler, uint16_t* index, uint16_t* hits,
                           uint32_t n);

#ifdef __cplusplus
}
#endif

#endif
