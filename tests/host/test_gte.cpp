#include "saturn/gte.h"
#include <cassert>
#include <cstdio>

/* The GTE rule in 64 bits: sat16(floor(sum / 4096)). */
static void reference(const sat_gte_matrix_t& a, const sat_gte_matrix_t& b, sat_gte_matrix_t& r) {
    for (unsigned i = 0; i < 3u; ++i)
        for (unsigned j = 0; j < 3u; ++j) {
            int64_t s = 0;
            for (unsigned k = 0; k < 3u; ++k) s += (int64_t)a.m[i][k] * b.m[k][j];
            int64_t q = s >= 0 ? s / 4096 : -((-s + 4095) / 4096);
            r.m[i][j] = (int16_t)(q > 32767 ? 32767 : (q < -32768 ? -32768 : q));
        }
}

static uint32_t g_state = 0x2545F491u;
static uint32_t next() {
    g_state ^= g_state << 13; g_state ^= g_state >> 17; g_state ^= g_state << 5;
    return g_state;
}
static int16_t entry() {
    static const int16_t edge[8] = {-32768, 32767, -32767, 4096, -4096, 0, 16384, -16385};
    const uint32_t r = next();
    switch (r & 7u) {
    case 0u: return edge[(r >> 3) & 7u];
    case 1u: case 2u: return (int16_t)(r >> 16);
    default: return (int16_t)((int32_t)((r >> 16) % 8193u) - 4096);
    }
}
static bool same(const sat_gte_matrix_t& x, const sat_gte_matrix_t& y) {
    for (unsigned i = 0; i < 3u; ++i)
        for (unsigned j = 0; j < 3u; ++j)
            if (x.m[i][j] != y.m[i][j]) return false;
    return true;
}

int main() {
    unsigned saturated = 0;
    for (unsigned n = 0; n < 200000u; ++n) {
        sat_gte_matrix_t a, b, want, got;
        for (unsigned i = 0; i < 3u; ++i)
            for (unsigned j = 0; j < 3u; ++j) { a.m[i][j] = entry(); b.m[i][j] = entry(); }
        reference(a, b, want);
        sat_gte_mul_rot_c(&a, &b, &got);
        assert(same(want, got));
        for (unsigned i = 0; i < 3u; ++i)
            for (unsigned j = 0; j < 3u; ++j)
                saturated += want.m[i][j] == 32767 || want.m[i][j] == -32768;
        /* Aliased outputs. */
        sat_gte_matrix_t x = a;
        sat_gte_mul_rot(&x, &b, &x);
        assert(same(want, x));
        x = b;
        sat_gte_mul_rot(&a, &x, &x);
        assert(same(want, x));
        x = a;
        sat_gte_mul_rot(&x, &x, &x);
        reference(a, a, want);
        assert(same(want, x));
    }
    assert(saturated > 1000u);
    std::printf("test_gte: ok (%u saturated entries)\n", saturated);
    return 0;
}
