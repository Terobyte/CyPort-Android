// Compile-time check of the draw fence policy (runtime/graphics/metal/draw_fence_policy.hpp).
// Run: clang++ -std=c++20 -I runtime tests/test_draw_fence/draw_fence_test.cpp -o /tmp/t && /tmp/t
#include "graphics/metal/draw_fence_policy.hpp"

#include <cstdio>

namespace df = cyport::gfx::metal::draw_fence;

struct R {
    bool before, after;
    uint64_t acc;
};
constexpr R run(uint32_t mode, uint64_t min, bool indexed, uint64_t count, uint64_t inst, uint64_t acc) {
    const df::Decision d = df::decide(mode, min, indexed, count, inst, acc);
    return {d.before, d.after, acc};
}
constexpr bool eq(R r, bool b, bool a, uint64_t acc) { return r.before == b && r.after == a && r.acc == acc; }

// Old modes keep their 0.1.309 behaviour (after only, count > min, acc untouched).
static_assert(eq(run(df::Off, 0, true, 100000, 1, 7), false, false, 7));
static_assert(eq(run(df::All, 1000, false, 1001, 1, 0), false, true, 0));
static_assert(eq(run(df::All, 1000, true, 1000, 1, 0), false, false, 0));
static_assert(eq(run(df::Indexed, 1000, false, 5000, 1, 0), false, false, 0));
static_assert(eq(run(df::Indexed, 4000, true, df::kIndirect, 1, 0), false, true, 0));

// Budget: non-indexed ignored; small draws accumulate (instances count).
static_assert(eq(run(df::Budget, 0, false, 99999, 1, 5), false, false, 5));
static_assert(eq(run(df::Budget, 0, true, 300, 4, 100), false, false, 1300));
static_assert(eq(run(df::Budget, 0, true, 0, 1, 100), false, false, 100));
// Crossing: fence before, the draw starts a new window.
static_assert(eq(run(df::Budget, 1000, true, 300, 1, 800), true, false, 300));
// Exactly reaching: fence after.
static_assert(eq(run(df::Budget, 1000, true, 200, 1, 800), false, true, 0));
// One draw alone above the budget: before (if anything pending) and after.
static_assert(eq(run(df::Budget, 1000, true, 5000, 1, 10), true, true, 0));
static_assert(eq(run(df::Budget, 1000, true, 5000, 1, 0), false, true, 0));
// Indirect: around it, window reset.
static_assert(eq(run(df::Budget, 1000, true, df::kIndirect, 1, 10), true, true, 0));
static_assert(eq(run(df::Budget, 1000, true, df::kIndirect, 1, 0), false, true, 0));
// Default budget and overflow.
static_assert(eq(run(df::Budget, 0, true, df::kDefaultBudget - 1, 1, 0), false, false, df::kDefaultBudget - 1));
static_assert(eq(run(df::Budget, 0, true, 1ull << 40, 1ull << 40, 0), false, true, 0));

// Never more than `budget` indexed work between two markers, over a long random sequence.
constexpr bool window_holds() {
    uint64_t acc = 0, since = 0, x = 12345;
    const uint64_t budget = 6000;
    for (int i = 0; i < 100000; ++i) {
        x = x * 6364136223846793005ull + 1442695040888963407ull;
        const uint64_t count = (x >> 33) % 9000, inst = 1 + ((x >> 20) & 3);
        const bool indirect = ((x >> 10) & 63) == 0;
        const df::Decision d = df::decide(df::Budget, budget, true, indirect ? df::kIndirect : count, inst, acc);
        if (d.before) since = 0;
        const uint64_t n = indirect ? 0 : count * inst;
        if (!d.before && !d.after && since + n > budget) return false;
        since += n;
        if (d.after) since = 0;
        if (since != acc) return false;
    }
    return true;
}
static_assert(window_holds());

int main() {
    std::puts("draw fence policy: ok");
    return 0;
}
