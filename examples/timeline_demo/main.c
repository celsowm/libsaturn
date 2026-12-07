/* Frame timeline (saturn/timeline.h): the Master, the Slave and the SCU DSP
 * work at the same time, and the screen shows when each ran, over one field.
 * Left/right change the Slave's load. g_timeline_demo holds the same figures. */
#include <stdint.h>

#include "saturn/saturn.h"
#include "saturn/dual_sh2.h"
#include "saturn/irq.h"
#include "saturn/scu_dsp.h"
#include "saturn/time.h"
#include "saturn/timeline.h"
#include "example_util.h"

#define DEMO_MAGIC SAT_FOURCC('T', 'M', 'L', '1')
#define UNCACHED(type, p) ((type*)((uintptr_t)(p) | 0x20000000u))

enum { CMD_SYNC = 1u, CMD_WORK = 2u, CMD_DONE = 3u };
enum { TAG_WORK = 0, TAG_WAIT = 1, TAG_COUNT };
enum {
    SPANS = 32, SYNC_ROUNDS = 16, DSP_RUNS = 6, MASTER_VERTICES = 192,
    SLAVE_STEP = 256, SLAVE_MAX = 4096, TIMEOUT = 60000,
    BAR_X = 64, BAR_W = 240,
};

typedef struct timeline_demo_results {
    uint32_t magic, frames, failures;
    uint32_t sync_window;   /* round trip of the best clock sample, in ticks */
    uint32_t slave_offset;  /* Slave FRT minus Master FRT */
    uint32_t field_ticks;
    uint32_t spans[3];      /* Master, Slave, DSP in the last frame */
    uint32_t work_ticks[3];
    uint32_t wait_ticks;    /* Master waiting */
    uint32_t errors, dropped;
} timeline_demo_results_t;
volatile timeline_demo_results_t g_timeline_demo;

static struct { volatile uint32_t request, reply; volatile uint16_t remote; } g_sync;
static sat_timeline_lane_t g_master, g_slave, g_dsp;
static sat_timeline_span_t g_master_spans[SPANS], g_slave_spans[SPANS], g_dsp_spans[SPANS];
static int32_t g_vectors[3 * SLAVE_MAX];
static int32_t g_dsp_out[3 * SAT_DSP_TRANSFORM_MAX_VERTICES] __attribute__((aligned(16)));
static const int32_t g_matrix[9] = {84934, 0, 49152, 1000, 98304, -2000, -49152, 0, 84934};
static volatile int32_t g_sink[2];

/* A stand-in workload: 3x3 transforms on the SH-2. */
static int32_t transform(const int32_t* in, uint32_t count) {
    int32_t sum = 0;
    for (uint32_t v = 0u; v < count; ++v, in += 3) {
        for (uint32_t r = 0u; r < 3u; ++r) {
            sum += (int32_t)(((int64_t)g_matrix[3u * r] * in[0] +
                              (int64_t)g_matrix[3u * r + 1u] * in[1] +
                              (int64_t)g_matrix[3u * r + 2u] * in[2]) >> 16);
        }
    }
    return sum;
}

static void slave_program(void* context) {
    sat_timeline_lane_t* lane = UNCACHED(sat_timeline_lane_t, &g_slave);
    volatile uint32_t* request = UNCACHED(volatile uint32_t, &g_sync.request);
    volatile uint32_t* reply = UNCACHED(volatile uint32_t, &g_sync.reply);
    volatile uint16_t* remote = UNCACHED(volatile uint16_t, &g_sync.remote);
    (void)context;
    while (sat_dual_sh2_slave_stop_requested() == 0u) {
        sat_dual_sh2_message_t m = {0};
        sat_dual_sh2_slave_heartbeat();
        if (sat_dual_sh2_slave_receive(&m) != SAT_OK) continue;
        if (m.command == CMD_SYNC) {
            for (uint32_t i = 1u; i <= SYNC_ROUNDS; ++i) {
                while (*request != i) {
                    if (sat_dual_sh2_slave_stop_requested() != 0u) return;
                }
                *remote = sat_time_frc();
                *reply = i;
            }
        } else if (m.command == CMD_WORK) {
            sat_timeline_begin(lane, TAG_WORK, sat_time_frc());
            g_sink[1] = transform(g_vectors, m.argument0);
            sat_timeline_end(lane, sat_time_frc());
        }
        while (sat_dual_sh2_slave_send(CMD_DONE, m.command, 0u) == SAT_ERR_BUSY) {
            if (sat_dual_sh2_slave_stop_requested() != 0u) return;
        }
        (void)sat_dual_sh2_slave_signal_master();
    }
}

