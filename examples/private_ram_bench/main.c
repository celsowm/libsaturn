/* Standalone SH-2 Slave cache / private-RAM microbenchmark.
 *
 * Compares, on the Slave SH-2:
 *   A: 4 KiB cache, 2 KiB buffer in Work RAM High
 *   B: 2 KiB cache + 2 KiB on-chip RAM mode, same Work RAM High buffer
 *   C: 2 KiB cache + 2 KiB on-chip RAM mode, buffer in the on-chip 2 KiB RAM
 *
 * Each mode runs matched 16-bit/32-bit load, store and mixed read/write loops
 * plus loop-overhead controls and a 2.5 KiB instruction-footprint kernel.  The
 * suite runs once with a quiet Master, once with a Master doing Work RAM
 * stores while polling, and once more after restoring the original 4 KiB
 * cache mode.  All data checksums and guard words are verified outside timed
 * regions; corruption, an unsupported mode or a failed restore stops the run.
 *
 * Telemetry is published in g_private_ram_bench for a probe --dump-mem read
 * and shown on screen.  See harness/scripts/private_ram_bench.py.
 */
#include <stdint.h>
#include "saturn/app.h"
#include "saturn/color.h"
#include "saturn/dual_sh2.h"
#include "saturn/font.h"
#include "saturn/sh2.h"
#include "saturn/time.h"
#include "example_util.h"

#define PRB_MAGIC 0x50524231u /* 'PRB1' */
#define PRB_VERSION 1u

enum {
    PASS_QUIET = 0,
    PASS_BUSY = 1,
    PASS_RESTORE = 2,
    PASS_COUNT = 3
};
enum {
    MODE_4K_EXT = 0,
    MODE_2K_EXT = 1,
    MODE_2K_PRIV = 2,
    MODE_COUNT = 3
};
enum {
    K_OVH16 = 0,
    K_LOAD16,
    K_STORE16,
    K_MIX16,
    K_OVH32,
    K_LOAD32,
    K_STORE32,
    K_MIX32,
    K_CODE,
    KERNEL_COUNT = 9
};
enum { TRIALS = 5, REPEATS = 8 };
enum {
    DATA_OFFSET = 16,
    DATA_BYTES = 2016,
    DATA_WORDS = DATA_BYTES / 2,
    DATA_LONGS = DATA_BYTES / 4,
    BUFFER_BYTES = 2048
};
#define PRIVATE_RAM_BASE 0xC0000000u
#define CCR_PURGE 0x10u
#define CCR_4K 0x01u
#define CCR_2K_RAM 0x09u

enum { CMD_RUN = 1u, RSP_DONE = 2u };

typedef struct {
    uint32_t before[4];
    uint8_t data[DATA_BYTES];
    uint32_t after[4];
} guard_buffer_t;
_Static_assert(sizeof(guard_buffer_t) == BUFFER_BYTES, "guard buffer size");

static guard_buffer_t g_external __attribute__((aligned(16)));
static volatile uint32_t g_master_busy[16];
static volatile uint32_t g_sink;

typedef struct {
    uint32_t magic, version, frequency;
    uint32_t repeats, trials, data_bytes, passes, modes, kernels;
    uint32_t done, errors, unsupported, master_errors, responses;
    uint32_t master_busy_iters, master_quiet_iters, code_instructions;
    uint32_t ccr_original, ccr_final;
    uint32_t ccr_readback[PASS_COUNT][MODE_COUNT];
    uint32_t guard_errors[PASS_COUNT][MODE_COUNT];
    uint32_t status[PASS_COUNT][MODE_COUNT];
    uint32_t checksums[PASS_COUNT][MODE_COUNT][KERNEL_COUNT];
    uint32_t ticks[PASS_COUNT][MODE_COUNT][KERNEL_COUNT][TRIALS];
} result_t;
volatile result_t g_private_ram_bench __attribute__((section(".wram_l")));

static volatile result_t* result(void) {
    return (volatile result_t*)((uintptr_t)&g_private_ram_bench | 0x20000000u);
}

