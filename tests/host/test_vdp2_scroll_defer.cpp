#include <cassert>
#include <cstdint>
#include <cstdio>
#ifdef _WIN32
#include <windows.h>
#else
#include <sys/mman.h>
#endif

#include "src/hal/vdp2/vdp2.hpp"

/* defer_nbg_scroll() against the real VDP2 HAL, with plain memory mapped where
 * its registers are: what the setters write, and what waits for the replay. */
namespace vdp2 = saturn::hal::vdp2;
namespace nbg = saturn::hal::vdp2::nbg;

constexpr uintptr_t kRegisters = 0x25F80000u;
constexpr uint32_t kMapBytes = 0x10000u;

static volatile uint16_t& reg(uint32_t offset) {
    return *reinterpret_cast<volatile uint16_t*>(kRegisters + offset);
}
static void vblank(bool on) { reg(0x004u) = on ? 0x0008u : 0u; }

static nbg::Layer layer(uint32_t line_table) {
    nbg::Layer l{};
    l.enabled = true;
    l.colors = nbg::Colors::C16;
    l.pn_one_word = true;
    l.pages_x = l.pages_y = 1u;
    l.priority = 1u;
    l.transparent = true;
    l.char_banks = 1u << nbg::kBankA0;
    l.ls_h = true;
    l.ls_address = line_table;
    return l;
}
static uint32_t line_table() {   /* LSTA0, a word address */
    return ((static_cast<uint32_t>(reg(0x0A0u)) << 16u) | reg(0x0A2u)) << 1u;
}

int main() {
    void* const want = reinterpret_cast<void*>(kRegisters);
#ifdef _WIN32
    void* got = VirtualAlloc(want, kMapBytes, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
#else
    void* got = mmap(want, kMapBytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
#endif
    if (got != want) {
        std::puts("SKIP vdp2 scroll defer: cannot map the VDP2 register address");
        return 77;
    }

    /* Off: scroll is written at once inside a VBlank and held outside one. */
    vblank(true);
    assert(vdp2::nbg_configure(0u, layer(0x30000u)) == vdp2::NbgResult::Ok);
    assert(line_table() == 0x30000u);
    vdp2::nbg_set_scroll(0u, 10u, 0u, 20u, 0u);
    assert(reg(0x070u) == 10u && reg(0x074u) == 20u);
    vblank(false);
    vdp2::nbg_set_scroll(0u, 11u, 0u, 21u, 0u);
    assert(reg(0x070u) == 10u && reg(0x074u) == 20u);
    vdp2::commit_layers();
    assert(reg(0x070u) == 11u && reg(0x074u) == 21u);

    /* On: not even a VBlank lets a setter through; the replay writes it all. */
    vdp2::defer_nbg_scroll(true);
    vblank(true);
    vdp2::nbg_set_scroll(0u, 12u, 0u, 22u, 0u);
    vdp2::nbg_set_zoom_increment(0u, 2u, 0u, 3u, 0u);
    nbg::Layer next = layer(0x34000u);
    next.ls_v = true;                      /* changes SCRCTL too */
    const uint16_t scrctl = reg(0x09Au);
    assert(vdp2::nbg_configure(0u, next) == vdp2::NbgResult::Ok);
    assert(reg(0x070u) == 11u && reg(0x074u) == 21u);
    assert(reg(0x078u) == 1u && reg(0x07Cu) == 1u);
    assert(line_table() == 0x30000u && reg(0x09Au) == scrctl);
    vdp2::commit_layers();
    assert(reg(0x070u) == 12u && reg(0x074u) == 22u);
    assert(reg(0x078u) == 2u && reg(0x07Cu) == 3u);
    assert(line_table() == 0x34000u && reg(0x09Au) != scrctl);

    /* Turning it off writes nothing; what was pending goes out at the replay. */
    vdp2::nbg_set_scroll(0u, 13u, 0u, 23u, 0u);
    vdp2::defer_nbg_scroll(false);
    assert(reg(0x070u) == 12u);
    vdp2::commit_layers();
    assert(reg(0x070u) == 13u && reg(0x074u) == 23u);
    vdp2::nbg_set_scroll(0u, 14u, 0u, 24u, 0u);
    assert(reg(0x070u) == 14u && reg(0x074u) == 24u);

    std::puts("vdp2 scroll defer: ok");
    return 0;
}