static int slave_done(void) {
    sat_dual_sh2_message_t m = {0};
    return sat_dual_sh2_wait_response(&m, TIMEOUT) == SAT_OK && m.command == CMD_DONE;
}

/* Measures how far the Slave's counter is from the Master's. */
static int calibrate(uint16_t* offset) {
    volatile uint32_t* request = UNCACHED(volatile uint32_t, &g_sync.request);
    volatile uint32_t* reply = UNCACHED(volatile uint32_t, &g_sync.reply);
    volatile uint16_t* remote = UNCACHED(volatile uint16_t, &g_sync.remote);
    uint16_t best = 0xFFFFu;
    *request = 0u;
    *reply = 0u;
    if (sat_dual_sh2_send(CMD_SYNC, 0u, 0u) != SAT_OK) return 0;
    for (uint32_t i = 1u; i <= SYNC_ROUNDS; ++i) {
        const uint16_t before = sat_time_frc();
        *request = i;
        while (*reply != i) {
            if ((uint16_t)(sat_time_frc() - before) > 2000u) return 0;
        }
        const uint16_t after = sat_time_frc();
        if ((uint16_t)(after - before) < best) {
            best = (uint16_t)(after - before);
            *offset = sat_timeline_clock_offset(before, *remote, after);
        }
    }
    g_timeline_demo.sync_window = best;
    return slave_done();
}

static void dsp_ended(void* user) {
    sat_timeline_end((sat_timeline_lane_t*)user, sat_time_frc());
}

/* One frame of work on the three processors, recorded from time zero. */
static void run_frame(uint16_t offset, uint32_t slave_vertices) {
    sat_timeline_lane_t* slave = UNCACHED(sat_timeline_lane_t, &g_slave);
    const uint16_t zero = sat_time_frc();
    sat_timeline_reset(&g_master, zero);
    sat_timeline_reset(&g_dsp, zero);
    sat_timeline_reset(slave, (uint16_t)(zero + offset));   /* the Slave is idle here */
    const int sent = sat_dual_sh2_send(CMD_WORK, slave_vertices, 0u) == SAT_OK;
    if (!sent) ++g_timeline_demo.failures;

    for (uint32_t run = 0u; run < DSP_RUNS; ++run) {
        sat_timeline_begin(&g_dsp, TAG_WORK, sat_time_frc());
        if (sat_dsp_transform_begin_dma(g_vectors, g_dsp_out,
                                        SAT_DSP_TRANSFORM_MAX_VERTICES) != SAT_OK) {
            ++g_timeline_demo.failures;
            sat_timeline_end(&g_dsp, sat_time_frc());
            break;
        }
        sat_timeline_begin(&g_master, TAG_WORK, sat_time_frc());
        g_sink[0] = transform(g_vectors, MASTER_VERTICES);
        sat_timeline_end(&g_master, sat_time_frc());
        sat_timeline_begin(&g_master, TAG_WAIT, sat_time_frc());
        if (sat_dsp_transform_end_dma(TIMEOUT) != SAT_OK) ++g_timeline_demo.failures;
        /* The end interrupt closes the DSP's span; it may arrive just after. */
        const uint16_t from = sat_time_frc();
        while (g_dsp.open && (uint16_t)(sat_time_frc() - from) < 2000u) {}
        sat_timeline_end(&g_master, sat_time_frc());
        if (g_dsp.open) {
            ++g_timeline_demo.failures;
            g_dsp.open = 0u;
        }
    }
    sat_timeline_begin(&g_master, TAG_WAIT, sat_time_frc());
    if (sent && !slave_done()) ++g_timeline_demo.failures;
    sat_timeline_end(&g_master, sat_time_frc());
}

static void draw_lane(const sat_timeline_lane_t* lane, int y, uint16_t window) {
    sat_example_must(sat_draw_rect_screen(BAR_X, y, BAR_W, 12u, SAT_RGB555(4, 4, 6)));
    for (uint16_t i = 0u; i < lane->count; ++i) {
        const sat_timeline_span_t span = lane->spans[i];
        const uint16_t x0 = sat_timeline_column(span.start, window, BAR_W);
        uint16_t x1 = sat_timeline_column(span.end, window, BAR_W);
        if (x1 <= x0) x1 = (uint16_t)(x0 + 1u);
        if (x0 >= BAR_W) continue;
        sat_example_must(sat_draw_rect_screen(BAR_X + x0, y, (uint16_t)(x1 - x0), 12u,
            span.tag == TAG_WAIT ? SAT_RGB555(24, 6, 6) : SAT_RGB555(6, 24, 8)));
    }
}