static uint16_t init_word(uint32_t i) {
    return (uint16_t)(0x1234u + i * 7u);
}
static uint32_t init_long(uint32_t i) {
    /* SH-2 is big-endian: word 2i is the high half of long i. */
    return ((uint32_t)init_word(2u * i) << 16) | init_word(2u * i + 1u);
}
static uint16_t store16_value(uint32_t i) {
    return (uint16_t)(0xA500u + i);
}
static uint32_t store32_value(uint32_t i) {
    return 0x5A000000u + i;
}
static uint16_t mix16_value(uint32_t i) {
    return (uint16_t)(init_word(i) ^ 0x5A5Au);
}
static uint32_t mix32_value(uint32_t i) {
    return init_long(i) + 0x01010101u;
}

static void init_guards(volatile uint8_t* base) {
    volatile uint32_t* g = (volatile uint32_t*)base;
    for (uint32_t i = 0; i < 4u; ++i) {
        g[i] = 0xA5A55A5Au ^ (i * 0x11111111u);
        g[DATA_LONGS + 4u + i] = 0x5A5AA5A5u ^ (i * 0x11111111u);
    }
}
static uint32_t check_guards(volatile uint8_t* base) {
    volatile uint32_t* g = (volatile uint32_t*)base;
    uint32_t bad = 0;
    for (uint32_t i = 0; i < 4u; ++i) {
        if (g[i] != (0xA5A55A5Au ^ (i * 0x11111111u))) ++bad;
        if (g[DATA_LONGS + 4u + i] != (0x5A5AA5A5u ^ (i * 0x11111111u))) ++bad;
    }
    return bad;
}
static void fill_data(volatile uint8_t* base) {
    volatile uint32_t* d = (volatile uint32_t*)(base + DATA_OFFSET);
    for (uint32_t i = 0; i < DATA_LONGS; ++i) d[i] = init_long(i);
}

static uint32_t sum_init_words(void) {
    uint32_t s = 0;
    for (uint32_t i = 0; i < DATA_WORDS; ++i) s += init_word(i);
    return s;
}
static uint32_t sum_init_longs(void) {
    uint32_t s = 0;
    for (uint32_t i = 0; i < DATA_LONGS; ++i) s += init_long(i);
    return s;
}
static uint32_t sum_store16(void) {
    uint32_t s = 0;
    for (uint32_t i = 0; i < DATA_WORDS; ++i) s += store16_value(i);
    return s;
}
static uint32_t sum_store32(void) {
    uint32_t s = 0;
    for (uint32_t i = 0; i < DATA_LONGS; ++i) s += store32_value(i);
    return s;
}
static uint32_t sum_mix16(void) {
    uint32_t s = 0;
    for (uint32_t i = 0; i < DATA_WORDS; ++i) s += mix16_value(i);
    return s;
}
static uint32_t sum_mix32(void) {
    uint32_t s = 0;
    for (uint32_t i = 0; i < DATA_LONGS; ++i) s += mix32_value(i);
    return s;
}

static uint32_t verify_store16(volatile uint8_t* base) {
    volatile uint16_t* d = (volatile uint16_t*)(base + DATA_OFFSET);
    uint32_t bad = 0;
    for (uint32_t i = 0; i < DATA_WORDS; ++i)
        if (d[i] != store16_value(i)) ++bad;
    return bad;
}
static uint32_t verify_store32(volatile uint8_t* base) {
    volatile uint32_t* d = (volatile uint32_t*)(base + DATA_OFFSET);
    uint32_t bad = 0;
    for (uint32_t i = 0; i < DATA_LONGS; ++i)
        if (d[i] != store32_value(i)) ++bad;
    return bad;
}
static uint32_t verify_mix16(volatile uint8_t* base) {
    volatile uint16_t* d = (volatile uint16_t*)(base + DATA_OFFSET);
    uint32_t bad = 0;
    for (uint32_t i = 0; i < DATA_WORDS; ++i)
        if (d[i] != mix16_value(i)) ++bad;
    return bad;
}
static uint32_t verify_mix32(volatile uint8_t* base) {
    volatile uint32_t* d = (volatile uint32_t*)(base + DATA_OFFSET);
    uint32_t bad = 0;
    for (uint32_t i = 0; i < DATA_LONGS; ++i)
        if (d[i] != mix32_value(i)) ++bad;
    return bad;
}

