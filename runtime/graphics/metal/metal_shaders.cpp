#include "metal_shaders.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <system_error>
#include <mutex>
#include <unordered_map>
#include <unordered_set>

#if !defined(_WIN32)
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#include "../../core/logger.hpp"
#include "spirv_relaxed.hpp"

namespace cyport::gfx::metal {
namespace {

constexpr const char* kTag = "CYP_SHDR";
constexpr uint32_t kSpirvMagic = 0x07230203u;
constexpr uint32_t kBitcodeWrapperMagic = 0x0B17C0DEu;

size_t stage_index(ShaderStage stage) {
    switch (stage) {
        case ShaderStage::Vertex: return 0;
        case ShaderStage::Fragment: return 1;
        case ShaderStage::Compute: return 2;
        default: return 3;
    }
}

struct TranslationCounters {
    std::atomic<uint64_t> translated[4]{};
    std::atomic<uint64_t> fallback[4]{};
    std::atomic<uint64_t> passthrough{0};
    std::atomic<uint64_t> total{0};
    std::mutex reasons_mtx;
    std::unordered_map<std::string, uint64_t> reasons;
};

TranslationCounters& counters() {
    static TranslationCounters c;
    return c;
}

uint16_t read_u16(const uint8_t* p) {
    uint16_t v = 0;
    std::memcpy(&v, p, 2);
    return v;
}
uint32_t read_u32(const uint8_t* p) {
    uint32_t v = 0;
    std::memcpy(&v, p, 4);
    return v;
}
uint64_t read_u64(const uint8_t* p) {
    uint64_t v = 0;
    std::memcpy(&v, p, 8);
    return v;
}

// Minimal LLVM bitcode bitstream reader, metallib parsing and bitcode inspection: metal_shaders_bitcode.inl
#include "metal_shaders_bitcode.inl"

const char* shader_stage_tag(ShaderStage stage) {
    switch (stage) {
        case ShaderStage::Vertex: return "vs";
        case ShaderStage::Fragment: return "fs";
        case ShaderStage::Compute: return "cs";
        default: return "other";
    }
}

std::string shader_hash_hex(const MetallibFunction& fn, size_t bytes) {
    static constexpr char kHex[] = "0123456789abcdef";
    bytes = std::min(bytes, fn.hash.size());
    std::string out;
    out.reserve(bytes * 2);
    for (size_t i = 0; i < bytes; ++i) {
        out.push_back(kHex[fn.hash[i] >> 4]);
        out.push_back(kHex[fn.hash[i] & 0xF]);
    }
    return out;
}

void get_shader_translation_stats(ShaderTranslationStats& out, size_t max_reasons) {
    auto& c = counters();
    out = ShaderTranslationStats{};
    for (size_t i = 0; i < 4; ++i) {
        out.translated[i] = c.translated[i].load(std::memory_order_relaxed);
        out.fallback[i] = c.fallback[i].load(std::memory_order_relaxed);
    }
    out.passthrough = c.passthrough.load(std::memory_order_relaxed);
    {
        std::lock_guard lock(c.reasons_mtx);
        out.top_reasons.assign(c.reasons.begin(), c.reasons.end());
    }
    std::sort(out.top_reasons.begin(), out.top_reasons.end(),
              [](const auto& a, const auto& b) { return a.second != b.second ? a.second > b.second : a.first < b.first; });
    if (out.top_reasons.size() > max_reasons) out.top_reasons.resize(max_reasons);
}

uint64_t shader_translation_total() {
    return counters().total.load(std::memory_order_relaxed);
}

std::vector<uint32_t> build_debug_fullscreen_vs_spirv() {
    // pos = vec4(float((vid << 1) & 2) * 2 - 1, float(vid & 2) * 2 - 1, 0, 1)
    SpirvBuilder spv;
    spv.add_capability(1 /* Shader */);
    spv.set_memory_model(0 /* Logical */, 1 /* GLSL450 */);

    uint32_t t_void = spv.type_void();
    uint32_t t_i32 = spv.type_int(32, 1);
    uint32_t t_f32 = spv.type_float(32);
    uint32_t t_v4f32 = spv.type_vector(t_f32, 4);
    uint32_t t_fn = spv.type_function(t_void, {});
    uint32_t main_id = spv.alloc_id();

    uint32_t t_ptr_in_i32 = spv.type_pointer(1 /* Input */, t_i32);
    uint32_t var_vid = spv.add_variable(t_ptr_in_i32, 1);
    spv.add_decorate(var_vid, 11 /* BuiltIn */, {42 /* VertexIndex */});
    uint32_t t_ptr_out_v4 = spv.type_pointer(3 /* Output */, t_v4f32);
    uint32_t var_pos = spv.add_variable(t_ptr_out_v4, 3);
    spv.add_decorate(var_pos, 11 /* BuiltIn */, {0 /* Position */});
    spv.add_entry_point(0 /* Vertex */, main_id, "main", {var_vid, var_pos});

    uint32_t ci1 = spv.const_i32(1);
    uint32_t ci2 = spv.const_i32(2);
    uint32_t cf0 = spv.const_f32(0.0f);
    uint32_t cf1 = spv.const_f32(1.0f);
    uint32_t cf2 = spv.const_f32(2.0f);

    spv.begin_function(t_void, main_id, t_fn);
    spv.add_label();
    uint32_t vid = spv.alloc_id();
    spv.emit_op(61 /* OpLoad */, {t_i32, vid, var_vid});
    uint32_t shl = spv.alloc_id();
    spv.emit_op(196 /* OpShiftLeftLogical */, {t_i32, shl, vid, ci1});
    uint32_t ix = spv.alloc_id();
    spv.emit_op(199 /* OpBitwiseAnd */, {t_i32, ix, shl, ci2});
    uint32_t iy = spv.alloc_id();
    spv.emit_op(199 /* OpBitwiseAnd */, {t_i32, iy, vid, ci2});
    uint32_t fx = spv.alloc_id();
    spv.emit_op(111 /* OpConvertSToF */, {t_f32, fx, ix});
    uint32_t fy = spv.alloc_id();
    spv.emit_op(111 /* OpConvertSToF */, {t_f32, fy, iy});
    uint32_t x2 = spv.alloc_id();
    spv.emit_op(133 /* OpFMul */, {t_f32, x2, fx, cf2});
    uint32_t x = spv.alloc_id();
    spv.emit_op(131 /* OpFSub */, {t_f32, x, x2, cf1});
    uint32_t y2 = spv.alloc_id();
    spv.emit_op(133 /* OpFMul */, {t_f32, y2, fy, cf2});
    uint32_t y = spv.alloc_id();
    spv.emit_op(131 /* OpFSub */, {t_f32, y, y2, cf1});
    uint32_t pos = spv.alloc_id();
    spv.emit_op(80 /* OpCompositeConstruct */, {t_v4f32, pos, x, y, cf0, cf1});
    spv.emit_op(62 /* OpStore */, {var_pos, pos});
    spv.emit_op(253 /* OpReturn */, {});
    spv.end_function();
    return spv.finalize();
}

namespace {

bool translate_air_to_spirv_uncached(
    const MetallibFunction& fn,
    std::vector<uint32_t>& out_spirv,
    std::string& out_error,
    ShaderTranslateInfo& info) {
    auto& ctr = counters();
    const size_t si = stage_index(fn.stage);

    // Allow direct SPIR-V passthrough (magic 0x07230203) for pipeline validation tests
    if (fn.bitcode.size() >= 20 && (fn.bitcode.size() % 4) == 0 &&
        read_u32(fn.bitcode.data()) == kSpirvMagic) {
        out_spirv.resize(fn.bitcode.size() / 4);
        std::memcpy(out_spirv.data(), fn.bitcode.data(), fn.bitcode.size());
        info.passthrough = true;
        ctr.passthrough.fetch_add(1, std::memory_order_relaxed);
        ctr.total.fetch_add(1, std::memory_order_relaxed);
        return true;
    }

    BitcodeSummary summary;
    if (!inspect_llvm_bitcode(fn.bitcode.data(), fn.bitcode.size(), summary, out_error)) {
        return false;
    }

    CYP_LOGI(kTag, "AIR bitcode '%s' decoded: triple=%s, blocks=%u, recs=%u, fns=%u",
             fn.name.c_str(), summary.target_triple.c_str(),
             summary.block_count, summary.record_count, summary.function_blocks);

    std::string lower_err;
    if (lower_air_bitcode_to_spirv(fn, out_spirv, lower_err) && !out_spirv.empty()) {
        ctr.translated[si].fetch_add(1, std::memory_order_relaxed);
        ctr.total.fetch_add(1, std::memory_order_relaxed);
        return true;
    }
    if (lower_err.empty()) lower_err = "lowering produced empty module";
    info.fallback = true;
    info.reason = lower_err;
    uint64_t fb_n = ctr.fallback[si].fetch_add(1, std::memory_order_relaxed) + 1;
    ctr.total.fetch_add(1, std::memory_order_relaxed);
    {
        std::lock_guard lock(ctr.reasons_mtx);
        ++ctr.reasons[lower_err];
    }
    // One line per fallback function: name, stage, metallib hash and reason, so stubs can be
    // matched to dumped AIR/SPIR-V files and to PSO / swapchain draw logs.
    CYP_LOGW(kTag, "AIR->SPIR-V fallback %s#%llu (%s hash=%s recs=%u): %s",
             shader_stage_tag(fn.stage), static_cast<unsigned long long>(fb_n),
             fn.name.c_str(), shader_hash_hex(fn).c_str(), summary.record_count, lower_err.c_str());

    out_spirv = build_stub_spirv(fn.stage);
    return true;
}

}  // namespace

// Valid minimal stage SPIR-V used when a function cannot (or must not) run translated:
// vertex = degenerate position, fragment = magenta, compute = empty.
std::vector<uint32_t> build_stub_spirv(ShaderStage stage) {
    SpirvBuilder spv;
    spv.add_capability(1 /* Shader */);
    spv.import_ext_inst("GLSL.std.450");
    spv.set_memory_model(0 /* Logical */, 1 /* GLSL450 */);

    uint32_t t_void = spv.type_void();
    uint32_t t_f32 = spv.type_float(32);
    uint32_t t_v4f32 = spv.type_vector(t_f32, 4);
    uint32_t t_fn = spv.type_function(t_void, {});
    uint32_t main_id = spv.alloc_id();

    if (stage == ShaderStage::Vertex) {
        uint32_t t_ptr_out = spv.type_pointer(3 /* Output */, t_v4f32);
        uint32_t out_pos = spv.add_variable(t_ptr_out, 3);
        spv.add_decorate(out_pos, 11 /* BuiltIn */, {0 /* Position */});
        spv.add_entry_point(0 /* Vertex */, main_id, "main", {out_pos});
        spv.begin_function(t_void, main_id, t_fn);
        spv.add_label();
        uint32_t c0 = spv.const_f32(0.0f);
        uint32_t c1 = spv.const_f32(1.0f);
        uint32_t pos_val = spv.const_composite(t_v4f32, {c0, c0, c0, c1});
        spv.emit_op(62 /* OpStore */, {out_pos, pos_val});
        spv.emit_op(253 /* OpReturn */, {});
        spv.end_function();
    } else if (stage == ShaderStage::Fragment) {
        uint32_t t_ptr_out = spv.type_pointer(3 /* Output */, t_v4f32);
        uint32_t out_col = spv.add_variable(t_ptr_out, 3);
        spv.add_decorate(out_col, 30 /* Location */, {0});
        spv.add_entry_point(4 /* Fragment */, main_id, "main", {out_col});
        spv.add_execution_mode(main_id, 7 /* OriginUpperLeft */);
        spv.begin_function(t_void, main_id, t_fn);
        spv.add_label();
        uint32_t c1 = spv.const_f32(1.0f);
        uint32_t c0 = spv.const_f32(0.0f);
        uint32_t col_val = spv.const_composite(t_v4f32, {c1, c0, c1, c1});
        spv.emit_op(62 /* OpStore */, {out_col, col_val});
        spv.emit_op(253 /* OpReturn */, {});
        spv.end_function();
    } else {
        spv.add_entry_point(5 /* GLCompute */, main_id, "main", {});
        spv.add_execution_mode(main_id, 17 /* LocalSize */, {1, 1, 1});
        spv.begin_function(t_void, main_id, t_fn);
        spv.add_label();
        spv.emit_op(253 /* OpReturn */, {});
        spv.end_function();
    }
    return spv.finalize();
}

// The engine's runtime-compiled buffer helpers (newLibraryWithSource, Metal source embedded in the game
// binary). Byte-granular, one thread / vertex per byte:
//   ClearBufferCompute(device uchar* Buffer [[buffer(30)]], constant uint* Infos [[buffer(29)]], tid):
//       if (tid < Infos[0]) Buffer[tid] = Infos[1];
//   ClearBufferRender (vertex, constant uchar* Infos): same with Infos[0] / Infos[1] read as bytes.
//   CopyBufferCompute / CopyBufferRender(device uchar* Src [[buffer(30)]], device uchar* Dst [[buffer(29)]],
//       constant uint* Size [[buffer(28)]], tid): if (tid < Size[0]) Dst[tid] = Src[tid];
// Buffers arrive as BDA addresses in StageArgs.buffers[] (push-constant member 0 = vertex, 2 = compute).
// Byte writes are word atomics (AND-clear + OR-set) so neighbouring bytes written by other invocations
// are never lost and no 8-bit storage feature is needed.
std::vector<uint32_t> build_buffer_util_spirv(const std::string& name) {
    const bool is_copy = name == "CopyBufferCompute" || name == "CopyBufferRender";
    const bool is_clear = name == "ClearBufferCompute" || name == "ClearBufferRender";
    if (!is_copy && !is_clear) return {};
    const bool is_vs = name.find("Render") != std::string::npos;

    SpirvBuilder spv(5348 /* PhysicalStorageBuffer64 */, 0x00010500u);
    spv.add_capability(1 /* Shader */);
    spv.add_capability(11 /* Int64 */);
    spv.add_capability(5347 /* PhysicalStorageBufferAddresses */);
    spv.set_memory_model(5348 /* PhysicalStorageBuffer64 */, 1 /* GLSL450 */);

    const uint32_t t_void = spv.type_void();
    const uint32_t t_bool = spv.type_bool();
    const uint32_t t_u32 = spv.type_int(32, 0);
    const uint32_t t_u64 = spv.type_int(64, 0);
    const uint32_t t_v3u32 = spv.type_vector(t_u32, 3);
    const uint32_t t_f32 = spv.type_float(32);
    const uint32_t t_v4f32 = spv.type_vector(t_f32, 4);
    const uint32_t t_fn = spv.type_function(t_void, {});
    const uint32_t t_pc = spv.type_struct({t_u64, t_u64, t_u64, t_u64, t_u64});
    spv.add_decorate(t_pc, 2 /* Block */);
    for (uint32_t m = 0; m < 5; ++m) spv.add_member_decorate(t_pc, m, 35 /* Offset */, {m * 8});
    const uint32_t var_pc = spv.add_variable(spv.type_pointer(9 /* PushConstant */, t_pc), 9);
    const uint32_t p_u32 = spv.type_pointer(5349 /* PhysicalStorageBuffer */, t_u32);
    const uint32_t p_u64 = spv.type_pointer(5349, t_u64);

    std::vector<uint32_t> iface{var_pc};
    uint32_t in_id = 0, out_pos = 0;
    if (is_vs) {
        in_id = spv.add_variable(spv.type_pointer(1 /* Input */, t_u32), 1);
        spv.add_decorate(in_id, 11 /* BuiltIn */, {42 /* VertexIndex */});
        out_pos = spv.add_variable(spv.type_pointer(3 /* Output */, t_v4f32), 3);
        spv.add_decorate(out_pos, 11 /* BuiltIn */, {0 /* Position */});
        iface.push_back(in_id);
        iface.push_back(out_pos);
    } else {
        in_id = spv.add_variable(spv.type_pointer(1 /* Input */, t_v3u32), 1);
        spv.add_decorate(in_id, 11 /* BuiltIn */, {28 /* GlobalInvocationId */});
        iface.push_back(in_id);
        // Workgroup size from SpecIds 0..2 (the runtime specializes per threadsPerThreadgroup).
        const uint32_t sx = spv.spec_const_u32(t_u32, 64, 0);
        const uint32_t sy = spv.spec_const_u32(t_u32, 1, 1);
        const uint32_t sz = spv.spec_const_u32(t_u32, 1, 2);
        const uint32_t wg = spv.spec_const_composite(t_v3u32, {sx, sy, sz});
        spv.add_decorate(wg, 11 /* BuiltIn */, {25 /* WorkgroupSize */});
    }
    const uint32_t main_id = spv.alloc_id();
    spv.add_entry_point(is_vs ? 0u : 5u, main_id, "main", iface);
    spv.begin_function(t_void, main_id, t_fn);
    spv.add_label();

    auto op2 = [&](uint16_t opc, uint32_t ty, uint32_t a, uint32_t b) {
        const uint32_t r = spv.alloc_id();
        spv.emit_op(opc, {ty, r, a, b});
        return r;
    };
    auto load_at = [&](uint32_t ty, uint32_t ptr_ty, uint32_t align, uint32_t addr) {
        const uint32_t p = spv.alloc_id();
        spv.emit_op(120 /* OpConvertUToPtr */, {ptr_ty, p, addr});
        const uint32_t r = spv.alloc_id();
        spv.emit_op(61 /* OpLoad */, {ty, r, p, 0x2 /* Aligned */, align});
        return r;
    };
    if (is_vs) {
        const uint32_t c0 = spv.const_f32(0.0f), c1 = spv.const_f32(1.0f);
        spv.emit_op(62 /* OpStore */, {out_pos, spv.const_composite(t_v4f32, {c0, c0, c0, c1})});
    }
    const uint32_t pcp = spv.alloc_id();
    spv.emit_op(65 /* OpAccessChain */, {spv.type_pointer(9, t_u64), pcp, var_pc, spv.const_u32(is_vs ? 0u : 2u)});
    const uint32_t args = spv.alloc_id();
    spv.emit_op(61 /* OpLoad */, {t_u64, args, pcp});
    uint32_t tid = 0;
    if (is_vs) {
        tid = spv.alloc_id();
        spv.emit_op(61 /* OpLoad */, {t_u32, tid, in_id});
    } else {
        const uint32_t gid = spv.alloc_id();
        spv.emit_op(61 /* OpLoad */, {t_v3u32, gid, in_id});
        tid = spv.alloc_id();
        spv.emit_op(81 /* OpCompositeExtract */, {t_u32, tid, gid, 0});
    }
    auto buf_addr = [&](uint32_t idx) {
        return load_at(t_u64, p_u64, 8, op2(128 /* OpIAdd */, t_u64, args, spv.const_u64(8ull * idx)));
    };
    const uint32_t b30 = buf_addr(30), b29 = buf_addr(29);
    uint32_t src = 0, dst = 0, count = 0, value = 0, ok = 0;
    auto nonzero = [&](uint32_t a) { return op2(171 /* OpINotEqual */, t_bool, a, spv.const_u64(0)); };
    if (is_copy) {
        const uint32_t b28 = buf_addr(28);
        src = b30;
        dst = b29;
        ok = op2(167 /* OpLogicalAnd */, t_bool, op2(167, t_bool, nonzero(src), nonzero(dst)), nonzero(b28));
        // Reading the size only when its buffer is bound: select a harmless address otherwise.
        const uint32_t size_addr = spv.alloc_id();
        spv.emit_op(169 /* OpSelect */, {t_u64, size_addr, nonzero(b28), b28, args});
        const uint32_t sz = load_at(t_u32, p_u32, 4, size_addr);
        count = sz;
    } else {
        dst = b30;
        ok = op2(167, t_bool, nonzero(dst), nonzero(b29));
        const uint32_t info_addr = spv.alloc_id();
        spv.emit_op(169 /* OpSelect */, {t_u64, info_addr, nonzero(b29), b29, args});
        if (is_vs) {
            // constant uchar* Infos: the binding offset need not be 4-aligned, so read each byte from
            // its containing aligned word.
            auto read_byte = [&](uint32_t addr) {
                const uint32_t wa = op2(199 /* OpBitwiseAnd */, t_u64, addr, spv.const_u64(~3ull));
                const uint32_t a32 = spv.alloc_id();
                spv.emit_op(113 /* OpUConvert */, {t_u32, a32, addr});
                const uint32_t sh = op2(132 /* OpIMul */, t_u32, op2(199, t_u32, a32, spv.const_u32(3)), spv.const_u32(8));
                const uint32_t w = load_at(t_u32, p_u32, 4, wa);
                return op2(199, t_u32, op2(194 /* OpShiftRightLogical */, t_u32, w, sh), spv.const_u32(0xFF));
            };
            count = read_byte(info_addr);
            value = read_byte(op2(128 /* OpIAdd */, t_u64, info_addr, spv.const_u64(1)));
        } else {
            const uint32_t w0 = load_at(t_u32, p_u32, 4, info_addr);
            count = w0;
            const uint32_t w1 = load_at(t_u32, p_u32, 4, op2(128, t_u64, info_addr, spv.const_u64(4)));
            value = op2(199, t_u32, w1, spv.const_u32(0xFF));
        }
    }
    const uint32_t run = op2(167, t_bool, ok, op2(176 /* OpULessThan */, t_bool, tid, count));
    const uint32_t body = spv.alloc_id(), done = spv.alloc_id();
    spv.emit_op(247 /* OpSelectionMerge */, {done, 0});
    spv.emit_op(250 /* OpBranchConditional */, {run, body, done});
    spv.add_label_id(body);
    const uint32_t tid64 = spv.alloc_id();
    spv.emit_op(113 /* OpUConvert */, {t_u64, tid64, tid});
    auto word_and_shift = [&](uint32_t base, uint32_t& word_addr, uint32_t& shift) {
        const uint32_t a = op2(128, t_u64, base, tid64);
        word_addr = op2(199, t_u64, a, spv.const_u64(~3ull));
        const uint32_t a32 = spv.alloc_id();
        spv.emit_op(113 /* OpUConvert */, {t_u32, a32, a});
        shift = op2(132 /* OpIMul */, t_u32, op2(199, t_u32, a32, spv.const_u32(3)), spv.const_u32(8));
    };
    uint32_t byte = value;
    if (is_copy) {
        uint32_t sw_addr = 0, ssh = 0;
        word_and_shift(src, sw_addr, ssh);
        const uint32_t sw = load_at(t_u32, p_u32, 4, sw_addr);
        byte = op2(199, t_u32, op2(194, t_u32, sw, ssh), spv.const_u32(0xFF));
    }
    uint32_t dw_addr = 0, dsh = 0;
    word_and_shift(dst, dw_addr, dsh);
    const uint32_t dptr = spv.alloc_id();
    spv.emit_op(120 /* OpConvertUToPtr */, {p_u32, dptr, dw_addr});
    const uint32_t mask = op2(196 /* OpShiftLeftLogical */, t_u32, spv.const_u32(0xFF), dsh);
    const uint32_t keep = spv.alloc_id();
    spv.emit_op(200 /* OpNot */, {t_u32, keep, mask});
    const uint32_t bits = op2(196, t_u32, byte, dsh);
    const uint32_t r1 = spv.alloc_id(), r2 = spv.alloc_id();
    spv.emit_op(240 /* OpAtomicAnd */, {t_u32, r1, dptr, spv.const_u32(1 /* Device */), spv.const_u32(0), keep});
    spv.emit_op(241 /* OpAtomicOr */, {t_u32, r2, dptr, spv.const_u32(1 /* Device */), spv.const_u32(0), bits});
    spv.emit_op(249 /* OpBranch */, {done});
    spv.add_label_id(done);
    spv.emit_op(253 /* OpReturn */, {});
    spv.end_function();
    return spv.finalize();
}

// Versioned on-disk SPIR-V cache, GPU fault denylist and file hashing: metal_shaders_cache.inl
#include "metal_shaders_cache.inl"

bool read_cached_spirv(const std::string& path, std::vector<uint32_t>& out_spirv) {
    FILE* f = path.empty() ? nullptr : std::fopen(path.c_str(), "rb");
    if (!f) return false;
    DiskCacheHeader h{};
    bool ok = std::fread(&h, sizeof(h), 1, f) == 1 && h.magic == kDiskCacheMagic &&
              h.version == kShaderCacheVersion && h.spirv_words >= 5 && h.spirv_words < (64u << 20) &&
              h.reason_len < 4096;
    std::vector<uint32_t> words;
    if (ok) {
        words.resize(h.spirv_words);
        ok = std::fseek(f, static_cast<long>(h.reason_len), SEEK_CUR) == 0 &&
             std::fread(words.data(), 4, h.spirv_words, f) == h.spirv_words && words[0] == kSpirvMagic &&
             fnv1a(0xcbf29ce484222325ULL, words.data(), words.size() * 4) == h.spirv_hash;
    }
    std::fclose(f);
    if (ok) out_spirv = std::move(words);
    return ok;
}

std::string init_shader_disk_cache(const std::string& root_dir, const std::string& driver_tag) {
    namespace fs = std::filesystem;
    if (root_dir.empty()) return {};
    std::error_code ec;
    const std::string cur_name = "v" + std::to_string(kShaderCacheVersion);
    const fs::path root(root_dir);
    fs::create_directories(root / cur_name, ec);
    if (ec) {
        CYP_LOGW(kTag, "Shader cache disabled: cannot create %s (%s)",
                 (root / cur_name).string().c_str(), ec.message().c_str());
        return {};
    }
    // Drop caches written by other translator versions.
    for (const auto& ent : fs::directory_iterator(root, ec)) {
        const std::string n = ent.path().filename().string();
        if (n == cur_name || n.size() < 2 || n[0] != 'v' ||
            !std::all_of(n.begin() + 1, n.end(), [](char c) { return c >= '0' && c <= '9'; })) {
            continue;
        }
        // Keep the GPU-fault deny list of the previous version: shaders that faulted because of bad game
        // data (wild pointers), not because of the translator, would otherwise crash the next run again.
        // Delete <root>/v<N>/gpu_faults.txt by hand to retry them.
        const fs::path old_faults = ent.path() / std::string(kGpuFaultFile).substr(1);
        const fs::path new_faults = root / cur_name / std::string(kGpuFaultFile).substr(1);
        std::error_code cp_ec;
        const uint32_t old_ver = static_cast<uint32_t>(std::strtoul(n.c_str() + 1, nullptr, 10));
        if (old_ver >= kGpuFaultCarryFromVersion && fs::exists(old_faults, cp_ec) && !fs::exists(new_faults, cp_ec)) {
            fs::copy_file(old_faults, new_faults, cp_ec);
            CYP_LOGI(kTag, "Shader cache: kept GPU-fault list from %s%s", n.c_str(), cp_ec ? " [copy failed]" : "");
        }
        std::error_code rm_ec;
        auto removed = fs::remove_all(ent.path(), rm_ec);
        CYP_LOGI(kTag, "Shader cache: removed stale version dir %s (%llu files)%s", n.c_str(),
                 static_cast<unsigned long long>(removed == static_cast<std::uintmax_t>(-1) ? 0 : removed),
                 rm_ec ? " [error]" : "");
    }
    size_t existing = 0;
    for (const auto& ent : fs::directory_iterator(root / cur_name, ec)) {
        if (ent.path().extension() == ".spv") ++existing;
    }
    const std::string dir = (root / cur_name).string();
    std::unordered_set<std::string> deny;
    std::unordered_map<std::string, uint32_t> strikes;
    std::unordered_map<std::string, std::string> last_context;
    if (FILE* f = std::fopen((dir + kGpuFaultFile).c_str(), "r")) {
        char line[512];
        std::vector<std::string> kept;
        size_t dropped = 0;
        while (std::fgets(line, sizeof(line), f)) {
            std::string tag(line, std::strcspn(line, " \r\n"));
            if (tag.size() != 15 || tag[2] != ':') continue;
            // "<tag> e<epoch> <context>": entries from an older retry epoch are given another chance.
            uint32_t epoch = 0;
            const char* rest = line + tag.size();
            if (rest[0] == ' ' && rest[1] == 'e') epoch = static_cast<uint32_t>(std::strtoul(rest + 2, nullptr, 10));
            if (epoch < kGpuFaultRetryEpoch) {
                CYP_LOGW(kTag, "Shader %s: GPU-fault entry from retry epoch %u (< %u) dropped, it runs for real again",
                         tag.c_str(), epoch, kGpuFaultRetryEpoch);
                ++dropped;
                continue;
            }
            // "d=<driver>": the entry counts only on the driver it was recorded on. A shader that faulted on one
            // driver because of that driver's defect ran as a stub on every other driver too (0.1.120: the light-
            // list shader blamed on Qualcomm's driver was a stub on Turnip). Entries without the field are older
            // than this and of unknown origin: dropped.
            const char* drv = std::strstr(rest, " d=");
            if (!drv) {
                CYP_LOGW(kTag, "Shader %s: GPU-fault entry without a driver dropped, it runs for real again",
                         tag.c_str());
                ++dropped;
                continue;
            }
            kept.emplace_back(line);
            const size_t drv_len = std::strcspn(drv + 3, " \r\n");
            if (std::string(drv + 3, drv_len) != driver_tag) continue;
            const char* ctx = drv + 3 + drv_len;
            while (*ctx == ' ') ++ctx;
            last_context[tag] = std::string(ctx, std::strcspn(ctx, "\r\n"));
            ++strikes[tag];
        }
        std::fclose(f);
        if (dropped) {
            if (FILE* w = std::fopen((dir + kGpuFaultFile).c_str(), "w")) {
                for (const std::string& l : kept) std::fputs(l.c_str(), w);
                std::fclose(w);
            }
        }
    }
    for (const auto& [tag, n] : strikes) {
        if (n >= kGpuFaultStrikes) {
            CYP_LOGW(kTag, "Shader %s runs as a STUB: %u GPU faults were blamed on it with this driver -- the picture "
                     "is incomplete; the launcher lists and resets %s%s (last fault: %s)", tag.c_str(), n,
                     dir.c_str(), kGpuFaultFile, last_context[tag].c_str());
            deny.insert(tag);
        } else {
            CYP_LOGW(kTag, "Shader %s was blamed for %u GPU fault(s) with this driver: it runs for real, a stub only "
                     "after %u (last fault: %s)", tag.c_str(), n, kGpuFaultStrikes, last_context[tag].c_str());
        }
    }
    g_gpu_fault_stubs.store(static_cast<uint32_t>(deny.size()), std::memory_order_relaxed);
    {
        std::lock_guard lock(g_disk_cache_mtx);
        g_disk_cache_dir = dir;
        g_gpu_fault_deny = std::move(deny);
        g_gpu_fault_strikes = std::move(strikes);
        g_gpu_fault_driver = driver_tag;
    }
    CYP_LOGI(kTag, "Shader cache v%u at %s (%zu cached modules)", kShaderCacheVersion, dir.c_str(), existing);
    return dir;
}

uint32_t record_gpu_fault_shader(const std::string& tag, const std::string& context) {
    if (tag.size() != 15 || tag[2] != ':') return 0;
    std::lock_guard lock(g_disk_cache_mtx);
    if (g_disk_cache_dir.empty() || g_gpu_fault_deny.count(tag) != 0 ||
        !g_gpu_fault_blamed_this_run.insert(tag).second) {
        return 0;
    }
    FILE* f = std::fopen((g_disk_cache_dir + kGpuFaultFile).c_str(), "a");
    if (!f) return 0;
    std::fprintf(f, "%s e%u d=%s %s\n", tag.c_str(), kGpuFaultRetryEpoch, g_gpu_fault_driver.c_str(), context.c_str());
    std::fclose(f);
    return ++g_gpu_fault_strikes[tag];
}

uint32_t add_forced_stub_shaders(const std::string& words) {
    uint32_t n = 0;
    std::lock_guard lock(g_disk_cache_mtx);
    for (size_t i = 0; i < words.size();) {
        const size_t b = words.find_first_not_of(" \t\r\n,", i);
        if (b == std::string::npos) break;
        const size_t e = std::min(words.find_first_of(" \t\r\n,", b), words.size());
        const std::string tag = words.substr(b, e - b);
        i = e;
        if (tag.size() != 15 || tag[2] != ':') continue;
        if (g_gpu_fault_deny.insert(tag).second) {
            ++n;
            CYP_LOGW(kTag, "Shader %s runs as a STUB this run (marker cyport_stub_shaders, diagnostic)", tag.c_str());
        }
    }
    g_gpu_fault_stubs.fetch_add(n, std::memory_order_relaxed);
    return n;
}

uint32_t gpu_fault_stub_count() { return g_gpu_fault_stubs.load(std::memory_order_relaxed); }

void get_shader_disk_cache_stats(uint64_t& hits, uint64_t& stores) {
    hits = g_disk_cache_hits.load(std::memory_order_relaxed);
    stores = g_disk_cache_stores.load(std::memory_order_relaxed);
}

void set_subgroup_clustered_supported(bool supported) {
    g_subgroup_clustered.store(supported, std::memory_order_relaxed);
}

bool subgroup_clustered_supported() { return g_subgroup_clustered.load(std::memory_order_relaxed); }

void set_u64_split_by_bitcast_ok(bool ok) { g_u64_bitcast_split.store(ok, std::memory_order_relaxed); }

bool u64_split_by_bitcast_ok() { return g_u64_bitcast_split.load(std::memory_order_relaxed); }

void set_wild_addr_limit_hi(uint32_t hi) { g_wild_addr_hi.store(hi ? hi : 256u, std::memory_order_relaxed); }

uint32_t wild_addr_limit_hi() { return g_wild_addr_hi.load(std::memory_order_relaxed); }

void set_subgroup_inactive_source_unsafe(bool unsafe) {
    g_sg_inactive_unsafe.store(unsafe, std::memory_order_relaxed);
}

bool subgroup_inactive_source_unsafe() { return g_sg_inactive_unsafe.load(std::memory_order_relaxed); }

void set_ubo_cbuffers(bool on) { g_ubo_cbuffers.store(on, std::memory_order_relaxed); }

bool ubo_cbuffers() { return g_ubo_cbuffers.load(std::memory_order_relaxed); }

void set_clip_distance_emulated(bool on) { g_clip_emulated.store(on, std::memory_order_relaxed); }

bool clip_distance_emulated() { return g_clip_emulated.load(std::memory_order_relaxed); }

std::vector<ResolveChain> spirv_resolve_chains(const std::vector<uint32_t>& words) {
    std::vector<ResolveChain> out;
    for (size_t i = 5; i < words.size();) {
        const uint32_t wc = words[i] >> 16, op = words[i] & 0xFFFFu;
        if (wc == 0 || i + wc > words.size() || op == 54 /* OpFunction */) break;
        if (op == 4 /* OpSourceExtension */ && wc >= 2) {
            const char* s = reinterpret_cast<const char*>(&words[i + 1]);
            const size_t max_len = (wc - 1) * 4;
            const std::string text(s, strnlen(s, max_len));
            const size_t tl = std::strlen(kResolveTag);
            if (text.compare(0, tl, kResolveTag) == 0) {
                size_t p = tl;
                while (p < text.size() && out.size() < kResolvedMax) {
                    ResolveChain c;
                    unsigned v[5] = {};
                    int used = 0;
                    if (std::sscanf(text.c_str() + p, "%u,%u,%u,%u,%u;%n", &v[0], &v[1], &v[2], &v[3], &v[4], &used) != 5 ||
                        used <= 0 || v[0] >= kPcInlineBufs || v[1] < 1 || v[1] > 3) {
                        return {};  // malformed: resolve nothing (the module then reads zeros: logged by the caller)
                    }
                    c.slot = v[0];
                    c.depth = v[1];
                    c.off[0] = v[2];
                    c.off[1] = v[3];
                    c.off[2] = v[4];
                    out.push_back(c);
                    p += static_cast<size_t>(used);
                }
            }
        }
        i += wc;
    }
    return out;
}

uint32_t spirv_ubo_binding_mask(const std::vector<uint32_t>& words) {
    // OpDecorate <id> DescriptorSet kUboSet, then OpDecorate <id> Binding b of the same id.
    if (words.size() < 5) return 0;
    std::unordered_set<uint32_t> in_set;
    std::vector<std::pair<uint32_t, uint32_t>> bindings;
    for (size_t i = 5; i < words.size();) {
        const uint32_t wc = words[i] >> 16, op = words[i] & 0xFFFFu;
        if (wc == 0 || i + wc > words.size()) break;
        if (op == 71 /* OpDecorate */ && wc >= 4) {
            if (words[i + 2] == 34 /* DescriptorSet */ && words[i + 3] == kUboSet) in_set.insert(words[i + 1]);
            if (words[i + 2] == 33 /* Binding */) bindings.emplace_back(words[i + 1], words[i + 3]);
        }
        if (op == 54 /* OpFunction */) break;  // decorations come before the functions
        i += wc;
    }
    uint32_t mask = 0;
    for (const auto& [id, b] : bindings) {
        if (in_set.count(id) && b < 32) mask |= 1u << b;
    }
    return mask;
}

uint32_t translator_env_switches() {
    static const uint32_t mask = [] {
        auto on = [](const char* name) {
            const char* e = std::getenv(name);
            return e != nullptr && e[0] != '\0' && e[0] != '0';
        };
        return (on("CYP_NO_CONST_HOIST") ? 1u : 0u) | (on("CYP_EXTRA_PREAMBLE_ROUND") ? 2u : 0u) |
               (on("CYP_RESOLVE_PTRS") ? 4u : 0u) | (on("CYP_QUAD_REDUCE") ? 8u : 0u) |
               (on("CYP_LANE_REDUCE") ? 16u : 0u) | (on("CYP_WF_PREHEADER") ? 32u : 0u);
    }();
    return mask;
}

bool translate_air_to_spirv(
    const MetallibFunction& fn,
    std::vector<uint32_t>& out_spirv,
    std::string& out_error,
    ShaderTranslateInfo* out_info) {
    ShaderTranslateInfo local_info;
    ShaderTranslateInfo& info = out_info ? *out_info : local_info;
    info = ShaderTranslateInfo{};

    const bool is_spirv = fn.bitcode.size() >= 20 && read_u32(fn.bitcode.data()) == kSpirvMagic;
    if (!is_spirv) {
        const std::string tag = std::string(shader_stage_tag(fn.stage)) + ":" + shader_hash_hex(fn, 6);
        bool denied = false;
        {
            std::lock_guard lock(g_disk_cache_mtx);
            denied = g_gpu_fault_deny.count(tag) != 0;
        }
        if (denied) {
            auto& ctr = counters();
            const size_t si = stage_index(fn.stage);
            info.fallback = true;
            info.reason = "disabled: blamed for GPU faults (DEVICE_LOST) on previous runs (gpu_faults.txt)";
            ctr.fallback[si].fetch_add(1, std::memory_order_relaxed);
            ctr.total.fetch_add(1, std::memory_order_relaxed);
            {
                std::lock_guard lock(ctr.reasons_mtx);
                ++ctr.reasons[info.reason];
            }
            CYP_LOGW(kTag, "AIR->SPIR-V %s (%s): stub, %s", tag.c_str(), fn.name.c_str(), info.reason.c_str());
            out_spirv = build_stub_spirv(fn.stage);
            return true;
        }
    }
    const std::string dir = is_spirv ? std::string() : disk_cache_dir();
    std::string path;
    if (!dir.empty()) {
        path = disk_cache_file(dir, fn);
        if (disk_cache_load(path, fn, out_spirv, info)) {
            info.cache_path = path;
            auto& ctr = counters();
            const size_t si = stage_index(fn.stage);
            g_disk_cache_hits.fetch_add(1, std::memory_order_relaxed);
            ctr.total.fetch_add(1, std::memory_order_relaxed);
            if (info.fallback) {
                uint64_t fb_n = ctr.fallback[si].fetch_add(1, std::memory_order_relaxed) + 1;
                {
                    std::lock_guard lock(ctr.reasons_mtx);
                    ++ctr.reasons[info.reason];
                }
                CYP_LOGW(kTag, "AIR->SPIR-V fallback %s#%llu (%s hash=%s, cached): %s",
                         shader_stage_tag(fn.stage), static_cast<unsigned long long>(fb_n),
                         fn.name.c_str(), shader_hash_hex(fn).c_str(), info.reason.c_str());
            } else {
                ctr.translated[si].fetch_add(1, std::memory_order_relaxed);
                const size_t words_before = out_spirv.size();
                maybe_relax_precision(fn, out_spirv);  // P3 experiment; the cache keeps the unrelaxed module
                maybe_merge_image_fences(fn, out_spirv);
                maybe_drop_subgroup_shared_fences(fn, out_spirv);
                maybe_unroll_depth_filters(fn, out_spirv);
                bool bw = maybe_vol_lds(fn, out_spirv);
                bw = maybe_material_gate(fn, out_spirv) || bw;
                bw = maybe_skin_reuse(fn, out_spirv) || bw;
                info.post_processed = bw || out_spirv.size() != words_before;  // every relaxed result adds an OpDecorate
            }
            return true;
        }
    }
    if (!translate_air_to_spirv_uncached(fn, out_spirv, out_error, info)) return false;
    if (!path.empty() && !info.passthrough && disk_cache_store(path, fn, out_spirv, info)) info.cache_path = path;
    if (!info.fallback && !info.passthrough) {
        const size_t words_before = out_spirv.size();
        maybe_relax_precision(fn, out_spirv);
        maybe_merge_image_fences(fn, out_spirv);
        maybe_drop_subgroup_shared_fences(fn, out_spirv);
        maybe_unroll_depth_filters(fn, out_spirv);
        bool bw = maybe_vol_lds(fn, out_spirv);
        bw = maybe_material_gate(fn, out_spirv) || bw;
        bw = maybe_skin_reuse(fn, out_spirv) || bw;
        info.post_processed = bw || out_spirv.size() != words_before;
    }
    return true;
}

// --- Ahead-of-time translation of the game's shader cache files ---------------------------------------------
namespace {

// A read-only view of a whole file: mmap on the device, a heap copy on the host (corpus tools).
struct FileView {
    const uint8_t* data = nullptr;
    size_t size = 0;
#if defined(_WIN32)
    std::vector<uint8_t> buf;
    bool open(const std::string& path) {
        FILE* f = std::fopen(path.c_str(), "rb");
        if (!f) return false;
        std::fseek(f, 0, SEEK_END);
        const long n = std::ftell(f);
        std::fseek(f, 0, SEEK_SET);
        buf.resize(n > 0 ? static_cast<size_t>(n) : 0);
        const bool ok = n > 0 && std::fread(buf.data(), 1, buf.size(), f) == buf.size();
        std::fclose(f);
        data = buf.data();
        size = buf.size();
        return ok;
    }
#else
    void* map = nullptr;
    bool open(const std::string& path) {
        const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
        if (fd < 0) return false;
        struct stat st{};
        if (::fstat(fd, &st) != 0 || st.st_size <= 0) {
            ::close(fd);
            return false;
        }
        void* m = ::mmap(nullptr, static_cast<size_t>(st.st_size), PROT_READ, MAP_PRIVATE, fd, 0);
        ::close(fd);
        if (m == MAP_FAILED) return false;
        ::madvise(m, static_cast<size_t>(st.st_size), MADV_SEQUENTIAL);
        map = m;
        data = static_cast<const uint8_t*>(m);
        size = static_cast<size_t>(st.st_size);
        return true;
    }
    ~FileView() {
        if (map) ::munmap(map, size);
    }
#endif
};

// "<size> <mtime>" of a file, "" when it cannot be read.
std::string file_identity(const std::string& path) {
    std::error_code ec;
    const auto size = std::filesystem::file_size(path, ec);
    if (ec) return {};
    const auto mtime = std::filesystem::last_write_time(path, ec);
    if (ec) return {};
    return std::to_string(size) + " " + std::to_string(static_cast<long long>(mtime.time_since_epoch().count()));
}

}  // namespace

PretranslateStats pretranslate_metallib_files(const std::vector<std::string>& files, const std::atomic<bool>* stop) {
    PretranslateStats st;
    const auto t0 = std::chrono::steady_clock::now();
    const std::string dir = disk_cache_dir();
    if (dir.empty()) return st;
    const std::string done_path = dir + "/pretranslated.txt";
    std::unordered_set<std::string> done;
    if (FILE* f = std::fopen(done_path.c_str(), "r")) {
        char line[1024];
        while (std::fgets(line, sizeof(line), f)) {
            std::string s(line);
            while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.pop_back();
            if (!s.empty()) done.insert(s);
        }
        std::fclose(f);
    }
    const std::string variant = disk_cache_variant_suffix();
    auto stopped = [stop] { return stop && stop->load(std::memory_order_relaxed); };
    for (const std::string& path : files) {
        if (stopped()) break;
        const std::string id = file_identity(path);
        if (id.empty()) continue;  // the game does not have this file
        const std::string done_line = path + " " + id + " v" + std::to_string(kShaderCacheVersion) + variant;
        if (done.count(done_line)) {
            ++st.files_skipped;
            continue;
        }
        FileView view;
        if (!view.open(path)) {
            CYP_LOGW(kTag, "Shader pre-translation: cannot read %s", path.c_str());
            continue;
        }
        bool complete = true;
        uint64_t file_fns = 0;
        for (size_t off = 0; off + 4 <= view.size;) {
            if (stopped()) {
                complete = false;
                break;
            }
            const void* hit = std::memchr(view.data + off, 'M', view.size - off - 3);
            if (!hit) break;
            off = static_cast<size_t>(static_cast<const uint8_t*>(hit) - view.data);
            if (std::memcmp(view.data + off, "MTLB", 4) != 0) {
                ++off;
                continue;
            }
            ParsedMetallib lib;
            std::string perr;
            if (!parse_metallib(view.data + off, view.size - off, lib, perr)) {
                off += 4;
                continue;
            }
            ++st.libs;
            for (const MetallibFunction& fn : lib.functions) {
                ++st.functions;
                ++file_fns;
                if (fn.stage != ShaderStage::Vertex && fn.stage != ShaderStage::Fragment &&
                    fn.stage != ShaderStage::Compute) {
                    ++st.other_stages;  // ray tracing parts: translated inside the kernels that link them
                    continue;
                }
                std::error_code ec;
                if (std::filesystem::exists(disk_cache_file(dir, fn), ec)) {
                    ++st.cached;
                    continue;
                }
                std::vector<uint32_t> words;
                std::string err;
                ShaderTranslateInfo info;
                bool ok = false;
                try {
                    ok = translate_air_to_spirv(fn, words, err, &info);
                } catch (const std::exception& ex) {
                    err = ex.what();
                }
                if (!ok) {
                    ++st.failed;
                    CYP_LOGW(kTag, "Shader pre-translation: %s:%s (%s) failed: %s", shader_stage_tag(fn.stage),
                             shader_hash_hex(fn, 6).c_str(), fn.name.c_str(), err.c_str());
                } else {
                    ++(info.fallback ? st.fallbacks : st.translated);
                    st.spirv_bytes += words.size() * 4;
                }
            }
            off += 4;
        }
        if (complete) {
            ++st.files_done;
            if (FILE* f = std::fopen(done_path.c_str(), "a")) {
                std::fprintf(f, "%s\n", done_line.c_str());
                std::fclose(f);
            }
        }
        CYP_LOGI(kTag, "Shader pre-translation: %s %s (%llu functions)", path.c_str(),
                 complete ? "done" : "stopped", static_cast<unsigned long long>(file_fns));
    }
    st.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    return st;
}

// SpirvBuilder: SPIR-V module emission: metal_shaders_spirv_builder.inl
#include "metal_shaders_spirv_builder.inl"

}  // namespace cyport::gfx::metal
