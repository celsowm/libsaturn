#ifndef SATURN_MEMBENCH_H
#define SATURN_MEMBENCH_H

#include <stdint.h>

#include "saturn/core.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Memory access costs on the console itself: what a read or a write of each
 * kind of memory takes, cache misses and bus waits included, which emulators
 * do not reproduce. A program runs a few of these on real hardware and shows
 * the numbers.
 *
 * sat_membench_run makes `count` accesses (rounded up to a multiple of 8)
 * starting at `address`, stepping `stride` bytes and wrapping every `span`
 * bytes (a power of two), with this CPU's interrupts masked, and returns the
 * time in FRT ticks (sat_time_frequency_hz per second). The loop itself costs
 * a few cycles an access: compare against a run that only hits the cache.
 *
 * Reads: a cached address that misses fills a 16-byte line; a cache-through
 * address (address | 0x20000000) goes to the bus every time. Writes go
 * straight to memory (the SH-2 cache is write-through). Writes overwrite the
 * whole span: point them only at a scratch buffer.
 *
 * The FRT is 16 bits: keep a run under its wrap (about 70 ms at the usual
 * prescaler). */

typedef enum sat_membench_op {
    SAT_MEMBENCH_READ8 = 0,
    SAT_MEMBENCH_READ16 = 1,
    SAT_MEMBENCH_READ32 = 2,
    SAT_MEMBENCH_WRITE16 = 3,
    SAT_MEMBENCH_WRITE32 = 4
} sat_membench_op_t;

/* FRT ticks for the run, or 0 if an argument is out of range (a zero span or
 * stride, a span not a power of two, a stride not a multiple of the access). */
uint32_t sat_membench_run(uintptr_t address, uint32_t span, uint32_t stride, uint32_t count,
                          sat_membench_op_t op);

/* Nanoseconds per access, times 10, from a run's ticks. */
uint32_t sat_membench_ns10(uint32_t ticks, uint32_t count);

/* Load for the other CPU: reads `span` bytes from `address` a line (16 bytes)
 * apart, over and over, until *stop (read through the cache-through alias)
 * becomes nonzero. Returns the passes made. Run it on the Slave (from a
 * parallel task) to see what the Master pays while the bus is shared. */
uint32_t sat_membench_contend(uintptr_t address, uint32_t span, const volatile uint32_t* stop);

#ifdef __cplusplus
}
#endif

#endif
