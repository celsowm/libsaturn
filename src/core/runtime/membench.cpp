#include "saturn/membench.h"

#include "saturn/time.h"
#include "src/core/startup/memory_layout.hpp"
#include "src/hal/sh2/cpu.hpp"

namespace {

template <typename T, bool kWrite>
uint32_t run(uintptr_t address, uint32_t mask, uint32_t stride, uint32_t groups) {
    uint32_t offset = 0u;
    uint32_t sink = 0u;
    const uint32_t status = saturn::hal::sh2::save_and_mask_interrupts();
    const uint16_t start = sat_time_frc();
    for (uint32_t g = groups; g; --g) {
        /* Eight accesses a pass: the loop's own cost is shared by them. */
        for (unsigned k = 0u; k < 8u; ++k) {
            volatile T* const p = reinterpret_cast<volatile T*>(address + offset);
            if (kWrite) {
                *p = static_cast<T>(offset);
            } else {
                sink += *p;
            }
            offset = (offset + stride) & mask;
        }
    }
    const uint16_t end = sat_time_frc();
    saturn::hal::sh2::restore_interrupts(status);
    /* Keeps the reads: they are volatile already, the sum only feeds nothing. */
    __asm__ volatile("" : : "r"(sink));
    return static_cast<uint16_t>(end - start);
}

}  // namespace

extern "C" uint32_t sat_membench_run(uintptr_t address, uint32_t span, uint32_t stride, uint32_t count,
                                     sat_membench_op_t op) {
    static const uint8_t kSize[] = {1u, 2u, 4u, 2u, 4u};
    if (static_cast<unsigned>(op) > SAT_MEMBENCH_WRITE32 || span == 0u || (span & (span - 1u)) != 0u ||
        stride == 0u || count == 0u) {
        return 0u;
    }
    const uint32_t size = kSize[op];
    if (stride % size != 0u || span < size || (address % size) != 0u) return 0u;
    const uint32_t groups = (count + 7u) / 8u;
    const uint32_t mask = span - 1u;
    switch (op) {
    case SAT_MEMBENCH_READ8: return run<uint8_t, false>(address, mask, stride, groups);
    case SAT_MEMBENCH_READ16: return run<uint16_t, false>(address, mask, stride, groups);
    case SAT_MEMBENCH_READ32: return run<uint32_t, false>(address, mask, stride, groups);
    case SAT_MEMBENCH_WRITE16: return run<uint16_t, true>(address, mask, stride, groups);
    case SAT_MEMBENCH_WRITE32: return run<uint32_t, true>(address, mask, stride, groups);
    }
    return 0u;
}

extern "C" uint32_t sat_membench_ns10(uint32_t ticks, uint32_t count) {
    const uint32_t hz = sat_time_frequency_hz();
    const uint32_t accesses = (count + 7u) / 8u * 8u;
    if (hz == 0u || accesses == 0u) return 0u;
    /* ticks * 1e10 / (hz * accesses), in 64 bits. */
    const uint64_t numerator = static_cast<uint64_t>(ticks) * 10000000000ull;
    const uint64_t denominator = static_cast<uint64_t>(hz) * accesses;
    return static_cast<uint32_t>((numerator + denominator / 2u) / denominator);
}

extern "C" uint32_t sat_membench_contend(uintptr_t address, uint32_t span, const volatile uint32_t* stop) {
    if (stop == nullptr || span < 16u) return 0u;
    const volatile uint32_t* const flag = reinterpret_cast<const volatile uint32_t*>(
        reinterpret_cast<uintptr_t>(stop) | saturn::core::startup::kCacheThroughBit);
    uint32_t passes = 0u;
    uint32_t sink = 0u;
    while (*flag == 0u) {
        for (uint32_t offset = 0u; offset < span; offset += 16u)
            sink += *reinterpret_cast<const volatile uint32_t*>(address + offset);
        ++passes;
    }
    __asm__ volatile("" : : "r"(sink));
    return passes;
}
