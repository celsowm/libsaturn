#ifndef SATURN_TIMELINE_H
#define SATURN_TIMELINE_H

#include <stdint.h>

/* Frame timeline: when each stage ran on each processor, on one time axis.
 * Header-only and caller-owned; it reads no hardware and publishes no cache.
 *
 * A lane has one writer at a time and its stages do not nest. Use one lane for
 * the Master, one for the Slave and one for the SCU DSP (begun before
 * sat_dsp_start, ended by the SAT_IRQ_DSP_END handler). A lane written by one
 * CPU and read by the other must be reached through the cache-through alias by
 * both, lane and spans alike.
 *
 * Time is a 16-bit free-running counter (sat_time_frc). Each lane keeps the
 * value its own counter had at the frame's time zero, so spans are relative
 * and comparable. A frame must be shorter than 65536 ticks (about 0.29 s at
 * the runtime's /128). */
typedef struct sat_timeline_span {
    uint16_t start, end, tag, reserved;
} sat_timeline_span_t;

typedef struct sat_timeline_lane {
    sat_timeline_span_t* spans;
    uint16_t capacity;
    volatile uint16_t count;
    uint16_t origin;             /* this lane's counter at time zero */
    uint16_t open_start, open_tag;
    volatile uint16_t open;
    uint16_t dropped;            /* spans that did not fit */
    uint16_t errors;             /* begin while open, or end while closed */
} sat_timeline_lane_t;

static inline void sat_timeline_init(sat_timeline_lane_t* lane,
        sat_timeline_span_t* spans, uint16_t capacity) {
    lane->spans = spans;
    lane->capacity = spans ? capacity : 0u;
    lane->count = 0u;
    lane->origin = lane->open_start = lane->open_tag = 0u;
    lane->open = 0u;
    lane->dropped = lane->errors = 0u;
}

/* Empties the lane for a new frame whose time zero reads `origin` on the
 * lane's own counter. No span may be in progress. */
static inline void sat_timeline_reset(sat_timeline_lane_t* lane, uint16_t origin) {
    lane->count = 0u;
    lane->origin = origin;
    lane->open = 0u;
    lane->dropped = lane->errors = 0u;
}

static inline void sat_timeline_begin(sat_timeline_lane_t* lane, uint16_t tag,
        uint16_t now) {
    if (lane->open) { ++lane->errors; return; }
    lane->open_tag = tag;
    lane->open_start = (uint16_t)(now - lane->origin);
    lane->open = 1u;
}

static inline void sat_timeline_end(sat_timeline_lane_t* lane, uint16_t now) {
    if (!lane->open) { ++lane->errors; return; }
    lane->open = 0u;
    if (lane->count >= lane->capacity) { ++lane->dropped; return; }
    sat_timeline_span_t* span = &lane->spans[lane->count];
    span->start = lane->open_start;
    span->end = (uint16_t)(now - lane->origin);
    span->tag = lane->open_tag;
    span->reserved = 0u;
    lane->count = (uint16_t)(lane->count + 1u);
}

/* How far another CPU's counter is ahead of this one, from one handshake: this
 * CPU reads `before`, asks, the other reads `remote`, this CPU reads `after`
 * once answered. Keep the sample with the smallest after - before; the error
 * is at most half of that. Add the result to a local origin to get the remote
 * origin. */
static inline uint16_t sat_timeline_clock_offset(uint16_t before, uint16_t remote,
        uint16_t after) {
    const uint16_t middle = (uint16_t)(before + (uint16_t)(after - before) / 2u);
    return (uint16_t)(remote - middle);
}

/* Screen column 0..width of time `t` on an axis spanning `window` ticks. */
static inline uint16_t sat_timeline_column(uint16_t t, uint16_t window, uint16_t width) {
    if (!window || t >= window) return width;
    return (uint16_t)(((uint32_t)t * width) / window);
}

/* Total ticks the lane spent in `tag`. */
static inline uint32_t sat_timeline_total(const sat_timeline_lane_t* lane, uint16_t tag) {
    uint32_t total = 0u;
    for (uint16_t i = 0u; i < lane->count; ++i) {
        if (lane->spans[i].tag == tag) {
            total += (uint16_t)(lane->spans[i].end - lane->spans[i].start);
        }
    }
    return total;
}
#endif
