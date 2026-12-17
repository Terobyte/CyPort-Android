// cyport_draw_fence policy: where the runtime writes a buffer marker (on Turnip = CCU flush + RB_DONE_TS) between
// draws. Pure, checked at compile time by tests/test_draw_fence.
//
// Modes 1 (all) and 2 (indexed): a marker after every draw above `min` indices/vertices (12-08, DEVICE_LOST hunt).
// Mode 3 (budget, 0.1.321): aimed at Mesa issue 17166 / MR 47305 -- Adreno 830 faults in the GPC after ~32768
// degenerate primitives of indexed draws with no wait between them (sysmem, no visibility stream). The runtime cannot
// see which primitives are degenerate, so it counts all indexed work (indices x instances) since the last marker in
// this command buffer and writes one before the draw that would cross `min` (default kDefaultBudget = ~20k
// triangles), after a draw that alone reaches it, and around every indexed indirect draw (count unknown).
#pragma once

#include <cstdint>

namespace cyport::gfx::metal::draw_fence {

enum Mode : uint32_t { Off = 0, All = 1, Indexed = 2, Budget = 3 };

inline constexpr uint64_t kDefaultBudget = 60000;  // indices: ~20k triangles, under the 32768 of MR 47305
inline constexpr uint64_t kIndirect = UINT64_MAX;  // count of an indirect draw

struct Decision {
    bool before = false;
    bool after = false;
};

// count: indices (indexed) or vertices of one instance, kIndirect when the GPU reads it. inst: instances (0 = 1).
// acc: indexed work recorded since the last marker in this command buffer (budget mode only; kept < budget).
constexpr Decision decide(uint32_t mode, uint64_t min, bool indexed, uint64_t count, uint64_t inst, uint64_t& acc) {
    Decision d{};
    if (mode == Off) return d;
    if (mode != Budget) {
        d.after = !(mode == Indexed && !indexed) && count > min;
        return d;
    }
    if (!indexed) return d;
    const uint64_t budget = min ? min : kDefaultBudget;
    if (count == kIndirect) {
        d.before = acc != 0;
        d.after = true;
        acc = 0;
        return d;
    }
    const uint64_t n = inst > 1 ? (count > UINT64_MAX / inst ? UINT64_MAX : count * inst) : count;
    if (n == 0) return d;
    if (n > budget - acc) {  // acc < budget always
        d.before = acc != 0;
        acc = 0;
    }
    if (n >= budget - acc) {
        d.after = true;
        acc = 0;
    } else {
        acc += n;
    }
    return d;
}

}  // namespace cyport::gfx::metal::draw_fence
