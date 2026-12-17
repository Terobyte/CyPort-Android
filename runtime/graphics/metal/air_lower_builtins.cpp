// Built-in functions.
//
// The built-in function table (kBuiltins) and its non-texture entries: math, integer bit operations,
// SIMD-group operations, barriers, atomics, ray queries; the SIMD-group helpers and the discard helper.
// Part of the AIR -> SPIR-V lowering (class air::AirLowering, air_lower.hpp), split out of the former
// lower_air_bitcode_to_spirv function in 0.1.231 (docs/runtime-audit.md, phase 5, S16).

#include "air_lower.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <limits>

#include "../../core/logger.hpp"

namespace cyport::gfx::metal::air {

// The built-in function table, in matching order: lower_call gives a call to the first entry that accepts it.
// Each entry checks the callee name and its other conditions itself; the order is that of the if / else
// chain it replaced (0.1.231) and matters where conditions overlap (fast_ / plain variants, substring
// matches, two entries for the same names with different conditions).
const AirLowering::Builtin AirLowering::kBuiltins[] = {
    {"cyp.rq., cyp.rt.fn_id, air.get_function_pointer_visible_function_table, air.get_size_visible_function_table", &AirLowering::call_ray_query},
    {"air.fast_fabs, air.fabs", &AirLowering::call_fabs},
    {"air.fast_floor", &AirLowering::call_fast_floor},
    {"air.fast_ceil", &AirLowering::call_fast_ceil},
    {"air.fast_rint", &AirLowering::call_fast_rint},
    {"air.fast_clamp", &AirLowering::call_fast_clamp},
    {"air.min.s., llvm.smin", &AirLowering::call_min_s},
    {"air.min.u., llvm.umin", &AirLowering::call_min_u},
    {"air.max.s., llvm.smax", &AirLowering::call_max_s},
    {"air.max.u., llvm.umax", &AirLowering::call_max_u},
    {"air.dfdx", &AirLowering::call_dfdx},
    {"air.dfdy", &AirLowering::call_dfdy},
    {"air.fast_sqrt", &AirLowering::call_fast_sqrt},
    {"air.fast_rsqrt", &AirLowering::call_fast_rsqrt},
    {"air.fast_sin", &AirLowering::call_fast_sin},
    {"air.fast_cos", &AirLowering::call_fast_cos},
    {"air.fast_exp2", &AirLowering::call_fast_exp2},
    {"air.fast_log2", &AirLowering::call_fast_log2},
    {"air.fast_fract", &AirLowering::call_fast_fract},
    {"air.fast_fmin", &AirLowering::call_fast_fmin},
    {"air.fast_fmax", &AirLowering::call_fast_fmax},
    {"air.fma", &AirLowering::call_fma},
    {"air.fast_saturate", &AirLowering::call_fast_saturate},
    {"air.dot.", &AirLowering::call_dot},
    {"air.convert.f.", &AirLowering::call_convert_f},
    {"air.sample_texture_3d, air.sample_texture_cube, air.read_texture_3d", &AirLowering::call_sample_texture_3d_cube},
    {"air.sample_compare_depth_2d", &AirLowering::call_sample_compare_depth},
    {"air.sample_texture_2d_array, air.sample_texture_2d", &AirLowering::call_sample_texture_2d},
    {"air.read_texture_2d_array, air.read_texture_2d", &AirLowering::call_read_texture_2d},
    {"air.write_texture_2d, air.write_texture_3d", &AirLowering::call_write_texture},
    {"air.gather_texture_2d_array.v4f32, air.gather_texture_2d_array.u.v4i32, air.gather_texture_2d_array.s.v4i32", &AirLowering::call_gather_texture_2d},
    {"llvm.lifetime., llvm.dbg., llvm.assume, llvm.experimental.noalias, llvm.donothing", &AirLowering::call_ignored_intrinsic},
    {"air.simdgroup.barrier, air.wg.barrier", &AirLowering::call_barrier},
    {"air.fence_texture", &AirLowering::call_fence_texture},
    {"irconverter_discard", &AirLowering::call_irconverter_discard},
    {"air.simd_broadcast_first", &AirLowering::call_simd_broadcast_first},
    {"air.simd_is_helper_thread", &AirLowering::call_simd_is_helper_thread},
    {"air.atomic.global., air.atomic.local.", &AirLowering::call_atomic_memory},
    {"air.fast_atan., air.atan., air.fast_acos., air.acos., air.fast_asin., air.asin.", &AirLowering::call_inverse_trig},
    {"air.atomic.fence", &AirLowering::call_atomic_fence},
    {"air.fast_tan., air.tan.", &AirLowering::call_tan},
    {"air.reverse_bits.", &AirLowering::call_reverse_bits},
    {"air.simd_or., air.simd_and., air.simd_xor., air.simd_max., air.simd_min., air.simd_sum., air.simd_any, air.simd_all", &AirLowering::call_simd_reduce_vertex},
    {"air.simd_or., air.simd_and., air.simd_xor., air.simd_max., air.simd_min., air.simd_sum.", &AirLowering::call_simd_reduce},
    {"air.simd_ballot.", &AirLowering::call_simd_ballot},
    {"air.get_num_mip_levels_texture_2d", &AirLowering::call_texture_levels_2d},
    {"air.get_width_texture_2d, air.get_height_texture_2d, air.get_array_size_texture_2d_array", &AirLowering::call_texture_size_2d},
    {"air.ctz., llvm.cttz.", &AirLowering::call_ctz},
    {"llvm.ctpop.", &AirLowering::call_llvm_ctpop},
    {"air.simd_is_first", &AirLowering::call_simd_is_first},
    {"llvm.abs.", &AirLowering::call_llvm_abs},
    {"air.popcount.", &AirLowering::call_popcount},
    {"llvm.bitreverse.", &AirLowering::call_llvm_bitreverse},
    {"air.clz.", &AirLowering::call_clz},
    {"air.simd_any, air.simd_all", &AirLowering::call_simd_any_all},
    {"llvm.fshl.i32, llvm.fshr.i32", &AirLowering::call_funnel_shift},
    {"air.store.device_coherent.i32", &AirLowering::call_store_coherent},
    {"air.load.device_coherent.i32", &AirLowering::call_load_coherent},
    {"air.get_width_texture_3d, air.get_height_texture_3d, air.get_depth_texture_3d", &AirLowering::call_texture_size_3d},
    {"air.get_num_mip_levels_texture_3d", &AirLowering::call_texture_levels_3d},
    {"air.atomic_, _explicit_texture_2d", &AirLowering::call_texture_atomic_2d},
    {"air.read_texture_buffer_1d, air.write_texture_buffer_1d, air.atomic_, _explicit_texture_buffer_1d", &AirLowering::call_texture_buffer},
    {"air.simd_shuffle., air.simd_shuffle_xor., air.quad_shuffle_xor., air.simd_shuffle_up., air.simd_shuffle_down.", &AirLowering::call_simd_shuffle},
};

// Appends `void demote_if(bool c) { if (c) demote; }` after the entry function.
void AirLowering::emit_aux_functions() {
    if (demote_fn == 0) return;
    spv.begin_function(t_void, demote_fn, demote_fn_t);
    const uint32_t cond = spv.alloc_id();
    spv.emit_op(55 /* OpFunctionParameter */, {t_bool, cond});
    const uint32_t l_entry = spv.alloc_id(), l_demote = spv.alloc_id(), l_merge = spv.alloc_id();
    spv.add_label_id(l_entry);
    spv.emit_op(247 /* OpSelectionMerge */, {l_merge, 0});
    spv.emit_op(250 /* OpBranchConditional */, {cond, l_demote, l_merge});
    spv.add_label_id(l_demote);
    spv.emit_op(5380 /* OpDemoteToHelperInvocationEXT */, {});
    spv.emit_op(249 /* OpBranch */, {l_merge});
    spv.add_label_id(l_merge);
    spv.emit_op(253 /* OpReturn */, {});
    spv.end_function();
}

// Emulated clip distances (fragment stage, kClipEmulLocation): demote when any interpolated distance is negative,
// like the clipper would have cut the primitive there. Emitted at the start of main.
void AirLowering::emit_clip_emulation_test() {
    if (fn.stage != ShaderStage::Fragment || in_clip_emul == 0 || demote_fn == 0) return;
    const uint32_t v = spv.alloc_id();
    spv.emit_op(61 /* OpLoad */, {t_v4f32, v, in_clip_emul});
    const uint32_t zero = spv.const_f32(0.0f);
    const uint32_t zeros = spv.alloc_id();
    spv.emit_op(80 /* OpCompositeConstruct */, {t_v4f32, zeros, zero, zero, zero, zero});
    const uint32_t t_v4bool = spv.type_vector(t_bool, 4);
    const uint32_t lt = spv.alloc_id();
    spv.emit_op(184 /* OpFOrdLessThan */, {t_v4bool, lt, v, zeros});
    const uint32_t any = spv.alloc_id();
    spv.emit_op(154 /* OpAny */, {t_bool, any, lt});
    const uint32_t r = spv.alloc_id();
    spv.emit_op(57 /* OpFunctionCall */, {t_void, r, demote_fn, any});
}

// 32-lane SIMD-group model (var_sg_lane): wave lane, lane within the cluster, first wave lane of the cluster.
uint32_t AirLowering::sg_wave_lane() {
    uint32_t id = spv.alloc_id();
    spv.emit_op(61 /* OpLoad */, {t_u32, id, var_sg_lane});
    return id;
}

uint32_t AirLowering::sg_and(uint32_t a, uint32_t mask) {
    uint32_t id = spv.alloc_id();
    spv.emit_op(199 /* OpBitwiseAnd */, {t_u32, id, a, spv.const_u32(mask)});
    return id;
}

// Ballot of `pred` restricted to this lane's 32-lane cluster (bit i = cluster lane i). The wave is 64 lanes (Turnip
// without double threadsize; sg_cluster_read relies on the same), so the word is x or y: a select of two constant
// extracts. OpVectorExtractDynamic (index lane >> 5) became a 4-way select over the whole uvec4 in NIR and kept
// all four ballot words live (cs:9e8b spills since v32).
uint32_t AirLowering::sg_ballot_word(uint32_t pred) {
    spv.add_capability(64 /* GroupNonUniformBallot */);
    const uint32_t t_v4u = spv.type_vector(t_u32, 4);
    uint32_t bal = spv.alloc_id();
    spv.emit_op(339 /* OpGroupNonUniformBallot */, {t_v4u, bal, spv.const_u32(3 /* Subgroup */), pred});
    uint32_t wx = spv.alloc_id(), wy = spv.alloc_id();
    spv.emit_op(81 /* OpCompositeExtract */, {t_u32, wx, bal, 0});
    spv.emit_op(81 /* OpCompositeExtract */, {t_u32, wy, bal, 1});
    uint32_t lo = spv.alloc_id();
    spv.emit_op(176 /* OpULessThan */, {t_bool, lo, sg_wave_lane(), spv.const_u32(32)});
    uint32_t w = spv.alloc_id();
    spv.emit_op(169 /* OpSelect */, {t_u32, w, lo, wx, wy});
    return w;
}

// Wave lane of the first active lane of this cluster.
uint32_t AirLowering::sg_first_lane() {
    uint32_t w = sg_ballot_word(spv.const_bool(true));
    uint32_t lsb = spv.alloc_id();
    spv.emit_op(12 /* OpExtInst */, {t_u32, lsb, glsl_ext, 73 /* FindILsb */, w});
    uint32_t r = spv.alloc_id();
    spv.emit_op(197 /* OpBitwiseOr */, {t_u32, r, sg_and(sg_wave_lane(), ~31u), lsb});
    return r;
}

// Lane-transfer op `op` (OpGroupNonUniformShuffle 345 / Broadcast 337 / ShuffleUp 347 / ShuffleDown 348) of a
// value of AIR type `air_t` (SPIR-V type `rt`) with lane / delta operand `src`. 8/16-bit and half operands are
// widened to 32 bits and 64-bit ones split into two words (no shaderSubgroupExtendedTypes).
// Also OpGroupNonUniformBroadcastFirst (338, `src` ignored: whole-wave first active lane).
uint32_t AirLowering::sg_xfer(uint16_t op, uint32_t val, uint32_t rt, uint32_t air_t, uint32_t src) {
    spv.add_capability((op == 337 || op == 338) ? 64u /* GroupNonUniformBallot */
                                 : (op == 345 ? 65u /* GroupNonUniformShuffle */ : 66u /* ...ShuffleRelative */));
    uint32_t elem_t = air_t, lanes = 1;
    if (elem_t < mod.types.size() && mod.types[elem_t].kind == AirType::Vector && !mod.types[elem_t].elems.empty()) {
        lanes = mod.types[elem_t].count;
        elem_t = mod.types[elem_t].elems[0];
    }
    const AirType* et = elem_t < mod.types.size() ? &mod.types[elem_t] : nullptr;
    const bool is_half = et && et->kind == AirType::Half;
    const bool narrow_int = et && et->kind == AirType::Int && et->bits > 1 && et->bits < 32;
    const bool wide64 = lanes == 1 && (rt == t_u64 || (et && et->kind == AirType::Int && et->bits == 64));
    uint32_t op_t = rt, op_val = val;
    if (is_half || narrow_int) {
        const uint32_t s32 = is_half ? t_f32 : t_u32;
        op_t = lanes > 1 ? spv.type_vector(s32, lanes) : s32;
        op_val = spv.alloc_id();
        spv.emit_op(is_half ? 115 /* OpFConvert */ : 113 /* OpUConvert */, {op_t, op_val, val});
    } else if (wide64) {
        op_t = spv.type_vector(t_u32, 2);
        op_val = spv.alloc_id();
        if (split_by_bitcast) {
            spv.emit_op(124 /* OpBitcast */, {op_t, op_val, val});
        } else {
            uint32_t lo = 0, hi = 0;
            split_u64(val, lo, hi);
            spv.emit_op(80 /* OpCompositeConstruct */, {op_t, op_val, lo, hi});
        }
    }
    uint32_t res = spv.alloc_id();
    if (op == 338) {
        spv.emit_op(op, {op_t, res, spv.const_u32(3 /* Subgroup */), op_val});
    } else {
        spv.emit_op(op, {op_t, res, spv.const_u32(3 /* Subgroup */), op_val, src});
    }
    if (op_t != rt) {
        uint32_t back = spv.alloc_id();
        spv.emit_op(wide64 ? 124 /* OpBitcast */ : (is_half ? 115 /* OpFConvert */ : 113 /* OpUConvert */),
                    {rt, back, res});
        res = back;
    }
    return res;
}

uint32_t AirLowering::sg_shuffle(uint32_t val, uint32_t rt, uint32_t air_t, uint32_t src) {
    return sg_xfer(345, val, rt, air_t, src);
}

uint32_t AirLowering::sg_ballot_vec(uint32_t pred) {
    spv.add_capability(64 /* GroupNonUniformBallot */);
    uint32_t bal = spv.alloc_id();
    spv.emit_op(339 /* OpGroupNonUniformBallot */, {spv.type_vector(t_u32, 4), bal, spv.const_u32(3), pred});
    return bal;
}

// Read `val` from cluster lane c0 (wave lane c0 & 31) in cluster 0 and from c1 (wave lane 32 | (c1 & 31)) in
// cluster 1, where c0 / c1 are wave-uniform. Turnip's shfl needs a wave-uniform index (ir3_nir_lower_shuffle):
// a per-cluster absolute index such as (lane & ~31) | first differs between the two clusters of a 64-wide wave,
// so the driver wraps it in a read-invocation loop. With that loop simd_broadcast_first cost cs:9e8b
// (waterfall loops over its light lists) 31-40 ms per frame in 0.1.76 instead of ~3 ms. Two broadcasts with
// uniform ids and a select stay loop-free.
uint32_t AirLowering::sg_cluster_read(uint32_t val, uint32_t rt, uint32_t air_t, uint32_t c0, uint32_t c1) {
    uint32_t id1 = spv.alloc_id();
    spv.emit_op(197 /* OpBitwiseOr */, {t_u32, id1, sg_and(c1, 31u), spv.const_u32(32)});
    const uint32_t v0 = sg_xfer(337 /* OpGroupNonUniformBroadcast */, val, rt, air_t, sg_and(c0, 31u));
    const uint32_t v1 = sg_xfer(337 /* OpGroupNonUniformBroadcast */, val, rt, air_t, id1);
    uint32_t in0 = spv.alloc_id();
    spv.emit_op(176 /* OpULessThan */, {t_bool, in0, sg_wave_lane(), spv.const_u32(32)});
    uint32_t r = spv.alloc_id();
    spv.emit_op(169 /* OpSelect */, {rt, r, in0, v0, v1});
    return r;
}

// Value of `val` in the first lane of each cluster whose bit is set in the wave ballot `bal` (uvec4).
uint32_t AirLowering::sg_read_first_of(uint32_t val, uint32_t rt, uint32_t air_t, uint32_t bal) {
    uint32_t w0 = spv.alloc_id(), w1 = spv.alloc_id(), f0 = spv.alloc_id(), f1 = spv.alloc_id();
    spv.emit_op(81 /* OpCompositeExtract */, {t_u32, w0, bal, 0});
    spv.emit_op(81 /* OpCompositeExtract */, {t_u32, w1, bal, 1});
    spv.emit_op(12 /* OpExtInst */, {t_u32, f0, glsl_ext, 73 /* FindILsb */, w0});
    spv.emit_op(12 /* OpExtInst */, {t_u32, f1, glsl_ext, 73 /* FindILsb */, w1});
    if (!subgroup_inactive_source_unsafe()) return sg_cluster_read(val, rt, air_t, f0, f1);
    // A cluster with no bit set gives FindILsb = -1, i.e. lane 31 / 63: a lane that is not running (it left the
    // loop). The value read from it is never used (no lane of that cluster is left to use it), and Turnip is
    // fine with that; Qualcomm's driver never finishes the dispatch (tools/qgl_probe wftest2: no thread reaches
    // the end; cs:cb1171c82ba1 lost the device on its first dispatch). There an empty cluster reads the other
    // cluster's first lane instead, which is running.
    const uint32_t a0 = sg_and(f0, 31u);
    uint32_t a1 = spv.alloc_id();
    spv.emit_op(197 /* OpBitwiseOr */, {t_u32, a1, sg_and(f1, 31u), spv.const_u32(32)});
    uint32_t e0 = spv.alloc_id(), e1 = spv.alloc_id(), id0 = spv.alloc_id(), id1 = spv.alloc_id();
    spv.emit_op(170 /* OpIEqual */, {t_bool, e0, w0, spv.const_u32(0)});
    spv.emit_op(170 /* OpIEqual */, {t_bool, e1, w1, spv.const_u32(0)});
    spv.emit_op(169 /* OpSelect */, {t_u32, id0, e0, a1, a0});
    spv.emit_op(169 /* OpSelect */, {t_u32, id1, e1, a0, a1});
    const uint32_t v0 = sg_xfer(337 /* OpGroupNonUniformBroadcast */, val, rt, air_t, id0);
    const uint32_t v1 = sg_xfer(337 /* OpGroupNonUniformBroadcast */, val, rt, air_t, id1);
    uint32_t in0 = spv.alloc_id(), r = spv.alloc_id();
    spv.emit_op(176 /* OpULessThan */, {t_bool, in0, sg_wave_lane(), spv.const_u32(32)});
    spv.emit_op(169 /* OpSelect */, {rt, r, in0, v0, v1});
    return r;
}

// simd_broadcast_first `bf` heads a waterfall (scalarization) loop:
//   H: r = simd_broadcast_first(v); c = icmp eq r, v; br c, T, L
//   L: phis + one integer icmp + br {H, exit}   (latch)
// where every other use of r is dominated by T, the H -> L edge carries each lane's loop state back to H
// unchanged, and the latch never exits on that edge (its continue condition is the loop's entry guard).
// A lane that does not match then retries with identical state, so for every lane the result is the same
// whichever lane's value is broadcast, as long as the first active lane matches itself. Such a broadcast may
// use the whole 64-wide wave (OpGroupNonUniformBroadcastFirst, wave-uniform result) instead of the 32-lane
// SIMD-group (two broadcasts + select, divergent result): with the divergent r, cs:9e8b's light-list loops
// lost their uniform loads (Turnip: 32 -> 48 registers, 6 -> 4 waves, ~240 spill instructions, 15.8 ms per
// frame in 0.1.78).
bool AirLowering::waterfall_bf(const AirInst& bf) {
    const uint32_t nb = mod.num_bbs;
    if (nb < 3 || bf.args.empty() || bf.val_idx == ~0u || bf.bb_idx >= nb) return false;
    const uint32_t r = bf.val_idx, v = bf.args[0], H = bf.bb_idx;
    std::vector<std::vector<uint32_t>> succ(nb), pred(nb);
    std::vector<int32_t> term(nb, -1);
    for (size_t ii = 0; ii < mod.insts.size(); ++ii) {
        const auto& ins = mod.insts[ii];
        if (ins.bb_idx >= nb) continue;
        auto add = [&](uint64_t t) {
            if (t < nb) {
                succ[ins.bb_idx].push_back(static_cast<uint32_t>(t));
                pred[t].push_back(ins.bb_idx);
            }
        };
        if (ins.rec_code == 11 /* BR */) {
            term[ins.bb_idx] = static_cast<int32_t>(ii);
            if (ins.args.size() == 1) add(ins.args[0]);
            else if (ins.args.size() >= 3) { add(ins.args[0]); add(ins.args[1]); }
        } else if (ins.rec_code == 12 /* SWITCH */) {
            term[ins.bb_idx] = static_cast<int32_t>(ii);
            if (ins.args.size() >= 2) add(ins.args[1]);
            for (const auto& c : ins.switch_cases) add(c.second);
        }
    }
    // Uses of r and of the compare.
    const AirInst* cmp = nullptr;
    std::vector<uint32_t> r_use_bbs;
    auto for_each_use = [&](const AirInst& ins, auto&& fn_use) {
        switch (ins.rec_code) {
            case 11: /* BR */ if (ins.args.size() >= 3) fn_use(static_cast<int64_t>(ins.args[2]), ins.bb_idx); break;
            case 12: /* SWITCH */ if (!ins.args.empty()) fn_use(static_cast<int64_t>(ins.args[0]), ins.bb_idx); break;
            case 16: /* PHI */ for (const auto& inc : ins.phi_incoming) fn_use(inc.first, inc.second); break;
            default: for (uint32_t a : ins.args) fn_use(static_cast<int64_t>(a), ins.bb_idx); break;
        }
    };
    for (const auto& ins : mod.insts) {
        if (&ins == &bf) continue;
        if (!cmp && ins.rec_code == 28 && ins.op_kind == 32 /* ICMP_EQ */ && ins.bb_idx == H &&
            ins.val_idx != ~0u && ins.args.size() >= 2 &&
            ((ins.args[0] == r && ins.args[1] == v) || (ins.args[0] == v && ins.args[1] == r))) {
            cmp = &ins;
            continue;
        }
        for_each_use(ins, [&](int64_t a, uint32_t ub) {
            if (a == static_cast<int64_t>(r)) r_use_bbs.push_back(ub);
        });
    }
    if (!cmp || v == r) return false;
    const uint32_t c = cmp->val_idx;
    const AirInst* hbr = nullptr;
    uint32_t c_uses = 0;
    for (const auto& ins : mod.insts) {
        for_each_use(ins, [&](int64_t a, uint32_t) {
            if (a == static_cast<int64_t>(c)) {
                ++c_uses;
                if (ins.rec_code == 11 && ins.bb_idx == H && ins.args.size() >= 3 && ins.args[2] == c) hbr = &ins;
            }
        });
    }
    if (c_uses != 1 || !hbr || term[H] < 0 || &mod.insts[static_cast<size_t>(term[H])] != hbr) return false;
    const uint32_t T = hbr->args[0], L = hbr->args[1];
    if (T >= nb || L >= nb || T == L || T == H || L == H) return false;
    auto reach = [&](uint32_t start, uint32_t avoid) {
        std::vector<uint8_t> vis(nb, 0);
        std::vector<uint32_t> q;
        if (start != avoid) { vis[start] = 1; q.push_back(start); }
        for (size_t qi = 0; qi < q.size(); ++qi) {
            for (uint32_t s : succ[q[qi]]) {
                if (s != avoid && !vis[s]) { vis[s] = 1; q.push_back(s); }
            }
        }
        return vis;
    };
    // Other uses of r: dominated by T (not reachable from the entry once T is removed).
    const std::vector<uint8_t> no_t = reach(0, T);
    for (uint32_t ub : r_use_bbs) {
        if (ub >= nb || no_t[ub]) return false;
    }
    // No other lane-set dependent operation in T's region (its active lanes differ from the SIMD-group model).
    for (const auto& ins : mod.insts) {
        if (ins.rec_code != 34 /* CALL */ || ins.bb_idx >= nb || no_t[ins.bb_idx]) continue;
        if (ins.callee_val_idx >= mod.values.size()) return false;
        const std::string& nm = mod.values[ins.callee_val_idx].name;
        if (nm.rfind("air.simd_", 0) == 0 || nm.rfind("air.quad_", 0) == 0 || nm.find("barrier") != std::string::npos) {
            return false;
        }
    }
    // Latch: only phis, one compare and the branch.
    for (const auto& ins : mod.insts) {
        if (ins.bb_idx != L) continue;
        if (ins.rec_code != 16 && ins.rec_code != 28 && ins.rec_code != 11) return false;
    }
    if (term[L] < 0) return false;
    const AirInst& lbr = mod.insts[static_cast<size_t>(term[L])];
    if (lbr.rec_code != 11) return false;
    const bool latch_cond = lbr.args.size() >= 3;
    if (latch_cond ? (lbr.args[0] != H && lbr.args[1] != H) || lbr.args[0] == lbr.args[1]
                   : (lbr.args.empty() || lbr.args[0] != H)) {
        return false;
    }
    // Natural loop of the back edge L -> H: H plus the blocks reaching L without passing H. Loop entries are
    // H's predecessors outside it (any other predecessor inside would be a second back edge).
    std::vector<uint8_t> from_h(nb, 0);
    {
        from_h[H] = 1;
        std::vector<uint32_t> q;
        if (!from_h[L]) { from_h[L] = 1; q.push_back(L); }
        for (size_t qi = 0; qi < q.size(); ++qi) {
            for (uint32_t p : pred[q[qi]]) {
                if (!from_h[p]) { from_h[p] = 1; q.push_back(p); }
            }
        }
    }
    std::vector<uint32_t> entries;
    bool has_latch_pred = false;
    for (uint32_t p : pred[H]) {
        if (p == L) { has_latch_pred = true; continue; }
        if (from_h[p]) return false;
        entries.push_back(p);
    }
    if (!has_latch_pred || entries.empty()) return false;
    auto incoming = [&](const AirInst& phi, uint32_t from_bb) -> int64_t {
        int64_t val = -1;
        for (const auto& inc : phi.phi_incoming) {
            if (inc.second != from_bb) continue;
            if (val >= 0 && val != inc.first) return -1;
            val = inc.first;
        }
        return val;
    };
    auto phi_in = [&](int64_t val, uint32_t bb) -> const AirInst* {
        const AirInst* d = val >= 0 ? def_of(static_cast<uint32_t>(val)) : nullptr;
        return d && d->rec_code == 16 && d->bb_idx == bb ? d : nullptr;
    };
    // Loop state is unchanged on H -> L: each H phi's latch value is itself or an L phi taking it back from H.
    for (const auto& ins : mod.insts) {
        if (ins.bb_idx != H || ins.rec_code != 16 || ins.val_idx == ~0u) continue;
        const int64_t q = incoming(ins, L);
        if (q < 0) return false;
        if (q == static_cast<int64_t>(ins.val_idx)) continue;
        const AirInst* lq = phi_in(q, L);
        if (!lq || incoming(*lq, H) != static_cast<int64_t>(ins.val_idx)) return false;
    }
    if (!latch_cond) return true;
    // The latch does not exit on H -> L: its continue condition, evaluated on the state H was entered with,
    // is the condition every entry edge took to reach H.
    const AirInst* lc = lbr.args[2] < mod.values.size() ? def_of(lbr.args[2]) : nullptr;
    if (!lc || lc->rec_code != 28 || lc->bb_idx != L || lc->args.size() < 2 || lc->op_kind < 32 || lc->op_kind > 41) {
        return false;
    }
    auto const_int = [&](uint32_t x, int64_t* out) {
        if (x >= mod.values.size()) return false;
        const AirValue& cv = mod.values[x];
        if (cv.kind != AirValue::Const || cv.is_undef || !cv.elems.empty() || !cv.data_words.empty()) return false;
        *out = cv.is_null ? 0 : cv.i_val;
        return true;
    };
    auto same_val = [&](uint32_t x, uint32_t y) {
        int64_t a = 0, b = 0;
        return x == y || (const_int(x, &a) && const_int(y, &b) && a == b);
    };
    struct Fact { uint32_t pred, a, b; };
    // Canonical form of "icmp pred a, b == taken".
    auto norm = [&](uint32_t p, uint32_t a, uint32_t b, bool taken) {
        static constexpr uint32_t kInv[10] = {33, 32, 37, 36, 35, 34, 41, 40, 39, 38};
        if (!taken) p = kInv[p - 32];
        if (p == 34 || p == 35 || p == 38 || p == 39) {  // UGT/UGE/SGT/SGE -> ULT/ULE/SLT/SLE swapped
            std::swap(a, b);
            p = p + 2;
        }
        int64_t k = 0;
        if (p == 36 /* ULT */ && const_int(a, &k) && k == 0) { p = 33; a = b; b = 0xFFFFFFFFu; }  // 0 < x: x != 0
        else if (p == 37 /* ULE */ && const_int(b, &k) && k == 0) { p = 32; b = 0xFFFFFFFFu; }   // x <= 0: x == 0
        else if (p == 32 || p == 33) {
            if (const_int(a, &k) && k == 0) std::swap(a, b);
            if (const_int(b, &k) && k == 0) b = 0xFFFFFFFFu;  // zero marker
        }
        return Fact{p, a, b};
    };
    auto same_fact = [&](const Fact& x, const Fact& y) {
        auto eq = [&](uint32_t s, uint32_t t) { return s == t || (s != 0xFFFFFFFFu && t != 0xFFFFFFFFu && same_val(s, t)); };
        return x.pred == y.pred && eq(x.a, y.a) && eq(x.b, y.b);
    };
    // Operand of the latch compare on the H -> L edge, then on an entry edge.
    auto on_h_edge = [&](uint32_t x, uint32_t* out) {
        if (const AirInst* lq = phi_in(x, L)) {
            const int64_t hv = incoming(*lq, H);
            if (hv < 0) return false;
            *out = static_cast<uint32_t>(hv);
            return true;
        }
        const AirInst* d = def_of(x);
        if (d && from_h[d->bb_idx] && !(d->rec_code == 16 && d->bb_idx == H)) return false;  // computed in the loop
        *out = x;
        return true;
    };
    uint32_t ha = 0, hb = 0;
    if (!on_h_edge(lc->args[0], &ha) || !on_h_edge(lc->args[1], &hb)) return false;
    const bool cont_true = lbr.args[0] == H;
    for (uint32_t p : entries) {
        auto on_entry = [&](uint32_t x) -> int64_t {
            if (const AirInst* hp = phi_in(x, H)) return incoming(*hp, p);
            return x;
        };
        const int64_t ea = on_entry(ha), eb = on_entry(hb);
        if (ea < 0 || eb < 0 || term[p] < 0) return false;
        // The guard is on the edge into H, or (CYP_WF_PREHEADER, 0.1.340) on the edge into an unconditional
        // preheader p whose only predecessor branches on it (cs:03cb: lightList != 0, then %2348 -> H).
        uint32_t target = H;
        const AirInst* pbr = &mod.insts[static_cast<size_t>(term[p])];
        if (pbr->rec_code == 11 && pbr->args.size() == 1 && pred[p].size() == 1 && (translator_env_switches() & 32u) &&
            term[pred[p][0]] >= 0 && pred[p][0] != p) {
            target = p;
            pbr = &mod.insts[static_cast<size_t>(term[pred[p][0]])];
        }
        if (pbr->rec_code != 11 || pbr->args.size() < 3 || pbr->args[0] == pbr->args[1]) return false;
        if (pbr->args[0] != target && pbr->args[1] != target) return false;
        const AirInst* g = pbr->args[2] < mod.values.size() ? def_of(pbr->args[2]) : nullptr;
        if (!g || g->rec_code != 28 || g->args.size() < 2 || g->op_kind < 32 || g->op_kind > 41) return false;
        const Fact need = norm(lc->op_kind, static_cast<uint32_t>(ea), static_cast<uint32_t>(eb), cont_true);
        const Fact have = norm(g->op_kind, g->args[0], g->args[1], pbr->args[0] == target);
        if (!same_fact(need, have)) return false;
    }
    return true;
}

// Scalar math, ray queries, barriers and other non-SIMD built-ins: air_lower_builtins_math.inl
#include "air_lower_builtins_math.inl"

// air.simd_or., air.simd_and., air.simd_xor., air.simd_max., air.simd_min., air.simd_sum., air.simd_any, air.simd_all
bool AirLowering::call_simd_reduce_vertex(const AirInst& inst, const std::string& cname) {
    if (!((cname.rfind("air.simd_or.", 0) == 0 || cname.rfind("air.simd_and.", 0) == 0 ||
        cname.rfind("air.simd_xor.", 0) == 0 || cname.rfind("air.simd_max.", 0) == 0 ||
        cname.rfind("air.simd_min.", 0) == 0 || cname.rfind("air.simd_sum.", 0) == 0 ||
        cname == "air.simd_any" || cname == "air.simd_all") &&
        !inst.args.empty() && inst.val_idx != ~0u && fn.stage == ShaderStage::Vertex)) {
        return false;
    }
    // Vertex stage: Adreno exposes no subgroup operations there, so every vertex invocation is
    // treated as a one-lane SIMD-group and the reduction over it is the value itself. The game's
    // vertex uses (vs:087fa3ce9f79 / vs:6b4f3350ece4) are scalarization loops,
    // `m = simd_or(own); while (m) { i = ctz(m); m &= m - 1; if (own & (1 << i)) ... }`, whose
    // result does not depend on the SIMD-group width (docs/workarounds.md section 10).
    mod.values[inst.val_idx].spv_id = get_val(inst.args[0]);
    mod.values[inst.val_idx].spv_type = map_type(inst.explicit_type);
    return true;
}

// CYP_QUAD_REDUCE (translator_env_switches bit 8): fragment stage, an idempotent scalar reduction, and no other
// SIMD-group / quad operation in the function than idempotent reductions and simd_is_helper_thread.
bool AirLowering::quad_reduce_ok(uint16_t op, uint32_t rt) {
    if (!(translator_env_switches() & 8u) || fn.stage != ShaderStage::Fragment) return false;
    if (op != 360 && op != 359 && op != 357 && op != 354 && op != 356 && op != 353 && op != 358 && op != 355) {
        return false;
    }
    if (rt != t_u32 && rt != t_f32 && rt != t_i32) return false;
    if (quad_reduce_fn_ok_ < 0) {
        bool ok = true;
        for (const auto& ins : mod.insts) {
            if (ins.rec_code != 34 /* CALL */ || ins.callee_val_idx >= mod.values.size()) continue;
            const std::string& n = mod.values[ins.callee_val_idx].name;
            if (n.rfind("air.simd_", 0) != 0 && n.rfind("air.quad_", 0) != 0) continue;
            if (n.rfind("air.simd_or.", 0) == 0 || n.rfind("air.simd_and.", 0) == 0 ||
                n.rfind("air.simd_max.", 0) == 0 || n.rfind("air.simd_min.", 0) == 0 ||
                n == "air.simd_is_helper_thread") {
                continue;
            }
            ok = false;
            break;
        }
        quad_reduce_fn_ok_ = ok ? 1 : 0;
    }
    return quad_reduce_fn_ok_ == 1;
}

// CYP_LANE_REDUCE (translator_env_switches bit 16): compute stage, an idempotent scalar reduction, no other SIMD-group
// / quad operation in the function than idempotent reductions, and no used lane / SIMD-group index built-in. Metal
// leaves SIMD-group membership undefined, so such a shader computes the same for a one-lane grouping; the index
// built-ins are excluded because a two-level reduction (`if (lane == 0) tg[sg] = simd_max(x)`) would lose lanes.
bool AirLowering::lane_reduce_ok(uint16_t op, uint32_t rt) {
    if (!(translator_env_switches() & 16u) || fn.stage != ShaderStage::Compute) return false;
    if (op != 360 && op != 359 && op != 357 && op != 354 && op != 356 && op != 353 && op != 358 && op != 355) {
        return false;
    }
    if (rt != t_u32 && rt != t_f32 && rt != t_i32) return false;
    if (lane_reduce_fn_ok_ < 0) {
        bool ok = true;
        for (const auto& pm : mod.param_meta) {
            if (pm.unused) continue;
            if (pm.semantic.find("simdgroup") != std::string::npos ||
                pm.semantic.find("quadgroup") != std::string::npos) {
                ok = false;
                break;
            }
        }
        for (const auto& ins : mod.insts) {
            if (!ok) break;
            if (ins.rec_code != 34 /* CALL */ || ins.callee_val_idx >= mod.values.size()) continue;
            const std::string& n = mod.values[ins.callee_val_idx].name;
            if (n.rfind("air.simd_", 0) != 0 && n.rfind("air.quad_", 0) != 0) continue;
            if (n.rfind("air.simd_or.", 0) == 0 || n.rfind("air.simd_and.", 0) == 0 ||
                n.rfind("air.simd_max.", 0) == 0 || n.rfind("air.simd_min.", 0) == 0) {
                continue;
            }
            ok = false;
        }
        lane_reduce_fn_ok_ = ok ? 1 : 0;
    }
    return lane_reduce_fn_ok_ == 1;
}

// air.simd_or., air.simd_and., air.simd_xor., air.simd_max., air.simd_min., air.simd_sum.
bool AirLowering::call_simd_reduce(const AirInst& inst, const std::string& cname) {
    if (!((cname.rfind("air.simd_or.", 0) == 0 || cname.rfind("air.simd_and.", 0) == 0 ||
        cname.rfind("air.simd_xor.", 0) == 0 || cname.rfind("air.simd_max.", 0) == 0 ||
        cname.rfind("air.simd_min.", 0) == 0 || cname.rfind("air.simd_sum.", 0) == 0) &&
        !inst.args.empty() && inst.val_idx != ~0u && fn.stage != ShaderStage::Vertex)) {
        return false;
    }
    // Subgroup reductions (fragment/compute only; Adreno lacks subgroup ops in vertex).
    bool is_f = cname.find(".f") != std::string::npos && cname.find(".u.") == std::string::npos &&
                cname.find(".s.") == std::string::npos;
    bool is_s = cname.find(".s.") != std::string::npos;
    uint16_t op = 0;
    if (cname.rfind("air.simd_or.", 0) == 0) op = 360;
    else if (cname.rfind("air.simd_and.", 0) == 0) op = 359;
    else if (cname.rfind("air.simd_xor.", 0) == 0) op = 361;
    else if (cname.rfind("air.simd_max.", 0) == 0) op = is_f ? 358 : (is_s ? 356 : 357);
    else if (cname.rfind("air.simd_min.", 0) == 0) op = is_f ? 355 : (is_s ? 353 : 354);
    else op = is_f ? 350 : 349;  // sum
    uint32_t rt = map_type(inst.explicit_type);
    if (lane_reduce_ok(op, rt)) {
        // CYP_LANE_REDUCE: one-lane SIMD-group, the reduction is the value itself (as call_simd_reduce_vertex).
        mod.values[inst.val_idx].spv_id = get_val(inst.args[0]);
        mod.values[inst.val_idx].spv_type = rt;
        return true;
    }
    spv.add_capability(61 /* GroupNonUniform */);
    uint32_t res = spv.alloc_id();
    const uint32_t val = get_val(inst.args[0]);
    // Identity of the reduction for the types the game reduces (u32 / i32 as u32, f32); 0 = none.
    uint32_t ident = 0;
    if (rt == t_u32 || rt == t_f32) {
        switch (op) {
            case 349: case 350: case 360: case 361: case 357: ident = spv.const_null(rt); break;
            case 359: case 354: ident = spv.const_u32(0xFFFFFFFFu); break;           // and, umin
            case 356: ident = spv.const_u32(0x80000000u); break;                     // smax
            case 353: ident = spv.const_u32(0x7FFFFFFFu); break;                     // smin
            case 358: ident = spv.const_f32(-std::numeric_limits<float>::infinity()); break;
            case 355: ident = spv.const_f32(std::numeric_limits<float>::infinity()); break;
            default: break;
        }
    }
    if (quad_reduce_ok(op, rt)) {
        // CYP_QUAD_REDUCE: the reduction over the pixel's 2x2 quad instead of its 32-lane SIMD-group. Metal leaves
        // the SIMD-group membership of fragments undefined, so a shader whose only SIMD-group operations are
        // idempotent reductions (or / and / min / max) gives the same pixels for any grouping, the quad included.
        // The game's use is a material-layer scalarization, `m = simd_or(own); if (popcount(m) < 2) fast; else
        // for each bit of m ...` (fs:8b3c / fs:51a4 / fs:7249): ir3 expands the clustered reduce into a broadcast
        // and four getone loops per pixel; two quad swaps keep the quad uniform for derivatives at a fraction.
        spv.add_capability(68 /* GroupNonUniformQuad */);
        uint32_t cur = val;
        for (uint32_t dir = 0; dir < 2; ++dir) {
            const uint32_t sw = spv.alloc_id();
            spv.emit_op(366 /* OpGroupNonUniformQuadSwap */, {rt, sw, spv.const_u32(3 /* Subgroup */), cur,
                                                               spv.const_u32(dir)});
            const uint32_t nx = (dir == 1) ? res : spv.alloc_id();
            uint16_t bop = 0;
            switch (op) {
                case 360: bop = 197; /* OpBitwiseOr */ break;
                case 359: bop = 199; /* OpBitwiseAnd */ break;
                default: break;
            }
            if (bop != 0) {
                spv.emit_op(bop, {rt, nx, cur, sw});
            } else {
                // umax 357 / umin 354 / smax 356 / smin 353 / fmax 358 / fmin 355 via compare + select.
                const uint32_t c = spv.alloc_id();
                uint16_t cmp = 0;
                switch (op) {
                    case 357: cmp = 172; /* OpUGreaterThan */ break;
                    case 354: cmp = 176; /* OpULessThan */ break;
                    case 356: cmp = 173; /* OpSGreaterThan */ break;
                    case 353: cmp = 177; /* OpSLessThan */ break;
                    case 358: cmp = 186; /* OpFOrdGreaterThan */ break;
                    default: cmp = 184; /* OpFOrdLessThan */ break;
                }
                spv.emit_op(cmp, {t_bool, c, cur, sw});
                spv.emit_op(169 /* OpSelect */, {rt, nx, c, cur, sw});
            }
            cur = nx;
        }
    } else if (subgroup_clustered_supported() || ident == 0) {
        // Reduction over the 32-lane SIMD-group (consecutive wave lanes), see var_sg_lane.
        spv.add_capability(67 /* GroupNonUniformClustered */);
        spv.emit_op(op, {rt, res, spv.const_u32(3 /* Subgroup */), 3 /* ClusteredReduce */, val,
                         spv.const_u32(32)});
    } else {
        // No clustered operations on this device (Qualcomm's driver; its compiler crashes on one):
        // the same result from two reductions over the whole 64-lane wave, each seeing the lanes of
        // one 32-lane cluster and the reduction's identity for the others, picked by the lane's own
        // cluster. Same two-cluster model as sg_cluster_read.
        spv.add_capability(63 /* GroupNonUniformArithmetic */);
        const uint32_t in0 = spv.alloc_id();
        spv.emit_op(176 /* OpULessThan */, {t_bool, in0, sg_wave_lane(), spv.const_u32(32)});
        const uint32_t m0 = spv.alloc_id(), m1 = spv.alloc_id();
        spv.emit_op(169 /* OpSelect */, {rt, m0, in0, val, ident});
        spv.emit_op(169 /* OpSelect */, {rt, m1, in0, ident, val});
        const uint32_t r0 = spv.alloc_id(), r1 = spv.alloc_id();
        spv.emit_op(op, {rt, r0, spv.const_u32(3 /* Subgroup */), 0 /* Reduce */, m0});
        spv.emit_op(op, {rt, r1, spv.const_u32(3 /* Subgroup */), 0 /* Reduce */, m1});
        spv.emit_op(169 /* OpSelect */, {rt, res, in0, r0, r1});
    }
    mod.values[inst.val_idx].spv_id = res;
    mod.values[inst.val_idx].spv_type = rt;
    return true;
}

// air.simd_ballot.
bool AirLowering::call_simd_ballot(const AirInst& inst, const std::string& cname) {
    if (!(cname.rfind("air.simd_ballot.", 0) == 0 && !inst.args.empty() && inst.val_idx != ~0u &&
        fn.stage != ShaderStage::Vertex)) {
        return false;
    }
    // Bit i = lane i of this lane's 32-lane SIMD-group (see var_sg_lane); a 64-bit simd_vote has
    // the same 32 bits zero-extended.
    uint32_t rt = map_type(inst.explicit_type);
    uint32_t res = sg_ballot_word(get_val(inst.args[0]));
    if (rt == t_u64) {
        uint32_t r64 = spv.alloc_id();
        spv.emit_op(113 /* OpUConvert */, {t_u64, r64, res});
        res = r64;
    } else if (rt != t_u32) {
        fail_reason = "Unsupported simd_ballot result type";
    }
    mod.values[inst.val_idx].spv_id = res;
    mod.values[inst.val_idx].spv_type = rt;
    return true;
}

// air.ctz., llvm.cttz.
bool AirLowering::call_ctz(const AirInst& inst, const std::string& cname) {
    if (!((cname.rfind("air.ctz.", 0) == 0 || cname.rfind("llvm.cttz.", 0) == 0) && !inst.args.empty() &&
        inst.val_idx != ~0u)) {
        return false;
    }
    // FindILsb returns -1 for 0, Metal ctz returns the bit width: select it explicitly.
    uint32_t rt = map_type(inst.explicit_type);
    uint32_t a = get_val(inst.args[0]);
    uint32_t lsb = spv.alloc_id();
    spv.emit_op(12 /* OpExtInst */, {rt, lsb, glsl_ext, 73 /* FindILsb */, a});
    if (rt == t_u32) {
        uint32_t is0 = spv.alloc_id();
        spv.emit_op(170 /* OpIEqual */, {t_bool, is0, a, spv.const_u32(0)});
        uint32_t res = spv.alloc_id();
        spv.emit_op(169 /* OpSelect */, {t_u32, res, is0, spv.const_u32(32), lsb});
        lsb = res;
    }
    mod.values[inst.val_idx].spv_id = lsb;
    mod.values[inst.val_idx].spv_type = rt;
    return true;
}

// llvm.ctpop.
bool AirLowering::call_llvm_ctpop(const AirInst& inst, const std::string& cname) {
    if (!(cname.rfind("llvm.ctpop.", 0) == 0 && !inst.args.empty() && inst.val_idx != ~0u)) return false;
    uint32_t rt = map_type(inst.explicit_type);
    uint32_t res = spv.alloc_id();
    spv.emit_op(205 /* OpBitCount */, {rt, res, get_val(inst.args[0])});
    mod.values[inst.val_idx].spv_id = res;
    mod.values[inst.val_idx].spv_type = rt;
    return true;
}

// air.simd_is_first
bool AirLowering::call_simd_is_first(const AirInst& inst, const std::string& cname) {
    if (!(cname == "air.simd_is_first" && inst.val_idx != ~0u && fn.stage != ShaderStage::Vertex &&
        var_sg_lane != 0)) {
        return false;
    }
    // Lowest active lane of the 32-lane SIMD-group.
    uint32_t res = spv.alloc_id();
    spv.emit_op(170 /* OpIEqual */, {t_bool, res, sg_wave_lane(), sg_first_lane()});
    mod.values[inst.val_idx].spv_id = res;
    mod.values[inst.val_idx].spv_type = t_bool;
    return true;
}

// llvm.abs.
bool AirLowering::call_llvm_abs(const AirInst& inst, const std::string& cname) {
    if (!(cname.rfind("llvm.abs.", 0) == 0 && !inst.args.empty() && inst.val_idx != ~0u)) return false;
    mod.values[inst.val_idx].spv_id = glsl1(inst, 5 /* SAbs */, get_val(inst.args[0]));
    mod.values[inst.val_idx].spv_type = map_type(inst.explicit_type);
    return true;
}

// air.popcount.
bool AirLowering::call_popcount(const AirInst& inst, const std::string& cname) {
    if (!(cname.rfind("air.popcount.", 0) == 0 && !inst.args.empty() && inst.val_idx != ~0u)) return false;
    uint32_t rt = map_type(inst.explicit_type);
    uint32_t res = spv.alloc_id();
    spv.emit_op(205 /* OpBitCount */, {rt, res, get_val(inst.args[0])});
    mod.values[inst.val_idx].spv_id = res;
    mod.values[inst.val_idx].spv_type = rt;
    return true;
}

// llvm.bitreverse.
bool AirLowering::call_llvm_bitreverse(const AirInst& inst, const std::string& cname) {
    if (!(cname.rfind("llvm.bitreverse.", 0) == 0 && !inst.args.empty() && inst.val_idx != ~0u &&
        map_type(inst.explicit_type) == t_u32)) {
        return false;
    }
    // Vulkan OpBitReverse is 32-bit only.
    uint32_t res = spv.alloc_id();
    spv.emit_op(204 /* OpBitReverse */, {t_u32, res, get_val(inst.args[0])});
    mod.values[inst.val_idx].spv_id = res;
    mod.values[inst.val_idx].spv_type = t_u32;
    return true;
}

// air.clz.
bool AirLowering::call_clz(const AirInst& inst, const std::string& cname) {
    if (!(cname.rfind("air.clz.", 0) == 0 && !inst.args.empty() && inst.val_idx != ~0u &&
        map_type(inst.explicit_type) == t_u32)) {
        return false;
    }
    // clz(x) = 31 - FindUMsb(x); FindUMsb(0) == -1 gives clz(0) == 32 as Metal requires.
    uint32_t msb = spv.alloc_id();
    spv.emit_op(12 /* OpExtInst */, {t_u32, msb, glsl_ext, 75 /* FindUMsb */, get_val(inst.args[0])});
    uint32_t res = spv.alloc_id();
    spv.emit_op(130 /* OpISub */, {t_u32, res, spv.const_u32(31), msb});
    mod.values[inst.val_idx].spv_id = res;
    mod.values[inst.val_idx].spv_type = t_u32;
    return true;
}

// air.simd_any, air.simd_all
bool AirLowering::call_simd_any_all(const AirInst& inst, const std::string& cname) {
    if (!((cname == "air.simd_any" || cname == "air.simd_all") && !inst.args.empty() &&
        inst.val_idx != ~0u && fn.stage != ShaderStage::Vertex && var_sg_lane != 0)) {
        return false;
    }
    // Over the 32-lane SIMD-group: any = some active lane set, all = no active lane clear.
    const bool any = cname == "air.simd_any";
    uint32_t p = get_val(inst.args[0]);
    if (!any) {
        uint32_t np = spv.alloc_id();
        spv.emit_op(168 /* OpLogicalNot */, {t_bool, np, p});
        p = np;
    }
    uint32_t w = sg_ballot_word(p);
    uint32_t res = spv.alloc_id();
    spv.emit_op(any ? 171 /* OpINotEqual */ : 170 /* OpIEqual */, {t_bool, res, w, spv.const_u32(0)});
    mod.values[inst.val_idx].spv_id = res;
    mod.values[inst.val_idx].spv_type = t_bool;
    return true;
}

// llvm.fshl.i32, llvm.fshr.i32
bool AirLowering::call_funnel_shift(const AirInst& inst, const std::string& cname) {
    if (!((cname.rfind("llvm.fshl.i32", 0) == 0 || cname.rfind("llvm.fshr.i32", 0) == 0) &&
        inst.args.size() >= 3 && inst.val_idx != ~0u)) {
        return false;
    }
    // Funnel shifts: fshl(a, b, s) = (a << s) | (b >> (32 - s)), s mod 32; s == 0 -> a.
    // (b >> 1) >> (31 - s) avoids the undefined shift by 32.
    const bool left = cname.rfind("llvm.fshl", 0) == 0;
    uint32_t a = get_val(inst.args[0]);
    uint32_t b = get_val(inst.args[1]);
    uint32_t s = spv.alloc_id();
    spv.emit_op(199 /* OpBitwiseAnd */, {t_u32, s, get_val(inst.args[2]), spv.const_u32(31)});
    uint32_t inv = spv.alloc_id();
    spv.emit_op(130 /* OpISub */, {t_u32, inv, spv.const_u32(31), s});
    uint32_t hi = spv.alloc_id(), lo = spv.alloc_id(), t1 = spv.alloc_id(), res = spv.alloc_id();
    if (left) {
        spv.emit_op(196 /* OpShiftLeftLogical */, {t_u32, hi, a, s});
        spv.emit_op(194 /* OpShiftRightLogical */, {t_u32, t1, b, spv.const_u32(1)});
        spv.emit_op(194 /* OpShiftRightLogical */, {t_u32, lo, t1, inv});
    } else {
        // fshr(a, b, s) = (b >> s) | (a << (32 - s)); s == 0 -> b.
        spv.emit_op(194 /* OpShiftRightLogical */, {t_u32, lo, b, s});
        spv.emit_op(196 /* OpShiftLeftLogical */, {t_u32, t1, a, spv.const_u32(1)});
        spv.emit_op(196 /* OpShiftLeftLogical */, {t_u32, hi, t1, inv});
    }
    spv.emit_op(197 /* OpBitwiseOr */, {t_u32, res, hi, lo});
    mod.values[inst.val_idx].spv_id = res;
    mod.values[inst.val_idx].spv_type = t_u32;
    return true;
}

// air.store.device_coherent.i32
bool AirLowering::call_store_coherent(const AirInst& inst, const std::string& cname) {
    if (!(cname.rfind("air.store.device_coherent.i32", 0) == 0 && inst.args.size() >= 2)) return false;
    // Coherent device store: a relaxed device-scope atomic store is visible to other workgroups.
    uint32_t pvi = inst.args[0], vvi = inst.args[1];
    if (!mod.values[pvi].is_physical_ptr && mod.values[vvi].is_physical_ptr) std::swap(pvi, vvi);
    uint32_t ptr_id = spv.alloc_id();
    spv.emit_op(120 /* OpConvertUToPtr */, {spv.type_pointer(kSpvStoragePhysicalStorageBuffer, t_u32), ptr_id,
                                            store_addr_of(pvi)});
    spv.emit_op(228 /* OpAtomicStore */, {ptr_id, spv.const_u32(1 /* Device */), spv.const_u32(0), get_val(vvi)});
    return true;
}

// air.load.device_coherent.i32
bool AirLowering::call_load_coherent(const AirInst& inst, const std::string& cname) {
    if (!(cname.rfind("air.load.device_coherent.i32", 0) == 0 && !inst.args.empty() && inst.val_idx != ~0u)) return false;
    uint32_t ptr_id = spv.alloc_id();
    spv.emit_op(120 /* OpConvertUToPtr */, {spv.type_pointer(kSpvStoragePhysicalStorageBuffer, t_u32), ptr_id,
                                            guard_addr(get_val(inst.args[0]))});
    uint32_t res = spv.alloc_id();
    spv.emit_op(227 /* OpAtomicLoad */, {t_u32, res, ptr_id, spv.const_u32(1 /* Device */), spv.const_u32(0)});
    mod.values[inst.val_idx].spv_id = res;
    mod.values[inst.val_idx].spv_type = t_u32;
    return true;
}

// air.simd_shuffle., air.simd_shuffle_xor., air.quad_shuffle_xor., air.simd_shuffle_up., air.simd_shuffle_down.
bool AirLowering::call_simd_shuffle(const AirInst& inst, const std::string& cname) {
    if (!((cname.rfind("air.simd_shuffle.", 0) == 0 || cname.rfind("air.simd_shuffle_xor.", 0) == 0 ||
        cname.rfind("air.quad_shuffle_xor.", 0) == 0 ||
        cname.rfind("air.simd_shuffle_up.", 0) == 0 || cname.rfind("air.simd_shuffle_down.", 0) == 0) &&
        inst.args.size() >= 2 && inst.val_idx != ~0u && fn.stage != ShaderStage::Vertex)) {
        return false;
    }
    // quad_shuffle_xor: a quad is 4 consecutive SIMD lanes, so lane ^ mask (mask < 4) is the
    // same subgroup-wide xor shuffle.
    uint16_t op = 345;  // OpGroupNonUniformShuffle
    if (cname.rfind("air.simd_shuffle_xor.", 0) == 0 || cname.rfind("air.quad_shuffle_xor.", 0) == 0) op = 346;
    else if (cname.rfind("air.simd_shuffle_up.", 0) == 0) op = 347;
    else if (cname.rfind("air.simd_shuffle_down.", 0) == 0) op = 348;
    spv.add_capability(61 /* GroupNonUniform */);
    spv.add_capability(op <= 346 ? 65 /* GroupNonUniformShuffle */ : 66 /* GroupNonUniformShuffleRelative */);
    // Lane/delta operand must be a 32-bit unsigned scalar (Metal passes ushort).
    uint32_t lane = get_val(inst.args[1]);
    uint32_t lane_t = mod.values[inst.args[1]].spv_type ? mod.values[inst.args[1]].spv_type
                                                       : map_type(mod.values[inst.args[1]].type_id);
    if (lane_t != t_u32) {
        uint32_t cv = spv.alloc_id();
        spv.emit_op(113 /* OpUConvert */, {t_u32, cv, lane});
        lane = cv;
    }
    uint32_t rt = map_type(inst.explicit_type);
    uint32_t res = 0;
    if (var_sg_lane != 0 && op != 346) {
        // 32-lane SIMD-group (see var_sg_lane): source lane inside this lane's cluster. Metal leaves
        // a source outside the group undefined; up/down keep the own value there.
        // Turnip's shfl needs a wave-uniform lane / delta (see sg_cluster_read): forms whose source
        // is uniform per cluster avoid absolute shuffles with a per-cluster index.
        const uint32_t wl = sg_wave_lane();
        const uint32_t x = get_val(inst.args[0]);
        // simd_shuffle(x, ctz(simd_ballot(p))) (irconverter's read-first-lane) -> ballot predicate.
        auto ballot_ctz_pred = [&](uint32_t vid) -> uint32_t {
            if (lp_inst_of_val.empty()) {
                lp_inst_of_val.assign(mod.values.size(), -1);
                for (size_t ii = 0; ii < mod.insts.size(); ++ii) {
                    const uint32_t d = mod.insts[ii].val_idx;
                    if (d != ~0u && d < lp_inst_of_val.size()) lp_inst_of_val[d] = static_cast<int32_t>(ii);
                }
            }
            auto def = [&](uint32_t v) -> const AirInst* {
                return v < lp_inst_of_val.size() && lp_inst_of_val[v] >= 0
                           ? &mod.insts[static_cast<size_t>(lp_inst_of_val[v])] : nullptr;
            };
            auto callee = [&](const AirInst* di) -> std::string {
                return di && di->rec_code == 34 && di->callee_val_idx < mod.values.size()
                           ? mod.values[di->callee_val_idx].name : std::string();
            };
            const AirInst* di = def(vid);
            while (di && di->rec_code == 3 /* CAST */ && !di->args.empty()) di = def(di->args[0]);
            const std::string cz = callee(di);
            if (cz.rfind("air.ctz.", 0) != 0 && cz.rfind("llvm.cttz.", 0) != 0) return 0;
            if (di->args.empty()) return 0;
            const AirInst* bi = def(di->args[0]);
            if (callee(bi).rfind("air.simd_ballot.", 0) != 0 || bi->args.empty()) return 0;
            return get_val(bi->args[0]);
        };
        const auto& lv = mod.values[inst.args[1]];
        uint32_t pred = 0;
        if (op == 345 && lv.kind == AirValue::Const) {
            // Constant cluster lane: the same uniform lane in both clusters.
            const uint32_t c = spv.const_u32(static_cast<uint32_t>(lv.u_val) & 31u);
            res = sg_cluster_read(x, rt, inst.explicit_type, c, c);
        } else if (op == 345 && (pred = ballot_ctz_pred(inst.args[1])) != 0) {
            res = sg_read_first_of(x, rt, inst.explicit_type, sg_ballot_vec(pred));
        } else if (op == 345) {  // simd_shuffle(x, lane), lane divergent: absolute shuffle
            uint32_t src = spv.alloc_id();
            spv.emit_op(197 /* OpBitwiseOr */, {t_u32, src, sg_and(wl, ~31u), sg_and(lane, 31u)});
            res = sg_shuffle(x, rt, inst.explicit_type, src);
        } else {
            // Relative shuffle by the (normally uniform) delta, then keep the own value where the
            // source lies outside this lane's cluster (Metal: undefined; up/down keep own value).
            const uint32_t cl = sg_and(wl, 31u);
            const uint32_t moved = sg_xfer(op, x, rt, inst.explicit_type, lane);
            uint32_t inside = spv.alloc_id();
            if (op == 347) {  // up: lane - delta
                spv.emit_op(174 /* OpUGreaterThanEqual */, {t_bool, inside, cl, lane});
            } else {  // down: lane + delta
                uint32_t cd = spv.alloc_id();
                spv.emit_op(128 /* OpIAdd */, {t_u32, cd, cl, lane});
                spv.emit_op(176 /* OpULessThan */, {t_bool, inside, cd, spv.const_u32(32)});
            }
            res = spv.alloc_id();
            spv.emit_op(169 /* OpSelect */, {rt, res, inside, moved, x});
        }
    } else {
        // xor with a mask < 32 stays inside the 32-lane cluster (quad masks are 1..3).
        uint32_t m = (op == 346) ? sg_and(lane, 31u) : lane;
        res = spv.alloc_id();
        spv.emit_op(op, {rt, res, spv.const_u32(3 /* Subgroup */), get_val(inst.args[0]), m});
    }
    mod.values[inst.val_idx].spv_id = res;
    mod.values[inst.val_idx].spv_type = rt;
    return true;
}

// CALL: the callee is a built-in function (the game's shaders call nothing else; ray tracing functions are
// inlined by rt_link). The first entry of kBuiltins that accepts the call lowers it.
void AirLowering::lower_call(const AirInst& inst) {
    if (inst.callee_val_idx >= mod.values.size()) return;
    const std::string& cname = mod.values[inst.callee_val_idx].name;
    for (const Builtin& b : kBuiltins) {
        if ((this->*b.lower)(inst, cname)) return;
    }
    {
        std::string sig;
        for (uint32_t a : inst.args) {
            const auto& av = mod.values[a];
            const AirType* at = av.type_id < mod.types.size() ? &mod.types[av.type_id] : nullptr;
            sig += " [k" + std::to_string(at ? static_cast<int>(at->kind) : -1) + " b" +
                   std::to_string(at ? at->bits : 0) + " n" + std::to_string(at ? at->count : 0);
            if (at && at->kind == AirType::Vector && !at->elems.empty() && at->elems[0] < mod.types.size()) {
                sig += " e" + std::to_string(static_cast<int>(mod.types[at->elems[0]].kind));
            }
            if (av.kind == AirValue::Const) sig += " c=" + std::to_string(av.u_val);
            sig += "]";
        }
        CYP_LOGD("AIR2SPV", "SIG %s ->%s", cname.c_str(), sig.c_str());
    }
    fail_reason = "Unsupported call " + cname + " (argc=" + std::to_string(inst.args.size()) + ")";
}

// SIMD-group lane variables and the discard (demote) helper.
void AirLowering::declare_subgroup_and_demote() {
    // Metal SIMD-groups are 32 lanes wide; Adreno waves are 64 or 128. Every air.simd_* / air.quad_* operation of a
    // fragment or compute shader runs on a 32-lane cluster of the wave (cluster = SubgroupLocalInvocationId >> 5,
    // lane = SubgroupLocalInvocationId & 31), and the simdgroup built-ins report that model. Without it a 32-bit
    // simd_ballot only covered lanes 0-31: the converter's read-first-lane pattern
    // `simd_shuffle(x, ctz(simd_ballot(!simd_is_helper_thread())))` (all 4273 ballots of the game) then read lane 32
    // of a wave whose first half was empty, i.e. an inactive lane (garbage per pixel on small/edge geometry).
    var_sg_lane = in_sg_lane;
    if (fn.stage != ShaderStage::Vertex) {
        bool uses_simd = false, uses_helper = false;
        for (const auto& ins : mod.insts) {
            if (ins.rec_code != 34 /* CALL */ || ins.callee_val_idx >= mod.values.size()) continue;
            const std::string& n = mod.values[ins.callee_val_idx].name;
            if (n.rfind("air.simd_", 0) == 0 || n.rfind("air.quad_", 0) == 0) uses_simd = true;
            if (n == "air.simd_is_helper_thread") uses_helper = true;
        }
        if (uses_simd && var_sg_lane == 0) {
            spv.add_capability(61 /* GroupNonUniform */);
            var_sg_lane = spv.add_variable(spv.type_pointer(kSpvStorageInput, t_u32), kSpvStorageInput);
            spv.add_decorate(var_sg_lane, kSpvDecBuiltIn, {41 /* SubgroupLocalInvocationId */});
            if (fn.stage == ShaderStage::Fragment) spv.add_decorate(var_sg_lane, 14 /* Flat */);
            iface_vars.push_back(var_sg_lane);
        }
        fs_helper_query = uses_helper && fn.stage == ShaderStage::Fragment;
    }
    if (fn.stage == ShaderStage::Fragment) {
        for (const auto& ins : mod.insts) {
            if (ins.rec_code == 34 /* CALL */ && ins.callee_val_idx < mod.values.size() &&
                mod.values[ins.callee_val_idx].name == "irconverter_discard") {
                demote_fn = spv.alloc_id();
                demote_fn_t = spv.type_function(t_void, {t_bool});
                break;
            }
        }
        if (demote_fn == 0 && in_clip_emul != 0) {  // emulated clip distances demote too
            demote_fn = spv.alloc_id();
            demote_fn_t = spv.type_function(t_void, {t_bool});
        }
    }
    if (demote_fn != 0 || fs_helper_query) {
        spv.add_extension("SPV_EXT_demote_to_helper_invocation");
        spv.add_capability(5379 /* DemoteToHelperInvocationEXT */);
    }
}

}  // namespace cyport::gfx::metal::air