int main(void) {
    sat_ascii_font_t font;
    sat_hud_t hud;
    uint16_t offset = 0u;
    uint32_t slave_vertices = 2048u;

    sat_example_must(sat_app_init_default());
    sat_example_must(sat_ascii_font_init_8x8_indexed8(&font, SAT_COLOR_WHITE, SAT_COLOR_BLACK, 7u));
    sat_example_must(sat_hud_init(&hud, &font, 0u, 8u));
    for (uint32_t i = 0u; i < 3u * SLAVE_MAX; ++i) {
        g_vectors[i] = (int32_t)((i * 2654435761u) >> 23u) - 256;
    }

    sat_timeline_init(&g_master, g_master_spans, SPANS);
    sat_timeline_init(&g_dsp, g_dsp_spans, SPANS);
    sat_timeline_init(UNCACHED(sat_timeline_lane_t, &g_slave),
                      UNCACHED(sat_timeline_span_t, g_slave_spans), SPANS);

    sat_example_must(sat_dual_sh2_configure_slave(slave_program, 0));
    sat_example_must(sat_dual_sh2_start(TIMEOUT));
    sat_example_must(sat_dsp_transform_set_matrix(g_matrix));
    sat_example_must(sat_irq_set_handler(SAT_IRQ_DSP_END, dsp_ended, &g_dsp));
    if (!calibrate(&offset)) sat_example_must(SAT_ERR_TIMEOUT);

    const uint16_t window = (uint16_t)(sat_time_frequency_hz() / sat_video_refresh_hz());
    g_timeline_demo.magic = DEMO_MAGIC;
    g_timeline_demo.slave_offset = offset;
    g_timeline_demo.field_ticks = window;

    for (;;) {
        sat_pad_state_t pad = {0};
        sat_example_must(sat_app_frame_begin(SAT_COLOR_BLACK, SAT_COLOR_BLACK, &pad));
        if ((pad.pressed & SAT_PAD_RIGHT) != 0u && slave_vertices < SLAVE_MAX) slave_vertices += SLAVE_STEP;
        if ((pad.pressed & SAT_PAD_LEFT) != 0u && slave_vertices > SLAVE_STEP) slave_vertices -= SLAVE_STEP;

        run_frame(offset, slave_vertices);

        const sat_timeline_lane_t* lanes[3] = {
            &g_master, UNCACHED(sat_timeline_lane_t, &g_slave), &g_dsp};
        static const char* const names[3] = {"MASTER", "SLAVE", "DSP"};
        uint32_t errors = 0u, dropped = 0u;
        sat_example_must(sat_hud_text(&hud, "FRAME TIMELINE - ONE FIELD", 8, 8));
        for (uint32_t i = 0u; i < 3u; ++i) {
            const int y = 40 + 24 * (int)i;
            sat_example_must(sat_hud_text(&hud, names[i], 8, y + 2));
            draw_lane(lanes[i], y, window);
            g_timeline_demo.spans[i] = lanes[i]->count;
            g_timeline_demo.work_ticks[i] = sat_timeline_total(lanes[i], TAG_WORK);
            errors += lanes[i]->errors;
            dropped += lanes[i]->dropped;
        }
        g_timeline_demo.wait_ticks = sat_timeline_total(&g_master, TAG_WAIT);
        g_timeline_demo.errors = errors;
        g_timeline_demo.dropped = dropped;
        ++g_timeline_demo.frames;

        sat_example_must(sat_hud_text(&hud, "GREEN WORK   RED WAIT", 8, 112));
        sat_example_must(sat_hud_value(&hud, "FIELD TICKS  ", window, 8, 128));
        sat_example_must(sat_hud_value(&hud, "MASTER WORK  ", g_timeline_demo.work_ticks[0], 8, 140));
        sat_example_must(sat_hud_value(&hud, "MASTER WAIT  ", g_timeline_demo.wait_ticks, 8, 152));
        sat_example_must(sat_hud_value(&hud, "SLAVE WORK   ", g_timeline_demo.work_ticks[1], 8, 164));
        sat_example_must(sat_hud_value(&hud, "DSP BUSY     ", g_timeline_demo.work_ticks[2], 8, 176));
        sat_example_must(sat_hud_value(&hud, "SLAVE LOAD   ", slave_vertices, 8, 188));
        sat_example_must(sat_hud_value(&hud, "SYNC TRIP    ", g_timeline_demo.sync_window, 8, 200));
        sat_example_must(sat_hud_value(&hud, "FAILURES     ",
            g_timeline_demo.failures + errors + dropped, 8, 212));
        sat_example_must(sat_app_frame_end());
    }
}
