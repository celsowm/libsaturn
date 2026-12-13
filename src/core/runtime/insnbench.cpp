#include "saturn/insnbench.h"

#include "saturn/time.h"
#include "src/hal/sh2/cpu.hpp"

#if defined(__sh__)
extern "C" {
void sat_insnbench_loop(uint32_t groups, uintptr_t scratch);
void sat_insnbench_nop(uint32_t groups, uintptr_t scratch);
void sat_insnbench_add(uint32_t groups, uintptr_t scratch);
void sat_insnbench_shll2(uint32_t groups, uintptr_t scratch);
void sat_insnbench_swapw(uint32_t groups, uintptr_t scratch);
void sat_insnbench_mulsw(uint32_t groups, uintptr_t scratch);
void sat_insnbench_macw(uint32_t groups, uintptr_t scratch);
void sat_insnbench_macl(uint32_t groups, uintptr_t scratch);
void sat_insnbench_loadw(uint32_t groups, uintptr_t scratch);
void sat_insnbench_loadl(uint32_t groups, uintptr_t scratch);
void sat_insnbench_storew(uint32_t groups, uintptr_t scratch);
void sat_insnbench_storel(uint32_t groups, uintptr_t scratch);
void sat_insnbench_bnt(uint32_t groups, uintptr_t scratch);
void sat_insnbench_bt(uint32_t groups, uintptr_t scratch);
void sat_insnbench_btf(uint32_t groups, uintptr_t scratch);
void sat_insnbench_call(uint32_t groups, uintptr_t scratch);
}
#endif

namespace {
constexpr const char* kNames[SAT_INSNBENCH_OPS] = {
    "LOOP", "NOP", "ADD", "SHLL2", "SWAPW", "MULSW", "MACW", "MACL",
    "LOADW", "LOADL", "STOREW", "STOREL", "BNT", "BT", "BTFILL", "CALL"};
}

extern "C" uint32_t sat_insnbench_run(sat_insnbench_op_t op, uintptr_t scratch, uint32_t groups) {
    if (static_cast<unsigned>(op) >= SAT_INSNBENCH_OPS || groups == 0u || (scratch & 3u) != 0u) return 0u;
#if defined(__sh__)
    static void (*const kRoutines[SAT_INSNBENCH_OPS])(uint32_t, uintptr_t) = {
        sat_insnbench_loop, sat_insnbench_nop, sat_insnbench_add, sat_insnbench_shll2,
        sat_insnbench_swapw, sat_insnbench_mulsw, sat_insnbench_macw, sat_insnbench_macl,
        sat_insnbench_loadw, sat_insnbench_loadl, sat_insnbench_storew, sat_insnbench_storel,
        sat_insnbench_bnt, sat_insnbench_bt, sat_insnbench_btf, sat_insnbench_call};
    const uint32_t status = saturn::hal::sh2::save_and_mask_interrupts();
    const uint16_t start = sat_time_frc();
    kRoutines[op](groups, scratch);
    const uint16_t end = sat_time_frc();
    saturn::hal::sh2::restore_interrupts(status);
    return static_cast<uint16_t>(end - start);
#else
    return 0u;
#endif
}

extern "C" uint32_t sat_insnbench_ns10(uint32_t ticks, uint32_t baseline_ticks, uint32_t groups) {
    const uint32_t hz = sat_time_frequency_hz();
    if (hz == 0u || groups == 0u || ticks <= baseline_ticks) return 0u;
    const uint64_t numerator = static_cast<uint64_t>(ticks - baseline_ticks) * 10000000000ull;
    const uint64_t denominator = static_cast<uint64_t>(hz) * groups * 8u;
    return static_cast<uint32_t>((numerator + denominator / 2u) / denominator);
}

extern "C" const char* sat_insnbench_name(sat_insnbench_op_t op) {
    return static_cast<unsigned>(op) < SAT_INSNBENCH_OPS ? kNames[op] : "";
}
