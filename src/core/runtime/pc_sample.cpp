#include "saturn/pc_sample.h"

#include <stddef.h>

#include "src/core/startup/memory_layout.hpp"
#include "src/hal/sh2/cpu.hpp"
#include "src/hal/sh2/interrupt.hpp"

/* Each CPU's sampler, through the cache-through alias: the handlers
 * (pc_sample_isr_sh2.s) read it from there. Only the owning CPU writes its
 * entry. */
extern "C" {
sat_pc_sample_t* volatile sat_pc_sample_state[2];
void sat_pc_sample_isr_master(void);
void sat_pc_sample_isr_slave(void);
}

namespace {

using namespace saturn;

/* The watchdog timer in interval mode (SH7604 manual, section 12). Its
 * registers are written by word with a key in the upper byte and read by byte.
 * The FRT is not used: its OCR shares the TEMP latch that reading FRC goes
 * through, so rearming it from an interrupt corrupts the program's clock. */
#define WDT_WRITE (*reinterpret_cast<volatile uint16_t*>(0xFFFFFE80u))
#define WDT_WTCSR (*reinterpret_cast<volatile uint8_t*>(0xFFFFFE80u))
/* On the 8-bit peripheral bus a word read returns one byte twice, so each
 * field is reached with a byte access. */
#define SH2_IPRA_LOW (*reinterpret_cast<volatile uint8_t*>(0xFFFFFEE3u))   /* WDT 7-4 */
#define SH2_VCRWDT_WITV (*reinterpret_cast<volatile uint8_t*>(0xFFFFFEE4u))   /* WITV 6-0 */

constexpr uint16_t kWtcsrKey = 0xA500u, kWtcntKey = 0x5A00u;
constexpr uint8_t kWtcsrWatchdog = 0x40u, kWtcsrTme = 0x20u;
constexpr uint8_t kWtcsrReserved = 0x18u;   /* read as 1, written as 1 */
constexpr uint8_t kWtcsrPhi64 = 0x01u;      /* CKS: one count every 64 CPU clocks */
constexpr uint8_t kIpraWdt = 0xF0u;
constexpr uint8_t kVectorMask = 0x7Fu;
/* The interval-timer vector when the BIOS left none: clear of the SCU's
 * (0x40-0x5F) and of the on-chip modules' usual vectors. */
constexpr uint8_t kDefaultVector = 0x6Cu;
constexpr uint16_t kMinimumPeriod = 16u, kMaximumPeriod = 256u;

struct Saved {
    bool active;
    uint8_t wtcsr, ipra, witv, vector;
    hal::sh2::interrupt::Handler handler;
    uint32_t status;
};
Saved g_saved[2];   /* each CPU's own, cached */

unsigned this_cpu() {
    return hal::sh2::read_vector_base() == core::startup::kSlaveVectorBase ? 1u : 0u;
}

template <typename T> T* through(T* p) {
    return reinterpret_cast<T*>(reinterpret_cast<uintptr_t>(p) | core::startup::kCacheThroughBit);
}

/* Stops the timer and clears its flag (read, then write 0). */
void stop_timer() {
    (void)WDT_WTCSR;
    WDT_WRITE = static_cast<uint16_t>(kWtcsrKey | kWtcsrReserved);
}

}  // namespace

