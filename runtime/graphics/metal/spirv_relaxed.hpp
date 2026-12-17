#pragma once

#include <cstdint>
#include <vector>

namespace cyport::gfx::metal {

// Experiment P3 (docs/optimization-audit-4.md), marker file cyport_relaxed_precision since 0.1.195: a pass over a
// finished SPIR-V module that decorates 32-bit float ALU results with RelaxedPrecision, so Turnip computes them in
// fp16 (tu_shader.cc: mediump_16bit_alu). A result stays full precision when it can reach, through any chain of
// instructions or Function variables, something where half precision changes behaviour rather than only colour:
// image coordinates / LOD / Dref (every image operand except the texel of OpImageWrite), conversions to integers and
// bitcasts, comparisons and NaN tests, derivatives, atomics, function calls and returns, stores to built-in outputs
// (FragDepth...) and to buffer / workgroup memory, and any instruction the pass does not know. Only fragment and
// compute modules are worth it: vertex outputs feed coordinates in the next stage, the caller skips them.
// A result also stays full precision when it is computed from a value fp16 does not hold (forward rule, 2026-11-28,
// docs/optimization-audit-7.md, 1.1): an integer converted to float (pixel / thread coordinates, indices),
// gl_FragCoord, or a constant above 2048 or below fp16's smallest normal 2^-14.
struct RelaxStats {
    uint32_t candidates = 0;  // float ALU results of a kind the pass can relax
    uint32_t relaxed = 0;     // of them decorated
    uint32_t kept_range = 0;  // of them left 32-bit by the forward value-range rule alone
};

// Returns false (module untouched) when the module does not parse as expected.
bool relax_precision_spirv(std::vector<uint32_t>& words, RelaxStats* stats);

struct MetallibFunction;

// Marker cyport_relaxed_precision (cp2077_runner.cpp), before the first shader is translated. `filter`: words of
// the file. Empty = every fragment and compute shader; "fs" / "cs" = that stage only; anything else = shader tags or
// tag prefixes ("fs:7249", "cs:9e8b1960c266"), several separated by spaces or lines.
void set_relaxed_precision(bool on, const char* filter);

// Called by translate_air_to_spirv on the SPIR-V it returns (cached or new; the disk cache keeps the unrelaxed form,
// so switching the experiment on or off translates nothing again).
void maybe_relax_precision(const MetallibFunction& fn, std::vector<uint32_t>& spirv);

// P14, marker cyport_fence_merge (CYP_FENCE_MERGE): drops an image-only OpMemoryBarrier that repeats one earlier in
// the same block with no image write, atomic, call or barrier between. Returns the number dropped (0: untouched).
uint32_t merge_image_fences_spirv(std::vector<uint32_t>& words);
void maybe_merge_image_fences(const MetallibFunction& fn, std::vector<uint32_t>& spirv);
uint32_t drop_subgroup_shared_fences_spirv(std::vector<uint32_t>& words);
void maybe_drop_subgroup_shared_fences(const MetallibFunction& fn, std::vector<uint32_t>& spirv);
// P32, marker cyport_depth_unroll (CYP_DEPTH_UNROLL, spirv_loop_unroll.cpp): 4x unroll of the depth-filter sum loops
// (cs:3b8a368ed1eb, cs:61763dd60503; "all" = every loop of that shape). Returns the number of loops unrolled.
uint32_t unroll_depth_sum_loops_spirv(std::vector<uint32_t>& words);
void maybe_unroll_depth_filters(const MetallibFunction& fn, std::vector<uint32_t>& spirv);
// Bandwidth #2 / #4 (spirv_bw_passes.cpp). vol_lds (CYP_VOL_LDS, cs:9e8b1960c266): dead LDS stores, narrowed first
// barrier, shared atomic flag -> ballot; returns a mask (1 stores, 2 barrier, 4 ballot). material_gate
// (CYP_MATERIAL_GATE, fs:7249a27ec829): the material test hoisted before the G-buffer fetches. The maybe_ forms
// return true when they changed the module (a reorder can keep the word count).
uint32_t vol_lds_spirv(std::vector<uint32_t>& words);
bool material_gate_spirv(std::vector<uint32_t>& words);
bool maybe_vol_lds(const MetallibFunction& fn, std::vector<uint32_t>& spirv);
bool maybe_material_gate(const MetallibFunction& fn, std::vector<uint32_t>& spirv);
// P36, marker cyport_skin_reuse (CYP_SKIN_REUSE, spirv_skin_reuse.cpp): in skinned vertex shaders a bone whose index
// equals the reference bone's (previous slot of the same uint4, else the bone before) takes that bone's matrix
// through phis instead of loading it again; bit-exact. "1" = vs:914d / 97b5 / ae3e / 0096, "all" = every vertex
// shader of that shape. Returns the number of bones made conditional (0: untouched).
uint32_t skin_reuse_spirv(std::vector<uint32_t>& words);
bool maybe_skin_reuse(const MetallibFunction& fn, std::vector<uint32_t>& spirv);

}  // namespace cyport::gfx::metal