typedef uint32_t (*kernel_fn)(volatile uint8_t*, uint32_t);

#define ADD1(x) __asm__ volatile("add #1,%0" : "+r"(x))
static uint32_t kernel_ovh16(volatile uint8_t* data, uint32_t repeats) {
    (void)data;
    uint32_t acc = 0;
    for (uint32_t r = 0; r < repeats; ++r)
        for (uint32_t i = 0; i < DATA_WORDS; i += 16) {
            ADD1(acc); ADD1(acc); ADD1(acc); ADD1(acc);
            ADD1(acc); ADD1(acc); ADD1(acc); ADD1(acc);
            ADD1(acc); ADD1(acc); ADD1(acc); ADD1(acc);
            ADD1(acc); ADD1(acc); ADD1(acc); ADD1(acc);
        }
    return acc;
}
/* Written out: the compiler spills eight of sixteen loads to the stack, which
 * is external memory in every mode. */
#define LOAD16 "mov.w @%1+,%2\n\textu.w %2,%2\n\tadd %2,%0\n\t"
#define LOAD16X4 LOAD16 LOAD16 LOAD16 LOAD16
static uint32_t kernel_load16(volatile uint8_t* data, uint32_t repeats) {
    uint32_t acc = 0;
    for (uint32_t r = 0; r < repeats; ++r) {
        const volatile uint16_t* p = (const volatile uint16_t*)data;
        for (uint32_t i = 0; i < DATA_WORDS; i += 16) {
            uint32_t v;
            __asm__ volatile(LOAD16X4 LOAD16X4 LOAD16X4 LOAD16X4
                             : "+r"(acc), "+r"(p), "=&r"(v) : : "memory");
        }
    }
    return acc;
}
static uint32_t kernel_store16(volatile uint8_t* data, uint32_t repeats) {
    volatile uint16_t* p = (volatile uint16_t*)data;
    uint32_t acc = 0;
    for (uint32_t r = 0; r < repeats; ++r)
        for (uint32_t i = 0; i < DATA_WORDS; i += 16) {
            uint16_t v;
            v = store16_value(i + 0); p[i + 0] = v; acc += v;
            v = store16_value(i + 1); p[i + 1] = v; acc += v;
            v = store16_value(i + 2); p[i + 2] = v; acc += v;
            v = store16_value(i + 3); p[i + 3] = v; acc += v;
            v = store16_value(i + 4); p[i + 4] = v; acc += v;
            v = store16_value(i + 5); p[i + 5] = v; acc += v;
            v = store16_value(i + 6); p[i + 6] = v; acc += v;
            v = store16_value(i + 7); p[i + 7] = v; acc += v;
            v = store16_value(i + 8); p[i + 8] = v; acc += v;
            v = store16_value(i + 9); p[i + 9] = v; acc += v;
            v = store16_value(i + 10); p[i + 10] = v; acc += v;
            v = store16_value(i + 11); p[i + 11] = v; acc += v;
            v = store16_value(i + 12); p[i + 12] = v; acc += v;
            v = store16_value(i + 13); p[i + 13] = v; acc += v;
            v = store16_value(i + 14); p[i + 14] = v; acc += v;
            v = store16_value(i + 15); p[i + 15] = v; acc += v;
        }
    return acc;
}
static uint32_t kernel_mix16(volatile uint8_t* data, uint32_t repeats) {
    volatile uint16_t* p = (volatile uint16_t*)data;
    uint32_t acc = 0;
    for (uint32_t r = 0; r < repeats; ++r)
        for (uint32_t i = 0; i < DATA_WORDS; i += 16) {
            acc += p[i + 0]; p[i + 0] = mix16_value(i + 0);
            acc += p[i + 1]; p[i + 1] = mix16_value(i + 1);
            acc += p[i + 2]; p[i + 2] = mix16_value(i + 2);
            acc += p[i + 3]; p[i + 3] = mix16_value(i + 3);
            acc += p[i + 4]; p[i + 4] = mix16_value(i + 4);
            acc += p[i + 5]; p[i + 5] = mix16_value(i + 5);
            acc += p[i + 6]; p[i + 6] = mix16_value(i + 6);
            acc += p[i + 7]; p[i + 7] = mix16_value(i + 7);
            acc += p[i + 8]; p[i + 8] = mix16_value(i + 8);
            acc += p[i + 9]; p[i + 9] = mix16_value(i + 9);
            acc += p[i + 10]; p[i + 10] = mix16_value(i + 10);
            acc += p[i + 11]; p[i + 11] = mix16_value(i + 11);
            acc += p[i + 12]; p[i + 12] = mix16_value(i + 12);
            acc += p[i + 13]; p[i + 13] = mix16_value(i + 13);
            acc += p[i + 14]; p[i + 14] = mix16_value(i + 14);
            acc += p[i + 15]; p[i + 15] = mix16_value(i + 15);
        }
    return acc;
}
static uint32_t kernel_ovh32(volatile uint8_t* data, uint32_t repeats) {
    (void)data;
    uint32_t acc = 0;
    for (uint32_t r = 0; r < repeats; ++r)
        for (uint32_t i = 0; i < DATA_LONGS; i += 8) {
            ADD1(acc); ADD1(acc); ADD1(acc); ADD1(acc);
            ADD1(acc); ADD1(acc); ADD1(acc); ADD1(acc);
        }
    return acc;
}
static uint32_t kernel_load32(volatile uint8_t* data, uint32_t repeats) {
    volatile uint32_t* p = (volatile uint32_t*)data;
    uint32_t acc = 0;
    for (uint32_t r = 0; r < repeats; ++r)
        for (uint32_t i = 0; i < DATA_LONGS; i += 8) {
            acc += p[i + 0]; acc += p[i + 1]; acc += p[i + 2]; acc += p[i + 3];
            acc += p[i + 4]; acc += p[i + 5]; acc += p[i + 6]; acc += p[i + 7];
        }
    return acc;
}
static uint32_t kernel_store32(volatile uint8_t* data, uint32_t repeats) {
    volatile uint32_t* p = (volatile uint32_t*)data;
    uint32_t acc = 0;
    for (uint32_t r = 0; r < repeats; ++r)
        for (uint32_t i = 0; i < DATA_LONGS; i += 8) {
            uint32_t v;
            v = store32_value(i + 0); p[i + 0] = v; acc += v;
            v = store32_value(i + 1); p[i + 1] = v; acc += v;
            v = store32_value(i + 2); p[i + 2] = v; acc += v;
            v = store32_value(i + 3); p[i + 3] = v; acc += v;
            v = store32_value(i + 4); p[i + 4] = v; acc += v;
            v = store32_value(i + 5); p[i + 5] = v; acc += v;
            v = store32_value(i + 6); p[i + 6] = v; acc += v;
            v = store32_value(i + 7); p[i + 7] = v; acc += v;
        }
    return acc;
}
static uint32_t kernel_mix32(volatile uint8_t* data, uint32_t repeats) {
    volatile uint32_t* p = (volatile uint32_t*)data;
    uint32_t acc = 0;
    for (uint32_t r = 0; r < repeats; ++r)
        for (uint32_t i = 0; i < DATA_LONGS; i += 8) {
            acc += p[i + 0]; p[i + 0] = mix32_value(i + 0);
            acc += p[i + 1]; p[i + 1] = mix32_value(i + 1);
            acc += p[i + 2]; p[i + 2] = mix32_value(i + 2);
            acc += p[i + 3]; p[i + 3] = mix32_value(i + 3);
            acc += p[i + 4]; p[i + 4] = mix32_value(i + 4);
            acc += p[i + 5]; p[i + 5] = mix32_value(i + 5);
            acc += p[i + 6]; p[i + 6] = mix32_value(i + 6);
            acc += p[i + 7]; p[i + 7] = mix32_value(i + 7);
        }
    return acc;
}
/* 1,280 instructions = 2,560 bytes: larger than the 2 KiB cache mode and
 * smaller than the 4 KiB mode, so it exposes the reduced-cache penalty. */
