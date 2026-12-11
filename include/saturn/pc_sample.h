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
    /* Zoom (sat_pc_sample_zoom); offsets 32 to 63 are read by the handler. */
    uint16_t* zoom;             /* fine counts, zoom_count << (shift - zoom_shift) of them */
    volatile uint32_t zoom_count; /* blocks zoomed, 0 to SAT_PC_SAMPLE_ZOOM_BLOCKS; 0 is off */
    uint32_t zoom_shift;        /* log2 of the fine block, 1 to shift - 1 */
    uint16_t zoom_block[8];     /* the zoomed blocks' indices */
    volatile uint32_t zoom_hits; /* samples that fell in a zoomed block */
} sat_pc_sample_t;

/* Most blocks one zoom recounts. */
#define SAT_PC_SAMPLE_ZOOM_BLOCKS 8u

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

/* Zoom: from now on, a sample that falls in one of `blocks` (n of them, at most
 * SAT_PC_SAMPLE_ZOOM_BLOCKS, block indices as sat_pc_sample_top gives them) is
 * counted in a fine block of 1 << zoom_shift bytes instead, so the functions
 * that share a busy block come apart; zoom_hits counts those samples and total
 * all of them. Usual use: sample a few seconds, take sat_pc_sample_top, zoom
 * on the busiest blocks, sample again.
 *
 * While zooming the block counts stand still, so `fine` (caller-owned, at
 * least n << (shift - zoom_shift) entries) may be the sampler's own block
 * array: memory for one histogram serves both passes. `fine` is cleared; a
 * sample landing during the switch may be lost. Callable from either CPU while
 * the sampler runs. n = 0 turns the zoom off and the block counts resume (with
 * whatever `fine` left in them, if it was the block array). A sample costs up
 * to about 60 more cycles while zooming. */
sat_result_t sat_pc_sample_zoom(sat_pc_sample_t* sampler, uint16_t* fine, uint32_t capacity,
                                const uint16_t* blocks, uint32_t n, unsigned zoom_shift);

/* The `n` busiest fine blocks, busiest first: their addresses and counts.
 * Returns how many it found. */
uint32_t sat_pc_sample_zoom_top(const sat_pc_sample_t* sampler, uint32_t* address, uint16_t* hits,
                                uint32_t n);

#ifdef __cplusplus
}
#endif

#endif
