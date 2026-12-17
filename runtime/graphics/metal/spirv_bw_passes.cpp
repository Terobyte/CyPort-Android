// Bandwidth experiments #2 and #4 (raw/astra_bw.md, 2026-12-16), both gated to one shader each.
//
// vol_lds (marker cyport_vol_lds -> CYP_VOL_LDS), cs:9e8b1960c266 (1.17 ms/frame on High, dispatched 4x4x4 = 64
// invocations, one wave):
//   1. a Workgroup-variable store overwritten later in the same block, with no load / atomic / control barrier /
//      call of that variable in between, is dropped together with a Subgroup-scope OpMemoryBarrier right before it
//      (lane 0 writes %48..%63 twice in one straight-line block);
//   2. the first OpMemoryBarrier(Device, ...) + OpControlBarrier(Workgroup, Workgroup, None) pair becomes one
//      OpControlBarrier(Workgroup, Workgroup, AcquireRelease|WorkgroupMemory), when nothing before it writes memory
//      other than Function / Workgroup variables: that phase only hands LDS values over;
//   3. the shared flag written with OpAtomicOr(select(c, 1, 0)), reset to 0 by one store and read by one load after a
//      barrier, becomes a subgroup ballot of c taken right before that barrier (c kept in a Function bool that starts
//      false, so lanes that bypass the atomic vote false). Valid only while the workgroup fits in one subgroup: the
//      game dispatches this kernel as 4x4x4 and Adreno compute waves hold 64 or 128 lanes.
//
// material_gate (marker cyport_material_gate -> CYP_MATERIAL_GATE), fs:7249a27ec829 (0.89 ms/frame): the shader
// fetches six float G-buffer textures and one integer material texture, computes lighting inputs, and only then
// tests (material & 31) == 17 to skip everything and leave the zero outputs. The pass moves the integer fetch and the
// test in front of the first image fetch and wraps the rest (up to the old branch) in the false arm:
//     if (test) {} else { six fetches; ...; <old false arm> }
// The old OpSelectionMerge / OpBranchConditional become OpBranch <false arm>. Applied only when every moved
// instruction is pure, no value of the wrapped region is used on the true path or after the merge, and the region
// holds no derivative, implicit-LOD sample or loop.
#include "spirv_relaxed.hpp"

#include <atomic>
#include <cstdlib>
#include <cstring>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "../../core/logger.hpp"
#include "metal_shaders.hpp"

namespace cyport::gfx::metal {
namespace {

constexpr const char* kTag = "CYP_RELAX";
constexpr uint32_t kMagic = 0x07230203u;

enum : uint16_t {
    kLine = 8, kTypeBool = 20, kTypeInt = 21, kTypeVector = 23, kTypePointer = 32, kConstantTrue = 41,
    kConstantFalse = 42, kConstant = 43, kConstantNull = 46, kFunction = 54, kFunctionEnd = 56, kFunctionCall = 57,
    kVariable = 59, kLoad = 61, kStore = 62, kCopyMemory = 63, kAccessChain = 65, kInBoundsAccessChain = 66,
    kPtrAccessChain = 67, kCopyObject = 83, kImageSampleImplicitLod = 87, kImageSampleDrefImplicitLod = 89,
    kImageSampleProjImplicitLod = 91, kImageSampleProjDrefImplicitLod = 93, kImageFetch = 95,
    kImageQueryLod = 105, kImageWrite = 99, kCompositeExtract = 81, kSelect = 169, kIEqual = 170, kINotEqual = 171,
    kBitwiseOr = 197, kControlBarrier = 224, kMemoryBarrier = 225, kAtomicFirst = 227, kAtomicStore = 228,
    kAtomicOr = 241, kAtomicLast = 242, kPhi = 245, kLoopMerge = 246, kSelectionMerge = 247, kLabel = 248,
    kBranch = 249, kBranchConditional = 250, kSwitch = 251, kKill = 252, kReturn = 253, kReturnValue = 254,
    kUnreachable = 255, kNoLine = 317, kGroupNonUniformBallot = 339, kCapability = 17,
};
constexpr uint32_t kCapGroupNonUniformBallot = 64;
constexpr uint32_t kScClassFunction = 7, kScWorkgroup = 4, kScPrivate = 6;

using Words = std::vector<uint32_t>;

struct Inst {
    size_t off;
    uint16_t op;
    uint32_t n;
};

Words mk(uint16_t op, std::initializer_list<uint32_t> ops) {
    Words w;
    w.push_back((static_cast<uint32_t>(ops.size() + 1) << 16) | op);
    w.insert(w.end(), ops.begin(), ops.end());
    return w;
}

bool is_terminator(uint16_t op) {
    return op == kBranch || op == kBranchConditional || op == kSwitch || op == kKill || op == kReturn ||
           op == kReturnValue || op == kUnreachable;
}
bool is_atomic(uint16_t op) { return op >= kAtomicFirst && op <= kAtomicLast; }
// Function-body instructions that define no result id at word 2.
bool no_result(uint16_t op) {
    return op == kStore || op == kCopyMemory || op == kImageWrite || op == kAtomicStore || op == kControlBarrier ||
           op == kMemoryBarrier || op == kLoopMerge || op == kSelectionMerge || op == kLabel || is_terminator(op) ||
           op == kLine || op == kNoLine;
}

// A parsed module with a single function. Edits are recorded per instruction and applied by emit().
class Module {
public:
    explicit Module(Words& w) : w_(w) {}