static uint32_t kernel_code(volatile uint8_t* data, uint32_t repeats) {
    (void)data;
    uint32_t acc = 0;
    for (uint32_t r = 0; r < repeats; ++r)
        __asm__ volatile(".rept 1280\n\tadd #1,%0\n\t.endr" : "+r"(acc));
    return acc;
}

static kernel_fn const g_kernels[KERNEL_COUNT] = {
    kernel_ovh16, kernel_load16, kernel_store16, kernel_mix16,
    kernel_ovh32, kernel_load32, kernel_store32, kernel_mix32,
    kernel_code
};

static uint32_t expected_checksum(uint32_t kernel) {
    switch (kernel) {
    case K_OVH16: return (uint32_t)REPEATS * DATA_WORDS;
    case K_LOAD16: return (uint32_t)REPEATS * sum_init_words();
    case K_STORE16: return (uint32_t)REPEATS * sum_store16();
    case K_MIX16: return sum_init_words() + (uint32_t)(REPEATS - 1) * sum_mix16();
    case K_OVH32: return (uint32_t)REPEATS * DATA_LONGS;
    case K_LOAD32: return (uint32_t)REPEATS * sum_init_longs();
    case K_STORE32: return (uint32_t)REPEATS * sum_store32();
    case K_MIX32: return sum_init_longs() + (uint32_t)(REPEATS - 1) * sum_mix32();
    case K_CODE: return (uint32_t)REPEATS * 1280u;
    default: return 0;
    }
}
static uint32_t verify_final(uint32_t kernel, volatile uint8_t* base) {
    switch (kernel) {
    case K_STORE16: return verify_store16(base);
    case K_MIX16: return verify_mix16(base);
    case K_STORE32: return verify_store32(base);
    case K_MIX32: return verify_mix32(base);
    default: return 0;
    }
}

