#include <cassert>
#include <cmath>
#include <cstdio>
#include <random>
#include <algorithm>
#include "src/graphics/3d/lighting/bump_kernel.hpp"

using namespace saturn::graphics::bump;

static constexpr VecQ14 z{0, 0, kOne}, back{0, 0, -kOne},
    x{kOne, 0, 0}, nil{0, 0, 0};

static double real_dot(VecQ14 a, VecQ14 b) {
    return std::clamp((static_cast<double>(a.x) * b.x +
        static_cast<double>(a.y) * b.y + static_cast<double>(a.z) * b.z) /
        (static_cast<double>(kOne) * kOne), 0.0, 1.0);
}
static uint16_t oracle(const Entry& e, const Light& l) {
    const double gate = std::clamp(static_cast<double>(l.direction.z) *
        l.terminator / kOne, 0.0, 1.0);
    const double brightness = (l.ambient + l.diffuse * gate *
        real_dot(e.normal, l.direction)) / kOne;
    const double spec = l.specular * gate *
        std::pow(real_dot(e.normal, l.halfway), l.shininess) / kOne;
    const auto ch = [&](uint8_t a) {
        return static_cast<uint16_t>(std::lround(31.0 *
            std::clamp(a / 255.0 * brightness + spec, 0.0, 1.0)));
    };
    return static_cast<uint16_t>(ch(e.r) | (ch(e.g) << 5) | (ch(e.b) << 10));
}
static int error(uint16_t a, uint16_t b) {
    int worst = 0;
    for (unsigned s : {0u, 5u, 10u}) {
        worst = std::max(worst, std::abs(int((a >> s) & 31u) -
                                         int((b >> s) & 31u)));
    }
    return worst;
}

static void edge_cases() {
    const Entry entries[] = {{255, 0, 0, z}, {0, 255, 0, x},
                             {0, 0, 255, back}, {0, 0, 0, z}};
    uint16_t p[128];
    Light l{z, z, 0, kOne, 0, 16, 2};
    assert(build_palette(entries, 4, 64, l, p) == SAT_OK);
    assert(p[0] == 0 && p[1] == 31 && p[2] == 0 && p[3] == 0 && p[4] == 0);
    for (unsigned i = 5; i < 64; ++i) assert(p[i] == 0);
    l.specular = kOne;
    assert(build_palette(entries, 4, 128, l, p) == SAT_OK);
    assert(p[4] == 0x7FFFu); // white specular on black albedo
    l.halfway = nil;
    assert(build_palette(entries, 4, 128, l, p) == SAT_OK && p[4] == 0);
    l.direction = back; l.halfway = back;
    assert(build_palette(entries, 4, 128, l, p) == SAT_OK);
    for (unsigned i = 0; i < 128; ++i) assert(p[i] == 0);
    l.direction = x; // grazing: macro-surface gate zero
    assert(build_palette(entries, 4, 128, l, p) == SAT_OK && p[2] == 0);
    l.direction = nil; l.ambient = kOne;
    assert(build_palette(entries, 4, 128, l, p) == SAT_OK);
    assert(p[1] == 31 && p[2] == 0x03E0 && p[3] == 0x7C00);
}

static void refusals_are_atomic() {
    Entry entries[] = {{255, 255, 255, z}, {0, 0, 0, z}};
    Light l{z, z, 0, kOne, kOne, 32, 2};
    uint16_t p[128];
    std::fill_n(p, 128, uint16_t(0xAAAA));
    auto unchanged = [&] { for (uint16_t w : p) assert(w == 0xAAAA); };
    assert(build_palette(nullptr, 2, 64, l, p) == SAT_ERR_INVALID_ARG); unchanged();
    assert(build_palette(entries, 0, 64, l, p) == SAT_ERR_INVALID_ARG); unchanged();
    assert(build_palette(entries, 64, 64, l, p) == SAT_ERR_INVALID_ARG); unchanged();
    assert(build_palette(entries, 2, 32, l, p) == SAT_ERR_INVALID_ARG); unchanged();
    assert(build_palette(entries, 2, 64, l, nullptr) == SAT_ERR_INVALID_ARG); unchanged();
    entries[1].normal = nil;
    assert(build_palette(entries, 2, 64, l, p) == SAT_ERR_INVALID_ARG); unchanged();
    entries[1].normal = {32767, 32767, 32767};
    assert(build_palette(entries, 2, 64, l, p) == SAT_ERR_INVALID_ARG); unchanged();
    entries[1].normal = z;
    l.shininess = 3;
    assert(build_palette(entries, 2, 64, l, p) == SAT_ERR_INVALID_ARG); unchanged();
    l.shininess = 16; l.terminator = 0;
    assert(build_palette(entries, 2, 64, l, p) == SAT_ERR_INVALID_ARG); unchanged();
    l.terminator = 2; l.ambient = kOne + 1;
    assert(build_palette(entries, 2, 64, l, p) == SAT_ERR_INVALID_ARG); unchanged();
    l.ambient = 0; l.direction = {kOne, kOne, kOne};
    assert(build_palette(entries, 2, 64, l, p) == SAT_ERR_INVALID_ARG); unchanged();
}

static VecQ14 random_unit(std::mt19937& rng) {
    // Integer-generated candidates for reproducible bounded normalization.
    for (;;) {
        const double a = int(rng() % 20001u) - 10000;
        const double b = int(rng() % 20001u) - 10000;
        const double c = int(rng() % 20001u) - 10000;
        const double n = std::sqrt(a*a + b*b + c*c);
        if (n == 0.0) continue;
        return {static_cast<int16_t>(std::lround(a * kOne / n)),
                static_cast<int16_t>(std::lround(b * kOne / n)),
                static_cast<int16_t>(std::lround(c * kOne / n))};
    }
}
static void randomized_oracle() {
    std::mt19937 rng(0x42554D50u);
    int worst = 0;
    unsigned checked = 0;
    Entry e[127];
    uint16_t p[128], repeat[128];
    for (unsigned trial = 0; trial < 2500; ++trial) {
        const uint16_t capacity = (trial & 1u) ? 128 : 64;
        const uint16_t count = capacity - 1u;
        const Light l{random_unit(rng), random_unit(rng),
            static_cast<uint16_t>(rng() % (kOne + 1u)),
            static_cast<uint16_t>(rng() % (kOne + 1u)),
            static_cast<uint16_t>(rng() % (kOne + 1u)),
            static_cast<uint8_t>(1u << (trial % 7u)),
            static_cast<uint8_t>(1u + trial % 4u)};
        for (unsigned i = 0; i < count; ++i) {
            e[i] = {static_cast<uint8_t>(rng()), static_cast<uint8_t>(rng()),
                    static_cast<uint8_t>(rng()), random_unit(rng)};
        }
        assert(build_palette(e, count, capacity, l, p) == SAT_OK);
        assert(build_palette(e, count, capacity, l, repeat) == SAT_OK);
        assert(p[0] == 0);
        for (unsigned i = 0; i < count; ++i) {
            assert(p[i + 1u] == repeat[i + 1u]);
            assert((p[i + 1u] & 0x8000u) == 0);
            const int delta = error(p[i + 1u], oracle(e[i], l));
            worst = std::max(worst, delta);
            assert(delta <= 1);
            ++checked;
        }
    }
    std::printf("bump fixed point: %u entries, max RGB555 channel error %d\n", checked, worst);
}

int main() {
    edge_cases();
    refusals_are_atomic();
    randomized_oracle();
    std::puts("PASS: test_bump_kernel.cpp");
}
