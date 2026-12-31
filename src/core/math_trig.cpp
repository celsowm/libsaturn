#include "saturn/math_trig.h"
#include "src/core/math2d/tables.hpp"

namespace {
constexpr sat_detail_sine_table_t make_sine_table() {
    using saturn::core::math2d::kSin8;
    sat_detail_sine_table_t table{};
    for (unsigned i = 0; i < 256; ++i) {
        const int32_t delta = kSin8[(i + 1) & 255] - kSin8[i];
        table.samples[i] = {kSin8[i], delta};
    }
    return table;
}
}

extern "C" constinit const sat_detail_sine_table_t sat_detail_sine_table = make_sine_table();