    bool parse() {
        if (w_.size() < 5 || w_[0] != kMagic) return false;
        bound_ = w_[3];
        for (size_t off = 5; off < w_.size();) {
            const uint32_t n = w_[off] >> 16;
            if (n == 0 || off + n > w_.size()) return false;
            const uint16_t op = static_cast<uint16_t>(w_[off] & 0xFFFFu);
            const size_t i = ins_.size();
            ins_.push_back({off, op, n});
            if (op == kFunction) {
                if (fn_ != SIZE_MAX) return false;  // one function only (the translator inlines everything)
                fn_ = i;
            }
            if (op == kFunctionEnd) fn_end_ = i;
            if (op == kLabel) {
                def_[w(i, 1)] = i;
            } else if (fn_ != SIZE_MAX && fn_end_ == SIZE_MAX && !no_result(op) && op != kFunction && n >= 3) {
                def_[w(i, 2)] = i;
            } else if (fn_ == SIZE_MAX) {
                if (op == kTypeBool || op == kTypeInt || op == kTypeVector || op == kTypePointer) def_[w(i, 1)] = i;
                if ((op == kConstant || op == kConstantNull || op == kConstantTrue || op == kConstantFalse ||
                     op == kVariable) && n >= 3)
                    def_[w(i, 2)] = i;
            }
            off += n;
        }
        return fn_ != SIZE_MAX && fn_end_ != SIZE_MAX;
    }

