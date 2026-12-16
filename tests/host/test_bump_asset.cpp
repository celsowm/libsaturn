#include <cassert>
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <vector>
#include <fstream>
#include <iterator>
#include <random>
#include "src/graphics/3d/lighting/bump_asset.hpp"

using namespace saturn::graphics::bump;

static std::vector<uint8_t> fixture() {
    // 8x1, two entries (+Z, -X), transparent zero and max occupied index.
    return {'L','S','B','M', 0,1, 0,32, 0,8, 0,1, 0,64, 0,2,
        0,1, 0,10, 0,0,0,32, 0,0,0,52, 0,0,0,8,
        255,0,0,0, 0,0,0,0,0x40,0,
        0,255,0,0, 0xC0,0,0,0,0,0,
        0,1,2,1,2,1,2,0};
}
static void validate_fixture(std::vector<uint8_t> data) {
    AssetInfo info{};
    Entry e[127]{};
    uint8_t pattern[128]{};
    assert(decode_asset(data.data(), data.size(), &info, e, 127,
                        pattern, sizeof pattern) == SAT_OK);
    assert(info.count == 2 && info.capacity == 64);
    assert(pattern[0] == 0);
    uint16_t palette[64];
    Light l{{0,0,kOne}, {0,0,0}, kOne,0,0,16,2};
    assert(build_palette(e, info.count, info.capacity, l, palette) == SAT_OK);
    assert(palette[0] == 0);
    // The parser must own a copy, not retain source pointers.
    const auto saved = e[0];
    std::fill(data.begin(), data.end(), uint8_t(0xFF));
    assert(pattern[0] == 0 && e[0].r == saved.r &&
           e[0].normal.x == saved.normal.x);
}
static void malformed() {
    auto original = fixture();
    AssetInfo info{9,9,9,9,9};
    Entry e[127]{};
    uint8_t pattern[128];
    std::memset(pattern, 0xAA, sizeof pattern);
    auto refuse = [&](const std::vector<uint8_t>& bad) {
        assert(decode_asset(bad.data(), bad.size(), &info,e,127,pattern,sizeof pattern) == SAT_ERR_INVALID_ARG);
        assert(info.width == 9 && e[0].r == 0);
        for (auto x : pattern) assert(x == 0xAA);
    };
    for (size_t length = 0; length < original.size(); ++length)
        refuse({original.begin(), original.begin()+length});
    auto b = original; b.push_back(0); refuse(b);
    for (unsigned pos : {0u,5u,7u,9u,11u,13u,15u,17u,19u,23u,27u,31u,35u,52u}) {
        b = original; b[pos] = 0xFF; refuse(b);
    }
    b = original; b[36] = 0x7F; refuse(b); // component outside Q14 unit range
    b = original; b[40] = 0; refuse(b); // zero normal
    b = original; std::memset(b.data()+52,0,8); refuse(b);
    assert(decode_asset(original.data(),original.size(),&info,e,1,pattern,sizeof pattern) == SAT_ERR_CAPACITY);
    assert(decode_asset(original.data(),original.size(),&info,e,127,pattern,7) == SAT_ERR_CAPACITY);
    assert(info.width == 9);
    for(auto x:pattern)assert(x==0xAA);
    // Mutations may be valid; any success must be safe and usable.
    std::mt19937 rng(0x4C53424Du);
    for (unsigned i=0;i<10000;++i) {
        b=original;
        b[rng()%b.size()]=static_cast<uint8_t>(rng());
        AssetInfo a{};
        const auto r=decode_asset(b.data(),b.size(),&a,e,127,pattern,sizeof pattern);
        if (r==SAT_OK) {
            uint16_t palette[128];
            Light l{{0,0,kOne},{0,0,0},kOne,0,0,1,1};
            assert(build_palette(e,a.count,a.capacity,l,palette)==SAT_OK);
        } else assert(r==SAT_ERR_INVALID_ARG || r==SAT_ERR_CAPACITY);
    }
}
int main(int argc,char** argv) {
    validate_fixture(fixture());
    malformed();
    if(argc==2) {
        std::ifstream in(argv[1],std::ios::binary);
        assert(in);
        const std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(in)), {});
        validate_fixture(bytes);
    }
    std::puts("PASS: test_bump_asset.cpp");
}
