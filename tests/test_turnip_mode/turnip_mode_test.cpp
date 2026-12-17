// Compile-time check of the Turnip render pass mode policy (runtime/game/turnip_render_mode.hpp).
// Run: clang++ -std=c++20 -I runtime tests/test_turnip_mode/turnip_mode_test.cpp -o /tmp/t && /tmp/t
#include "game/turnip_render_mode.hpp"

#include <cstdio>

namespace tm = cyport::game::turnip_mode;
using tm::Mode;

// decide(turnip, tu_mode, gmem_marker, ab_auto, sysmem_marker)
static_assert(tm::decide(false, false, false, false, false) == Mode::Untouched);     // Qualcomm driver
static_assert(tm::decide(false, false, true, true, false) == Mode::Untouched);       // markers ignored off Turnip
static_assert(tm::decide(true, true, false, false, false) == Mode::Untouched);       // TU_DEBUG names gmem/sysmem
static_assert(tm::decide(true, true, false, false, true) == Mode::Untouched);
static_assert(tm::decide(true, false, false, false, false) == Mode::ForceSysmem);    // default since 0.1.307
static_assert(tm::decide(true, false, true, false, false) == Mode::DriverChooses);   // cyport_turnip_gmem
static_assert(tm::decide(true, false, false, true, false) == Mode::DriverChooses);   // launcher A/B switch
static_assert(tm::decide(true, false, true, true, true) == Mode::ForceSysmem);       // sysmem marker wins
static_assert(tm::decide(true, false, false, false, true) == Mode::ForceSysmem);

int main() {
    std::puts("turnip mode policy: 9 cases ok");
    return 0;
}