    uint32_t w(size_t i, uint32_t k) const { return w_[ins_[i].off + k]; }
    Words copy(size_t i) const {
        return Words(w_.begin() + static_cast<std::ptrdiff_t>(ins_[i].off),
                     w_.begin() + static_cast<std::ptrdiff_t>(ins_[i].off + ins_[i].n));
    }
    const Inst* def(uint32_t id) const {
        auto it = def_.find(id);
        return it == def_.end() ? nullptr : &ins_[it->second];
    }
    size_t def_index(uint32_t id) const {
        auto it = def_.find(id);
        return it == def_.end() ? SIZE_MAX : it->second;
    }
    // Value of an integer OpConstant / OpConstantNull, or false when `id` is neither.
    bool const_value(uint32_t id, uint32_t& v) const {
        const size_t i = def_index(id);
        if (i == SIZE_MAX) return false;
        if (ins_[i].op == kConstantNull) return v = 0, true;
        if (ins_[i].op == kConstant && ins_[i].n == 4) return v = w(i, 3), true;
        return false;
    }
    uint32_t find_global(uint16_t op, std::initializer_list<uint32_t> tail) const {  // id of a matching decl
        for (size_t i = 0; i < fn_; ++i) {
            if (ins_[i].op != op || ins_[i].n != tail.size() + 2) continue;
            bool ok = true;
            size_t k = 0;
            const size_t base = (op == kConstant || op == kConstantFalse || op == kConstantTrue || op == kVariable) ? 1 : 2;
            // Type decls: [1]=id, [2..]=tail. Constants: [1]=type, [2]=id, [3..]=value -> tail = {type, value...}.
            for (uint32_t t : tail) {
                const uint32_t pos = base == 2 ? 2 + static_cast<uint32_t>(k) : (k == 0 ? 1 : 2 + static_cast<uint32_t>(k));
                if (w(i, pos) != t) ok = false;
                ++k;
            }
            if (ok) return base == 2 ? w(i, 1) : w(i, 2);
        }
        return 0;
    }
    bool has_capability(uint32_t cap) const {
        for (size_t i = 0; i < fn_; ++i)
            if (ins_[i].op == kCapability && w(i, 1) == cap) return true;
        return false;
    }
    // Storage class of the OpVariable a pointer chain ends in, or ~0u when it does not end in one.
    uint32_t root_storage(uint32_t ptr) const {
        for (int guard = 0; guard < 16; ++guard) {
            const size_t i = def_index(ptr);
            if (i == SIZE_MAX) return ~0u;
            const uint16_t op = ins_[i].op;
            if (op == kVariable) return w(i, 3);
            if (op == kAccessChain || op == kInBoundsAccessChain || op == kPtrAccessChain || op == kCopyObject) {
                ptr = w(i, 3);
                continue;
            }
            return ~0u;
        }
        return ~0u;
    }
    bool workgroup_var(uint32_t id) const {
        const size_t i = def_index(id);
        return i != SIZE_MAX && ins_[i].op == kVariable && w(i, 3) == kScWorkgroup;
    }
    // Does instruction i read `id` as an operand (any word after the result id; literals may collide, which only
    // makes the callers more conservative).
    bool uses(size_t i, uint32_t id) const {
        const uint16_t op = ins_[i].op;
        const uint32_t from = op == kLabel ? 2u : (no_result(op) ? 1u : 3u);
        for (uint32_t k = from; k < ins_[i].n; ++k) {
            if (w(i, k) != id) continue;
            // Literal words of the common ops (ExtInst number, composite indices, memory / image operand masks,
            // switch case values, merge controls) are not ids.
            if ((op == 12 && k == 4) || (op == kCompositeExtract && k >= 4) || (op == 82 && k >= 5) ||
                (op == 79 && k >= 5) || (op == kLoad && k >= 4) || (op == kStore && k >= 3) ||
                (op == kImageFetch && k == 5) || (op == kSwitch && k >= 3 && (k & 1)) ||
                (op == kSelectionMerge && k == 2) || (op == kLoopMerge && k == 3))
                continue;
            return true;
        }
        return false;
    }

    uint32_t new_id() { return bound_++; }

    void skip(size_t i) { skip_.insert(i); }
    void replace(size_t i, Words r) { repl_[i] = std::move(r); }
    void insert_before(size_t i, const Words& r) { auto& v = before_[i]; v.insert(v.end(), r.begin(), r.end()); }
    void add_global(const Words& r) { insert_before(fn_, r); }

    void emit() {
        Words out(w_.begin(), w_.begin() + 5);
        for (size_t i = 0; i < ins_.size(); ++i) {
            if (auto b = before_.find(i); b != before_.end()) out.insert(out.end(), b->second.begin(), b->second.end());
            if (skip_.count(i)) continue;
            if (auto r = repl_.find(i); r != repl_.end()) {
                out.insert(out.end(), r->second.begin(), r->second.end());
                continue;
            }
            const Words c = copy(i);
            out.insert(out.end(), c.begin(), c.end());
        }
        out[3] = bound_;
        w_.swap(out);
    }