static void run_case(uint32_t pass, uint32_t mode, uint32_t kernel, volatile uint8_t* base) {
    volatile result_t* const out = result();
    volatile uint8_t* const data = base + DATA_OFFSET;
    const kernel_fn fn = g_kernels[kernel];
    const uint32_t expected = expected_checksum(kernel);
    const int uses_data = kernel != K_OVH16 && kernel != K_OVH32 && kernel != K_CODE;
    uint32_t guard_bad = 0, bad = 0;

    init_guards(base);
    if (uses_data) fill_data(base);
    guard_bad = check_guards(base);
    if (guard_bad) { bad = guard_bad; goto fail; }

    /* Warm the code (and data where used) once outside the timed trials. */
    g_sink = fn(data, 1u);

    for (uint32_t t = 0; t < TRIALS; ++t) {
        init_guards(base);
        if (uses_data) fill_data(base);
        guard_bad = check_guards(base);
        if (guard_bad) { bad = guard_bad; break; }
        const uint16_t start = sat_time_frc();
        const uint32_t sum = fn(data, REPEATS);
        const uint16_t elapsed = (uint16_t)(sat_time_frc() - start);
        g_sink = sum;
        out->ticks[pass][mode][kernel][t] = elapsed;
        out->checksums[pass][mode][kernel] = sum;
        guard_bad = check_guards(base);
        if (guard_bad) { bad = guard_bad; break; }
        if (sum != expected) { ++bad; break; }
        const uint32_t data_bad = verify_final(kernel, base);
        if (data_bad) { bad += data_bad; break; }
    }
    if (bad) {
fail:
        out->guard_errors[pass][mode] += guard_bad;
        out->status[pass][mode] |= (1u << kernel);
        ++out->errors;
    }
}

static void run_mode(uint32_t pass, uint32_t mode, volatile uint8_t* base) {
    volatile result_t* const out = result();
    for (uint32_t k = 0; k < KERNEL_COUNT; ++k) {
        run_case(pass, mode, k, base);
        if (out->errors || out->unsupported) break;
    }
}

/* Write CCR from the cache-through alias, as the SH7604 manual requires. */
static void __attribute__((noinline)) ccr_write(uint8_t value) {
    volatile uint8_t* const ccr = (volatile uint8_t*)0xFFFFFE92u;
    *ccr = CCR_PURGE;
    *ccr = value;
    __asm__ volatile("" ::: "memory");
}
static void set_cache_mode(uint8_t mode) {
    void (*const fn)(uint8_t) =
        (void (*)(uint8_t))((uintptr_t)&ccr_write | 0x20000000u);
    fn(mode);
}
static uint32_t current_ccr(void) {
    return (uint32_t)sat_sh2_cache_control();
}