extern "C" sat_result_t sat_pc_sample_start(sat_pc_sample_t* sampler, uint16_t* blocks, uint32_t count,
                                            uint32_t base, unsigned shift, uint16_t period) {
    if (sampler == nullptr || blocks == nullptr || count == 0u || shift < 1u || shift > 15u ||
        period < kMinimumPeriod || period > kMaximumPeriod || count > 0x10000u ||
        count > (0xFFFFFFFFu >> shift)) {
        return SAT_ERR_INVALID_ARG;
    }
    const unsigned cpu = this_cpu();
    Saved& saved = g_saved[cpu];
    if (saved.active) return SAT_ERR_BUSY;
    const uint8_t wtcsr = WDT_WTCSR;
    /* A running watchdog belongs to someone else. */
    if ((wtcsr & (kWtcsrTme | kWtcsrWatchdog)) == (kWtcsrTme | kWtcsrWatchdog)) return SAT_ERR_BUSY;

    const uint32_t status = hal::sh2::save_and_mask_interrupts();
    saved.wtcsr = wtcsr;
    stop_timer();   /* the clock select changes only while stopped */

    sat_pc_sample_t* const s = through(sampler);
    s->blocks = through(blocks);
    s->base = base;
    s->limit = count << shift;
    s->shift = shift;
    s->count = count;
    s->zoom_count = 0u;   /* no zoom until sat_pc_sample_zoom */
    s->zoom = nullptr;
    s->period = period;
    s->reload = static_cast<uint16_t>(kWtcntKey | ((kMaximumPeriod - period) & 0xFFu));
    sat_pc_sample_clear(sampler);
    sat_pc_sample_state[cpu] = s;
    *through(&sat_pc_sample_state[cpu]) = s;

    saved.witv = SH2_VCRWDT_WITV;
    uint8_t vector = static_cast<uint8_t>(saved.witv & kVectorMask);
    if (vector == 0u) {
        vector = kDefaultVector;
        SH2_VCRWDT_WITV = vector;
    }
    saved.vector = vector;
    const uintptr_t isr = reinterpret_cast<uintptr_t>(cpu ? sat_pc_sample_isr_slave : sat_pc_sample_isr_master);
    saved.handler = hal::sh2::interrupt::install(
        vector, reinterpret_cast<hal::sh2::interrupt::Handler>(isr | core::startup::kCacheThroughBit));
    saved.ipra = SH2_IPRA_LOW;
    SH2_IPRA_LOW = static_cast<uint8_t>(saved.ipra | kIpraWdt);

    WDT_WRITE = s->reload;
    WDT_WRITE = static_cast<uint16_t>(kWtcsrKey | kWtcsrTme | kWtcsrReserved | kWtcsrPhi64);
    saved.status = status;
    saved.active = true;
    /* The Slave runs at SR mask 15; 14 admits the WDT and nothing below it. */
    uint32_t run = status;
    if (((run >> 4u) & 0x0Fu) == 0x0Fu) run = (run & ~0x000000F0u) | (0x0Eu << 4u);
    hal::sh2::restore_interrupts(run);
    return SAT_OK;
}

extern "C" void sat_pc_sample_stop(void) {
    const unsigned cpu = this_cpu();
    Saved& saved = g_saved[cpu];
    if (!saved.active) return;
    const uint32_t status = hal::sh2::save_and_mask_interrupts();
    stop_timer();
    /* Its earlier mode and clock, stopped: it was not a running watchdog. */
    WDT_WRITE = static_cast<uint16_t>(kWtcsrKey | kWtcsrReserved | (saved.wtcsr & (kWtcsrWatchdog | 0x07u)));
    SH2_IPRA_LOW = saved.ipra;
    hal::sh2::interrupt::restore(saved.vector, saved.handler);
    SH2_VCRWDT_WITV = saved.witv;
    sat_pc_sample_state[cpu] = nullptr;
    *through(&sat_pc_sample_state[cpu]) = nullptr;
    saved.active = false;
    /* Back to the mask before start, unless this CPU masked more since. */
    const uint32_t before = (saved.status >> 4u) & 0x0Fu;
    const uint32_t now = (status >> 4u) & 0x0Fu;
    const uint32_t mask = now == 0x0Eu ? before : now;
    hal::sh2::restore_interrupts((status & ~0x000000F0u) | (mask << 4u));
}

extern "C" void sat_pc_sample_clear(sat_pc_sample_t* sampler) {
    if (sampler == nullptr) return;
    sat_pc_sample_t* const s = through(sampler);
    volatile uint16_t* const blocks = through(s->blocks);
    if (blocks == nullptr) return;
    for (uint32_t i = 0u; i < s->count; ++i) blocks[i] = 0u;
    if (s->zoom_count != 0u && s->zoom != nullptr) {
        volatile uint16_t* const fine = through(s->zoom);
        const uint32_t n = s->zoom_count << (s->shift - s->zoom_shift);
        for (uint32_t i = 0u; i < n; ++i) fine[i] = 0u;
    }
    s->zoom_hits = 0u;
    s->total = 0u;
    s->outside = 0u;
}

