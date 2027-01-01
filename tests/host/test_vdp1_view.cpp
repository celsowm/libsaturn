// Screen views: the moved centre, the clip on every kind of draw, and the list
// left as it was when a view does not fit.
#include <cstdio>
#include <cstdlib>

#include "src/hal/vdp1/vdp1.hpp"
#include "src/core/runtime/logic.hpp"

#include "saturn/vdp1.h"
#include "vdp1_test_vram.hpp"

#define OK(x) do { if (!(x)) { std::fprintf(stderr, "FAIL %s:%d\n", __FILE__, __LINE__); std::exit(1); } } while (0)

using namespace saturn::hal::vdp1;

static uint16_t used() {
    uint16_t count, capacity, overlay;
    bool pass;
    command_stats(count, capacity, overlay, pass);
    return count;
}

int main() {
    use_test_vram();
    sat_vdp1_texture_t texture{};
    texture.valid = 1; texture.width = 8; texture.height = 8;
    texture.format = SAT_VDP1_TEXTURE_INDEXED8;
    const sat_quad2_t quad{};

    OK(view_begin(0, 0, 320, 112) == SAT_ERR_NOT_INITIALIZED);
    begin_frame(32);
    Command* const list = frame_commands();
    const uint16_t setup = used();
    const int16_t width = static_cast<int16_t>(list[0].xa * 2), height = static_cast<int16_t>(list[0].ya * 2);
    const uint16_t w = static_cast<uint16_t>(width), half = static_cast<uint16_t>(height / 2);
    OK((list[0].ctrl & 15u) == 10u);

    OK(view_end() == SAT_ERR_INVALID_ARG);
    OK(view_begin(0, 0, w, 0) == SAT_ERR_INVALID_ARG);
    OK(view_begin(0, 0, static_cast<uint16_t>(w - 1), half) == SAT_ERR_INVALID_ARG);
    OK(view_begin(0, static_cast<uint16_t>(half + 2), w, half) == SAT_ERR_INVALID_ARG);
    OK(view_begin(65534, 0, 4, half) == SAT_ERR_INVALID_ARG);
    OK(used() == setup);

    OK(push_projected_sprite(quad, texture, 0) == SAT_OK);          // before: not clipped
    const uint16_t plain = list[setup].pmod;
    OK(view_begin(0, half, w, half) == SAT_OK);
    OK(view_begin(0, 0, w, half) == SAT_ERR_BUSY);
    OK((list[setup + 1].ctrl & 15u) == 8u);
    OK(list[setup + 1].xa == 0 && list[setup + 1].ya == half);
    OK(list[setup + 1].xc == width - 1 && list[setup + 1].yc == height - 1);
    OK((list[setup + 2].ctrl & 15u) == 10u);
    OK(list[setup + 2].xa == width / 2 && list[setup + 2].ya == half + half / 2);
    OK(push_projected_sprite(quad, texture, 0) == SAT_OK);
    OK(push_projected_sprite(quad, texture, SAT_SPRITE_FLAG_MESH) == SAT_OK);
    OK(view_end() == SAT_OK);
    OK(list[setup].pmod == plain);
    OK(list[setup + 3].pmod == (plain | 0x0400u));
    OK(list[setup + 4].pmod == (plain | 0x0400u | 0x0100u));
    OK(list[setup + 1].pmod == 0 && list[setup + 2].pmod == 0);
    OK((list[setup + 5].ctrl & 15u) == 10u);
    OK(list[setup + 5].xa == width / 2 && list[setup + 5].ya == height / 2);
    OK(push_projected_sprite(quad, texture, 0) == SAT_OK);          // after: not clipped
    OK(list[setup + 6].pmod == plain);

    // No room for the two opening commands.
    begin_frame(static_cast<uint16_t>(setup + 2));
    OK(view_begin(0, 0, w, half) == SAT_ERR_CAPACITY);
    OK(used() == setup);

    // No room for the closing one: rolling back closes the view as well.
    begin_frame(static_cast<uint16_t>(setup + 3));
    sat_vdp1_command_checkpoint_t mark{};
    OK(command_checkpoint(&mark) == SAT_OK);
    OK(view_begin(0, 0, w, half) == SAT_OK);
    OK(view_end() == SAT_ERR_CAPACITY);
    OK(command_rollback(&mark) == SAT_OK && used() == setup);
    OK(view_begin(0, 0, w, half) == SAT_OK);
    OK(command_rollback(&mark) == SAT_OK);
    OK(view_end() == SAT_ERR_INVALID_ARG);

    // A new frame forgets an open view.
    OK(view_begin(0, 0, w, half) == SAT_OK);
    begin_frame(32);
    OK(view_begin(0, 0, w, half) == SAT_OK);

    std::puts("vdp1 view: OK");
    return 0;
}
