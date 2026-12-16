#include "saturn/saturn.h"
#include "saturn/app.h"
#include "saturn/font.h"
#include "saturn/vdp2_alloc.h"
#include "example_util.h"
#include "src/hal/vdp1/vdp1.hpp"
#include "src/hal/vdp2/vdp2.hpp"

namespace {
constexpr unsigned side = 64;
alignas(4) uint8_t pixels[side * side];
sat_vdp1_texture_t patterns[2];
sat_vdp2_palette_range_t ranges[4];
sat_ascii_font_t font;

void make_pattern(unsigned slot, unsigned count) {
    for (unsigned y = 0; y < side; ++y)
        for (unsigned x = 0; x < side; ++x) {
            const unsigned cell = (x / 8u + 8u * (y / 8u));
            pixels[y * side + x] = static_cast<uint8_t>(
                (x < 8u && y < 8u) ? 0u :
                (x >= 56u && y >= 56u) ? count - 1u :
                1u + (cell * 5u) % (count - 1u));
        }
    sat_example_must(sat_tex_upload_indexed8_pixels(
        &patterns[slot], pixels, side, side, 0u));
}

void make_palette(unsigned slot, unsigned count) {
    sat_example_must(sat_vdp2_palette_reserve_aligned(count, count, &ranges[slot]));
    uint16_t palette[128]{};
    for (unsigned i = 1; i < count; ++i) {
        unsigned shade = 4u + (i * 27u) / (count - 1u);
        palette[i] = (slot & 1u) ? SAT_RGB555(2, shade, 31u - shade / 2u)
                                : SAT_RGB555(shade, 31u - shade / 2u, 2);
    }
    palette[count - 1u] = SAT_RGB555(31, 31, 31);
    sat_example_must(sat_vdp2_palette_upload(palette, count,
        static_cast<uint16_t>(ranges[slot].bank * 256u + ranges[slot].code)));
}

void panel(unsigned slot, int left, int top) {
    sat_quad2_t q{};
    q.x[0] = q.x[3] = static_cast<int16_t>(left - 160);
    q.x[1] = q.x[2] = static_cast<int16_t>(left + 63 - 160);
    q.y[0] = q.y[1] = static_cast<int16_t>(top - 112);
    q.y[2] = q.y[3] = static_cast<int16_t>(top + 63 - 112);
    sat_example_must(saturn::hal::vdp1::push_color_bank_probe(q,
        patterns[slot / 2u], ranges[slot], 0u,
        saturn::hal::vdp2::color_bank_probe_profile()));
}
void label(const char* s, int x, int y) {
    sat_example_must(sat_ascii_font_draw_text_screen_indexed8(&font, s, x, y, 8, 0, 0));
}
}

extern "C" void bump_bank_probe_run(void) {
    sat_example_must(sat_app_init_default());
    sat_example_must(sat_vdp1_set_frame_mode(SAT_VDP1_FRAME_ON_SUBMIT));
    sat_vdp2_palette_reset();
    sat_example_must(sat_ascii_font_init_8x8_indexed8(&font, SAT_COLOR_WHITE, 0, 0));
    make_pattern(0, 64); make_pattern(1, 128);
    for (unsigned i = 0; i < 4; ++i) make_palette(i, i < 2 ? 64 : 128);
    while (true) {
        sat_pad_state_t pad{};
        sat_example_must(sat_app_frame_begin(SAT_RGB555(2, 3, 5), SAT_RGB555(2, 3, 5), &pad));
        label("NATIVE COLOR BANK PROBE", 68, 8);
        label("64 A", 72, 26); label("64 B", 212, 26);
        panel(0, 56, 40); panel(1, 196, 40);
        label("128 A", 68, 116); label("128 B", 208, 116);
        panel(2, 56, 130); panel(3, 196, 130);
        label("ZERO HOLE / MAX WHITE", 76, 204);
        sat_example_must(sat_app_frame_end());
    }
}