    Words& w_;
    std::vector<Inst> ins_;
    std::unordered_map<uint32_t, size_t> def_;
    size_t fn_ = SIZE_MAX, fn_end_ = SIZE_MAX;
    uint32_t bound_ = 0;
    std::unordered_set<size_t> skip_;
    std::unordered_map<size_t, Words> repl_;
    std::unordered_map<size_t, Words> before_;
};

// ---------------------------------------------------------------------------------------------------------------
// vol_lds

uint32_t drop_dead_workgroup_stores(Module& m) {
    uint32_t dropped = 0;
    const auto& ins = m.ins_;
    for (size_t i = m.fn_; i < m.fn_end_; ++i) {
        if (ins[i].op != kStore || m.skip_.count(i)) continue;
        const uint32_t ptr = m.w(i, 1);
        if (!m.workgroup_var(ptr)) continue;
        bool dead = false;
        for (size_t j = i + 1; j < m.fn_end_; ++j) {
            const uint16_t op = ins[j].op;
            if (op == kLabel || is_terminator(op) || op == kSelectionMerge || op == kLoopMerge) break;
            if (op == kStore && m.w(j, 1) == ptr) {
                dead = true;
                break;
            }
            if (op == kControlBarrier || op == kFunctionCall || op == kCopyMemory) break;
            if ((op == kLoad && m.w(j, 3) == ptr) || (is_atomic(op) && m.w(j, 3) == ptr)) break;
            if (op == kAccessChain || op == kInBoundsAccessChain || op == kPtrAccessChain || op == kCopyObject) {
                if (m.w(j, 3) == ptr) break;  // a derived pointer: give up
            }
        }
        if (!dead) continue;
        m.skip(i);
        ++dropped;
        uint32_t scope = 0;
        if (i > 0 && ins[i - 1].op == kMemoryBarrier && m.const_value(m.w(i - 1, 1), scope) && scope == 3)
            m.skip(i - 1);  // the Subgroup fence that only ordered this store
    }
    return dropped;
}

bool narrow_first_barrier(Module& m) {
    const auto& ins = m.ins_;
    for (size_t i = m.fn_; i + 1 < m.fn_end_; ++i) {
        const uint16_t op = ins[i].op;
        if (op == kImageWrite || is_atomic(op) || op == kFunctionCall || op == kCopyMemory) return false;
        if (op == kStore) {
            const uint32_t sc = m.root_storage(m.w(i, 1));
            if (sc != kScClassFunction && sc != kScWorkgroup && sc != kScPrivate) return false;
            continue;
        }
        if (op == kControlBarrier) return false;  // an earlier plain control barrier: not the shape we expect
        if (op != kMemoryBarrier) continue;
        uint32_t scope = 0;
        if (!m.const_value(m.w(i, 1), scope) || scope != 1) continue;  // only Device scope
        if (ins[i + 1].op != kControlBarrier) return false;
        uint32_t es = 0, ms = 0, sem = 1;
        if (!m.const_value(m.w(i + 1, 1), es) || !m.const_value(m.w(i + 1, 2), ms) || !m.const_value(m.w(i + 1, 3), sem))
            return false;
        if (es != 2 || ms != 2 || sem != 0) return false;
        const uint32_t uint_t = m.find_global(kTypeInt, {32, 0});
        const uint32_t c264 = uint_t ? m.find_global(kConstant, {uint_t, 0x108u}) : 0;
        if (!c264) return false;
        m.skip(i);
        m.replace(i + 1, mk(kControlBarrier, {m.w(i + 1, 1), m.w(i + 1, 2), c264}));
        return true;
    }
    return false;
}

bool atomic_flag_to_ballot(Module& m) {
    const auto& ins = m.ins_;
    if (!m.has_capability(kCapGroupNonUniformBallot)) return false;
    size_t at = SIZE_MAX;
    for (size_t i = m.fn_; i < m.fn_end_; ++i) {
        if (ins[i].op == kAtomicOr && m.workgroup_var(m.w(i, 3))) {
            if (at != SIZE_MAX) return false;  // exactly one
            at = i;
        }
    }
    if (at == SIZE_MAX) return false;
    const uint32_t var = m.w(at, 3), res = m.w(at, 2), val = m.w(at, 6), uint_t = m.w(at, 1);
    // value = select(c, 1, 0)
    const size_t si = m.def_index(val);
    if (si == SIZE_MAX || ins[si].op != kSelect) return false;
    const uint32_t cond = m.w(si, 3), one = m.w(si, 4), zero = m.w(si, 5);
    uint32_t v1 = 0, v0 = 1;
    if (!m.const_value(one, v1) || v1 != 1 || !m.const_value(zero, v0) || v0 != 0) return false;
    // Every other use of the variable: one store of 0 and one load; the atomic result unused.
    size_t st = SIZE_MAX, ld = SIZE_MAX;
    for (size_t i = m.fn_; i < m.fn_end_; ++i) {
        if (i == at) continue;
        if (m.uses(i, res)) return false;
        if (!m.uses(i, var)) continue;
        if (ins[i].op == kStore && m.w(i, 1) == var && st == SIZE_MAX) {
            uint32_t z = 1;
            if (!m.const_value(m.w(i, 2), z) || z != 0) return false;
            st = i;
        } else if (ins[i].op == kLoad && m.w(i, 3) == var && ld == SIZE_MAX && ins[i].n == 4) {
            ld = i;
        } else {
            return false;
        }
    }
    if (st == SIZE_MAX || ld == SIZE_MAX || !(st < at && at < ld)) return false;
    // The control barrier the load waits on: the last one before the load, after the atomic.
    size_t cb = SIZE_MAX;
    for (size_t i = ld; i-- > at;) {
        if (ins[i].op == kControlBarrier) {
            cb = i;
            break;
        }
    }
    if (cb == SIZE_MAX) return false;
    const size_t ip = (ins[cb - 1].op == kMemoryBarrier) ? cb - 1 : cb;  // insert before the fence + barrier pair
    // Types and constants.
    const uint32_t bool_t = m.find_global(kTypeBool, {});
    const uint32_t uvec4_t = m.find_global(kTypeVector, {uint_t, 4});
    uint32_t sg = 0;
    for (size_t i = 0; i < m.fn_ && !sg; ++i)
        if (ins[i].op == kConstant && ins[i].n == 4 && m.w(i, 1) == uint_t && m.w(i, 3) == 3) sg = m.w(i, 2);
    if (!bool_t || !uvec4_t || !sg || m.def_index(cond) == SIZE_MAX) return false;
    uint32_t ptr_fb = m.find_global(kTypePointer, {kScClassFunction, bool_t});
    if (!ptr_fb) {
        ptr_fb = m.new_id();
        m.add_global(mk(kTypePointer, {ptr_fb, kScClassFunction, bool_t}));
    }
    uint32_t f_false = m.find_global(kConstantFalse, {bool_t});
    if (!f_false) {
        f_false = m.new_id();
        m.add_global(mk(kConstantFalse, {bool_t, f_false}));
    }
    // Function variable right after the entry label.
    size_t entry = m.fn_ + 1;
    while (entry < m.fn_end_ && ins[entry].op != kLabel) ++entry;
    if (entry >= m.fn_end_) return false;
    const uint32_t flag = m.new_id();
    m.insert_before(entry + 1, mk(kVariable, {ptr_fb, flag, kScClassFunction, f_false}));
    // The atomic becomes a store of the lane's vote; the reset store goes (with its Subgroup fence).
    m.replace(at, mk(kStore, {flag, cond}));
    m.skip(st);
    uint32_t scope = 0;
    if (st > 0 && ins[st - 1].op == kMemoryBarrier && m.const_value(m.w(st - 1, 1), scope) && scope == 3) m.skip(st - 1);
    // Ballot before the barrier; the load becomes a copy of select(any, 1, 0).
    const uint32_t c = m.new_id(), b = m.new_id(), bx = m.new_id(), by = m.new_id(), bo = m.new_id(), bn = m.new_id(),
                   bv = m.new_id();
    Words seq;
    for (const Words& x : {mk(kLoad, {bool_t, c, flag}), mk(kGroupNonUniformBallot, {uvec4_t, b, sg, c}),
                           mk(kCompositeExtract, {uint_t, bx, b, 0}), mk(kCompositeExtract, {uint_t, by, b, 1}),
                           mk(kBitwiseOr, {uint_t, bo, bx, by}), mk(kINotEqual, {bool_t, bn, bo, zero}),
                           mk(kSelect, {uint_t, bv, bn, one, zero})})
        seq.insert(seq.end(), x.begin(), x.end());
    m.insert_before(ip, seq);
    m.replace(ld, mk(kCopyObject, {m.w(ld, 1), m.w(ld, 2), bv}));
    return true;
}

// ---------------------------------------------------------------------------------------------------------------
// material_gate

bool pure_op(uint16_t op) {
    if (no_result(op) || op == kPhi || op == kFunctionCall || op == kVariable || is_atomic(op)) return false;
    if (op == kImageWrite) return false;
    return true;
}
bool derivative_op(uint16_t op) {
    return op == kImageSampleImplicitLod || op == kImageSampleDrefImplicitLod || op == kImageSampleProjImplicitLod ||
           op == kImageSampleProjDrefImplicitLod || op == kImageQueryLod || (op >= 207 && op <= 215);
}

bool hoist_material_test(Module& m) {
    const auto& ins = m.ins_;
    size_t p = SIZE_MAX;  // first image fetch
    for (size_t i = m.fn_; i < m.fn_end_ && p == SIZE_MAX; ++i)
        if (ins[i].op == kImageFetch) p = i;
    if (p == SIZE_MAX) return false;
    // The gate: OpSelectionMerge M; OpBranchConditional (x == K) T F with T = { OpLabel; OpBranch M }. The first such
    // after p whose test reaches an integer image fetch.
    for (size_t s = p + 1; s + 1 < m.fn_end_; ++s) {
        if (ins[s].op != kSelectionMerge || ins[s + 1].op != kBranchConditional) continue;
        const uint32_t M = m.w(s, 1), C = m.w(s + 1, 1), T = m.w(s + 1, 2), F = m.w(s + 1, 3);
        const size_t ti = m.def_index(T), mi = m.def_index(M), ci = m.def_index(C);
        if (ti == SIZE_MAX || mi == SIZE_MAX || ci == SIZE_MAX || ti != s + 2) continue;
        if (ins[ti + 1].op != kBranch || m.w(ti + 1, 1) != M) continue;
        if (ins[ci].op != kIEqual || ci < p || ci > s) continue;
        // Closure of C inside [p, s).
        std::vector<size_t> closure;
        std::unordered_set<size_t> in_cl;
        std::vector<size_t> work{ci};
        bool ok = true, int_fetch = false;
        while (!work.empty() && ok) {
            const size_t k = work.back();
            work.pop_back();
            if (in_cl.count(k)) continue;
            if (!pure_op(ins[k].op) || derivative_op(ins[k].op)) {
                ok = false;
                break;
            }
            if (ins[k].op == kLoad) {  // only loads of memory the region cannot write move earlier
                const uint32_t sc = m.root_storage(m.w(k, 3));
                if (sc != 0 && sc != 1 && sc != 2 && sc != 9) {  // UniformConstant, Input, Uniform, PushConstant
                    ok = false;
                    break;
                }
            }
            in_cl.insert(k);
            if (ins[k].op == kImageFetch) int_fetch = true;
            for (uint32_t q = 3; q < ins[k].n; ++q) {
                const size_t d = m.def_index(m.w(k, q));
                if (d != SIZE_MAX && d >= p && d < s && ins[d].op != kLabel) work.push_back(d);
            }
        }
        if (!ok || !int_fetch) continue;
        for (size_t k = p; k < s; ++k)
            if (in_cl.count(k)) closure.push_back(k);
        // The wrapped region: [p, s) minus the closure. No loops, derivatives or phis; nothing it defines is used on
        // the true path or from the merge on.
        std::unordered_set<uint32_t> region_ids;
        for (size_t k = p; k < s; ++k) {
            if (in_cl.count(k)) continue;
            const uint16_t op = ins[k].op;
            if (op == kLoopMerge || derivative_op(op) || op == kPhi || op == kKill) {
                ok = false;
                break;
            }
            if (op == kLabel) region_ids.insert(m.w(k, 1));
            else if (!no_result(op) && ins[k].n >= 3) region_ids.insert(m.w(k, 2));
        }
        if (!ok) return false;
        for (size_t k = ti; k < m.fn_end_ && ok; ++k) {
            if (k > ti + 1 && k < mi) continue;  // the false arm may use them
            for (uint32_t id : region_ids)
                if (m.uses(k, id)) {
                    ok = false;
                    break;
                }
        }
        if (!ok) return false;
        // Emit: closure before p, then the new selection, then the region in a new block.
        Words pre;
        for (size_t k : closure) {
            const Words c = m.copy(k);
            pre.insert(pre.end(), c.begin(), c.end());
            m.skip(k);
        }
        const uint32_t L = m.new_id();
        for (const Words& x : {mk(kSelectionMerge, {M, 0}), mk(kBranchConditional, {C, T, L}), mk(kLabel, {L})})
            pre.insert(pre.end(), x.begin(), x.end());
        m.insert_before(p, pre);
        m.skip(s);
        m.replace(s + 1, mk(kBranch, {F}));
        return true;
    }
    return false;
}

uint32_t env_mode(const char* name) {
    const char* e = std::getenv(name);
    return (e && *e && *e != '0') ? 1u : 0u;
}

}  // namespace

uint32_t vol_lds_spirv(std::vector<uint32_t>& words) {
    uint32_t mask = 0;
    {
        Module m(words);
        if (!m.parse()) return 0;
        const uint32_t dead = drop_dead_workgroup_stores(m);
        if (dead) mask |= 1u;
        if (narrow_first_barrier(m)) mask |= 2u;
        if (mask) m.emit();
    }
    {
        Module m(words);  // the ballot pass on the edited module (fresh indices)
        if (m.parse() && atomic_flag_to_ballot(m)) {
            m.emit();
            mask |= 4u;
        }
    }
    return mask;
}

bool material_gate_spirv(std::vector<uint32_t>& words) {
    Module m(words);
    if (!m.parse() || !hoist_material_test(m)) return false;
    m.emit();
    return true;
}

bool maybe_vol_lds(const MetallibFunction& fn, std::vector<uint32_t>& spirv) {
    static const uint32_t on = env_mode("CYP_VOL_LDS");
    if (!on || shader_hash_hex(fn, 6) != "9e8b1960c266") return false;
    const uint32_t mask = vol_lds_spirv(spirv);
    CYP_LOGI(kTag, "vol_lds %s:%s: dead stores %s, barrier narrowed %s, ballot %s", shader_stage_tag(fn.stage),
             shader_hash_hex(fn, 6).c_str(), (mask & 1) ? "dropped" : "-", (mask & 2) ? "yes" : "no",
             (mask & 4) ? "yes" : "no");
    return mask != 0;
}

bool maybe_material_gate(const MetallibFunction& fn, std::vector<uint32_t>& spirv) {
    static const uint32_t on = env_mode("CYP_MATERIAL_GATE");
    if (!on || shader_hash_hex(fn, 6) != "7249a27ec829") return false;
    const bool done = material_gate_spirv(spirv);
    CYP_LOGI(kTag, "material_gate %s:%s: %s", shader_stage_tag(fn.stage), shader_hash_hex(fn, 6).c_str(),
             done ? "test hoisted before the G-buffer fetches" : "shape not matched, untouched");
    return done;
}

}  // namespace cyport::gfx::metal