static void restore_original(uint32_t pass) {
    volatile result_t* const out = result();
    set_cache_mode(CCR_4K);
    const uint32_t ccr = current_ccr();
    out->ccr_final = ccr;
    if ((ccr & 0x0Fu) != CCR_4K) {
        ++out->errors;
        out->status[pass][0] |= 0x80000000u;
    }
}

static void run_pass(uint32_t pass) {
    volatile result_t* const out = result();
    if (pass >= PASS_COUNT) { ++out->errors; return; }
    if (pass == PASS_RESTORE && (current_ccr() & 0x0Fu) != CCR_4K) ++out->errors;

    set_cache_mode(CCR_4K);
    uint32_t ccr = current_ccr();
    out->ccr_readback[pass][MODE_4K_EXT] = ccr;
    if ((ccr & 0x0Fu) != CCR_4K) { out->unsupported = 1; restore_original(pass); return; }
    run_mode(pass, MODE_4K_EXT, (volatile uint8_t*)&g_external);
    if (out->errors || out->unsupported) { restore_original(pass); return; }

    set_cache_mode(CCR_2K_RAM);
    ccr = current_ccr();
    out->ccr_readback[pass][MODE_2K_EXT] = ccr;
    if ((ccr & 0x0Fu) != CCR_2K_RAM) { out->unsupported = 1; restore_original(pass); return; }
    run_mode(pass, MODE_2K_EXT, (volatile uint8_t*)&g_external);
    if (out->errors || out->unsupported) { restore_original(pass); return; }

    out->ccr_readback[pass][MODE_2K_PRIV] = current_ccr();
    init_guards((volatile uint8_t*)PRIVATE_RAM_BASE);
    if (check_guards((volatile uint8_t*)PRIVATE_RAM_BASE)) {
        out->guard_errors[pass][MODE_2K_PRIV] += 1u;
        out->unsupported = 1;
        restore_original(pass);
        return;
    }
    run_mode(pass, MODE_2K_PRIV, (volatile uint8_t*)PRIVATE_RAM_BASE);
    restore_original(pass);
}

static void slave_program(void* context) {
    (void)context;
    volatile result_t* const out = result();
    out->ccr_original = current_ccr();
    for (;;) {
        sat_dual_sh2_slave_heartbeat();
        if (sat_dual_sh2_slave_stop_requested()) break;
        sat_dual_sh2_message_t request = {0};
        if (sat_dual_sh2_slave_receive(&request) != SAT_OK) continue;
        if (request.command == CMD_RUN) {
            run_pass(request.argument0);
            const uint32_t status =
                (out->errors & 0xFFFFu) | ((out->unsupported & 0xFFFFu) << 16);
            while (sat_dual_sh2_slave_send(RSP_DONE, request.argument0, status) == SAT_ERR_BUSY) {
                sat_dual_sh2_slave_heartbeat();
                if (sat_dual_sh2_slave_stop_requested()) return;
            }
            (void)sat_dual_sh2_slave_signal_master();
        }
    }
}

static uint32_t master_wait(uint32_t busy, sat_dual_sh2_message_t* response) {
    volatile result_t* const out = result();
    uint32_t n = 0;
    for (;;) {
        if (busy) {
            for (uint32_t i = 0; i < 16u; ++i) g_master_busy[i] = n + i;
        } else {
            for (uint32_t i = 0; i < 64u; ++i) __asm__ volatile("nop");
        }
        ++n;
        if ((n & (busy ? 15u : 1u)) == 0u) {
            if (sat_dual_sh2_receive(response) == SAT_OK) {
                if (busy) out->master_busy_iters += n;
                else out->master_quiet_iters += n;
                return 1u;
            }
            if (n >= (busy ? 8000000u : 1000000u)) return 0u;
        }
    }
}

static uint32_t median5(const volatile uint32_t* values) {
    uint32_t sorted[5];
    for (uint32_t i = 0; i < 5u; ++i) {
        uint32_t v = values[i], p = i;
        while (p && sorted[p - 1u] > v) { sorted[p] = sorted[p - 1u]; --p; }
        sorted[p] = v;
    }
    return sorted[2];
}