extern "C" uint32_t sat_pc_sample_top(const sat_pc_sample_t* sampler, uint16_t* index, uint16_t* hits,
                                      uint32_t n) {
    if (sampler == nullptr || index == nullptr || hits == nullptr || n == 0u) return 0u;
    const sat_pc_sample_t* const s = through(sampler);
    const volatile uint16_t* const blocks = through(s->blocks);
    uint32_t found = 0u;
    for (uint32_t i = 0u; i < s->count; ++i) {
        const uint16_t h = blocks[i];
        if (h == 0u || (found == n && h <= hits[n - 1u])) continue;
        uint32_t at = found < n ? found++ : n - 1u;
        while (at > 0u && hits[at - 1u] < h) {
            hits[at] = hits[at - 1u];
            index[at] = index[at - 1u];
            --at;
        }
        hits[at] = h;
        index[at] = static_cast<uint16_t>(i);
    }
    return found;
}

/* The handler's offsets hold where pointers are 32 bits (the SH-2). */
static_assert(sizeof(void*) != 4u || (offsetof(sat_pc_sample_t, zoom) == 32u && offsetof(sat_pc_sample_t, zoom_count) == 36u &&
                  offsetof(sat_pc_sample_t, zoom_shift) == 40u && offsetof(sat_pc_sample_t, zoom_block) == 44u &&
                  offsetof(sat_pc_sample_t, zoom_hits) == 60u),
              "pc_sample_isr_sh2.s reads these offsets");

extern "C" sat_result_t sat_pc_sample_zoom(sat_pc_sample_t* sampler, uint16_t* fine, uint32_t capacity,
                                           const uint16_t* blocks, uint32_t n, unsigned zoom_shift) {
    if (sampler == nullptr || n > SAT_PC_SAMPLE_ZOOM_BLOCKS) return SAT_ERR_INVALID_ARG;
    sat_pc_sample_t* const s = through(sampler);
    /* Off first: the handler reads zoom_count before anything else of the zoom. */
    s->zoom_count = 0u;
    if (n == 0u) return SAT_OK;
    if (fine == nullptr || blocks == nullptr || zoom_shift < 1u || zoom_shift >= s->shift)
        return SAT_ERR_INVALID_ARG;
    const uint32_t per_block = 1u << (s->shift - zoom_shift);
    if (capacity < n * per_block) return SAT_ERR_INVALID_ARG;
    for (uint32_t i = 0u; i < n; ++i)
        if (blocks[i] >= s->count) return SAT_ERR_INVALID_ARG;
    s->zoom = through(fine);
    s->zoom_shift = zoom_shift;
    for (uint32_t i = 0u; i < n; ++i) s->zoom_block[i] = blocks[i];
    s->zoom_count = n;   /* the handler zooms from here on, and leaves the block counts alone */
    /* Cleared after the switch, since `fine` may be the block array the
     * handler counted in until then; a sample landing during the clear may be
     * lost. */
    volatile uint16_t* const counts = through(fine);
    for (uint32_t i = 0u; i < n * per_block; ++i) counts[i] = 0u;
    s->zoom_hits = 0u;
    return SAT_OK;
}

extern "C" uint32_t sat_pc_sample_zoom_top(const sat_pc_sample_t* sampler, uint32_t* address, uint16_t* hits,
                                           uint32_t n) {
    if (sampler == nullptr || address == nullptr || hits == nullptr || n == 0u) return 0u;
    const sat_pc_sample_t* const s = through(sampler);
    const uint32_t zoomed = s->zoom_count;
    if (zoomed == 0u) return 0u;
    const unsigned fine_bits = s->shift - s->zoom_shift;
    const uint32_t per_block = 1u << fine_bits;
    const volatile uint16_t* const counts = through(s->zoom);
    uint32_t found = 0u;
    for (uint32_t i = 0u; i < zoomed * per_block; ++i) {
        const uint16_t h = counts[i];
        if (h == 0u || (found == n && h <= hits[n - 1u])) continue;
        const uint32_t at_address = s->base + (static_cast<uint32_t>(s->zoom_block[i >> fine_bits]) << s->shift) +
                                    ((i & (per_block - 1u)) << s->zoom_shift);
        uint32_t at = found < n ? found++ : n - 1u;
        while (at > 0u && hits[at - 1u] < h) {
            hits[at] = hits[at - 1u];
            address[at] = address[at - 1u];
            --at;
        }
        hits[at] = h;
        address[at] = at_address;
    }
    return found;
}
