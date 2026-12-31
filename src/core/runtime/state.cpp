#include "src/core/runtime/state.hpp"
#include "src/core/memory/section.hpp"

namespace saturn::core {

/* The VDP1 command list and Gouraud tables are not here: they are written in VDP1 VRAM (src/hal/vdp1/vdp1.cpp). */
/* Work RAM High: sat_exec overwrites Work RAM Low while its progress callback draws. */
RuntimeState g_state = {};

}  // namespace saturn::core