int main(void) {
    sat_example_must(sat_app_init_default());

    volatile result_t* const out = result();
    __builtin_memset((void*)out, 0, sizeof(result_t));
    out->magic = PRB_MAGIC;
    out->version = PRB_VERSION;
    out->frequency = sat_time_frequency_hz();
    out->repeats = REPEATS;
    out->trials = TRIALS;
    out->data_bytes = DATA_BYTES;
    out->passes = PASS_COUNT;
    out->modes = MODE_COUNT;
    out->kernels = KERNEL_COUNT;
    out->code_instructions = 1280u;

    sat_example_must(sat_dual_sh2_configure_slave(slave_program, 0));
    sat_example_must(sat_dual_sh2_start(60000u));

    for (uint32_t pass = 0; pass < PASS_COUNT; ++pass) {
        const sat_result_t sent = sat_dual_sh2_send(CMD_RUN, pass, 0);
        if (sent != SAT_OK) { ++out->master_errors; break; }
        sat_dual_sh2_message_t response = {0};
        if (!master_wait(pass == PASS_BUSY, &response)) {
            ++out->master_errors;
            break;
        }
        if (response.command != RSP_DONE || response.argument0 != pass) {
            ++out->master_errors;
            break;
        }
        ++out->responses;
        if (response.argument1 != 0) break;
    }
    out->done = 1u;
    (void)sat_dual_sh2_stop(60000u);

    sat_ascii_font_t font;
    sat_example_must(sat_ascii_font_init_8x8_indexed8(
        &font, SAT_COLOR_WHITE, SAT_COLOR_BLACK, 7u));
    sat_pad_state_t pad = {0};
    for (;;) {
        sat_example_must(sat_app_frame_begin(SAT_COLOR_BLACK, SAT_COLOR_BLACK, &pad));
        sat_example_must(sat_ascii_font_draw_text_screen_indexed8(
            &font, "PRIVATE RAM BENCH", 8, 8, 8, 0, 0));
        sat_example_must(sat_ascii_font_draw_label_u32(
            &font, "ERRORS ", out->errors, 8, 28, 8, 0, 0));
        sat_example_must(sat_ascii_font_draw_label_u32(
            &font, "UNSUPPORTED ", out->unsupported, 120, 28, 8, 0, 0));
        sat_example_must(sat_ascii_font_draw_label_u32(
            &font, "CCR ORIG ", out->ccr_original, 8, 44, 8, 0, 0));
        sat_example_must(sat_ascii_font_draw_label_u32(
            &font, "CCR FINAL ", out->ccr_final, 120, 44, 8, 0, 0));
        sat_example_must(sat_ascii_font_draw_text_screen_indexed8(
            &font, "KERNEL   A    B    C", 8, 60, 8, 0, 0));
        static const uint32_t show[7] = {
            K_LOAD16, K_STORE16, K_MIX16, K_LOAD32, K_STORE32, K_MIX32, K_CODE};
        static const char* const show_names[7] = {
            "LOAD16", "STORE16", "MIX16", "LOAD32", "STORE32", "MIX32", "CODE"};
        for (uint32_t r = 0; r < 7u; ++r) {
            const uint32_t k = show[r];
            const int y = 76 + (int)r * 14;
            sat_example_must(sat_ascii_font_draw_text_screen_indexed8(
                &font, show_names[r], 8, y, 8, 0, 0));
            sat_example_must(sat_ascii_font_draw_label_u32(
                &font, "A", median5(out->ticks[PASS_QUIET][MODE_4K_EXT][k]), 80, y, 8, 0, 0));
            sat_example_must(sat_ascii_font_draw_label_u32(
                &font, "B", median5(out->ticks[PASS_QUIET][MODE_2K_EXT][k]), 144, y, 8, 0, 0));
            sat_example_must(sat_ascii_font_draw_label_u32(
                &font, "C", median5(out->ticks[PASS_QUIET][MODE_2K_PRIV][k]), 208, y, 8, 0, 0));
        }
        sat_example_must(sat_ascii_font_draw_text_screen_indexed8(
            &font, "FRT TICKS: A=4K B=2KEXT C=2KRAM", 8, 184, 8, 0, 0));
        sat_example_must(sat_app_frame_end());
        if (pad.pressed & SAT_PAD_START) break;
    }
    return 0;
}
