// P32 (0.1.345, marker cyport_depth_unroll -> CYP_DEPTH_UNROLL): unrolls by 4 the shared-memory sum loop of the
// depth filters cs:3b8a368ed1eb and cs:61763dd60503 (1.14 ms/frame on High after P28). The translator emits the
// loop as do { acc += lds[f(i)]; } while (++i < N) with Function variables for the accumulators and the counter;
// each trip is ~20 instructions of address math, a compare and a branch around 1-2 ldl, and ir3 cannot overlap the
// ldl of one trip with the next. The pass keeps the original loop as the remainder and puts in front of it
//     while (i + 3 < N) { body(i); body(i+1); body(i+2); body(i+3); i += 4; }
// with the body copies chained through SSA values, so every FP add keeps its order and operands. The remainder runs
// when i < N, or when the 4x loop never ran (the do-while always runs its first trip). Only one exact loop shape is
// accepted (straight-line body, loop-carried values in Function variables, the exit stores copies of them); anything
// else leaves the module untouched.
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
    kLine = 8, kConstant = 43, kFunction = 54, kFunctionEnd = 56, kFunctionCall = 57, kLoad = 61, kStore = 62,
    kIAdd = 128, kIEqual = 170, kULessThan = 176, kLogicalOr = 166, kControlBarrier = 224, kMemoryBarrier = 225,
    kLoopMerge = 246, kSelectionMerge = 247, kLabel = 248, kBranch = 249, kBranchConditional = 250,
    kUnreachable = 255, kPhi = 245, kNoLine = 317,
};

struct Inst {
    size_t off;
    uint16_t op;
    uint32_t n;
};

using Words = std::vector<uint32_t>;

Words mk(uint16_t op, std::initializer_list<uint32_t> ops) {
    Words w;
    w.push_back((static_cast<uint32_t>(ops.size() + 1) << 16) | op);
    w.insert(w.end(), ops.begin(), ops.end());
    return w;
}

// Ops that may not be cloned (side effects, control flow, phis) or whose result-id position is not words[2].
bool body_op_ok(uint16_t op) {
    if (op == kStore || op == kFunctionCall || op == kControlBarrier || op == kPhi || op == 63 || op == 64) return false;
    if (op >= 227 && op <= 242) return false;  // atomics
    if (op == 99 || op == 60) return false;     // image write / texel pointer
    if (op >= kLoopMerge && op <= 255) return false;
    return true;
}
bool no_result(uint16_t op) { return op == kMemoryBarrier || op == kLine || op == kNoLine; }

// One accepted loop. Indices are into `ins`.
struct Loop {
    size_t h_label, merge_inst, b_label, b_end;  // body: (b_label, b_end) exclusive, b_end = OpSelectionMerge
    size_t m_branch;                             // OpBranch X in the merge block
    size_t p_branch;                             // OpBranch H in the preheader
    uint32_t H, M, X, iv, one, N, start, t_bool, t_uint;
    std::vector<std::pair<uint32_t, uint32_t>> tstores;  // continue block: var <- value
    std::vector<std::pair<uint32_t, uint32_t>> fstores;  // exit block: out var <- value
};

class Unroller {
public:
    explicit Unroller(Words& w) : w_(w) {}

    uint32_t run() {
        if (w_.size() < 5 || w_[0] != kMagic) return 0;
        if (!parse()) return 0;
        for (size_t i = 0; i < ins_.size(); ++i) {
            if (ins_[i].op != kLoopMerge) continue;
            Loop L{};
            if (match(i, L)) loops_.push_back(L);
        }
        if (loops_.empty()) return 0;
        emit();
        return static_cast<uint32_t>(loops_.size());
    }

private:
    uint32_t W(size_t inst, size_t k) const { return w_[ins_[inst].off + k]; }

    bool parse() {
        for (size_t i = 5; i < w_.size();) {
            const uint32_t n = w_[i] >> 16;
            if (n == 0 || i + n > w_.size()) return false;
            const uint16_t op = static_cast<uint16_t>(w_[i] & 0xffff);
            if (op == kLabel) label_at_[w_[i + 1]] = ins_.size();
            if (op == kConstant && n == 4) konst_[w_[i + 2]] = w_[i + 3];
            if (op == kFunction) in_fn_ = true;
            if (in_fn_ && op != kLabel && n >= 3 && !no_result(op) && op != kStore && op < kLoopMerge)
                def_at_[w_[i + 2]] = ins_.size();
            if (!in_fn_) first_fn_ = ins_.size() + 1;
            ins_.push_back({i, op, n});
            i += n;
        }
        return true;
    }

    // Block starting at label instruction `l`: returns index of its terminator.
    size_t term_of(size_t l) const {
        for (size_t j = l + 1; j < ins_.size(); ++j) {
            const uint16_t op = ins_[j].op;
            if (op == kBranch || op == kBranchConditional || op == kUnreachable || op == 251 || op == 252 || op == 253 ||
                op == 254 || op == kLabel)
                return j;
        }
        return ins_.size();
    }

    bool block_stores(uint32_t label, uint32_t succ, std::vector<std::pair<uint32_t, uint32_t>>& st) const {
        const auto it = label_at_.find(label);
        if (it == label_at_.end()) return false;
        const size_t t = term_of(it->second);
        if (t >= ins_.size() || ins_[t].op != kBranch || W(t, 1) != succ) return false;
        for (size_t j = it->second + 1; j < t; ++j) {
            if (ins_[j].op != kStore || ins_[j].n != 3) return false;
            st.emplace_back(W(j, 1), W(j, 2));
        }
        return true;
    }

    bool match(size_t lm, Loop& L) {
        if (lm == 0 || ins_[lm - 1].op != kLabel || lm + 2 >= ins_.size() || ins_[lm + 1].op != kBranch) return false;
        L.h_label = lm - 1;
        L.merge_inst = lm;
        L.H = W(lm - 1, 1);
        L.M = W(lm, 1);
        const uint32_t C = W(lm, 2), B = W(lm + 1, 1);
        if (ins_[lm + 2].op != kLabel || W(lm + 2, 1) != B) return false;
        L.b_label = lm + 2;
        size_t j = L.b_label + 1;
        for (; j < ins_.size() && ins_[j].op != kSelectionMerge; ++j)
            if (!body_op_ok(ins_[j].op)) return false;
        if (j + 1 >= ins_.size() || ins_[j + 1].op != kBranchConditional || ins_[j + 1].n != 4) return false;
        L.b_end = j;
        const uint32_t S = W(j, 1), cond = W(j + 1, 1), T = W(j + 1, 2), F = W(j + 1, 3);
        if (!block_stores(T, C, L.tstores) || !block_stores(F, L.M, L.fstores)) return false;
        {  // S: unreachable; C: branch H; M: branch X
            auto s = label_at_.find(S), c = label_at_.find(C), m = label_at_.find(L.M);
            if (s == label_at_.end() || c == label_at_.end() || m == label_at_.end()) return false;
            if (ins_[s->second + 1].op != kUnreachable) return false;
            if (ins_[c->second + 1].op != kBranch || W(c->second + 1, 1) != L.H) return false;
            if (ins_[m->second + 1].op != kBranch) return false;
            L.m_branch = m->second + 1;
            L.X = W(L.m_branch, 1);
        }
        std::unordered_set<uint32_t> defs;
        for (size_t k = L.b_label + 1; k < L.b_end; ++k) {
            if (no_result(ins_[k].op)) continue;
            if (ins_[k].n < 3) return false;
            const uint32_t id = W(k, 2);
            if (id < 256) return false;  // keeps literal operands from aliasing body ids in the rename below
            defs.insert(id);
        }
        // cond = ULessThan(next, N), next = IAdd(load iv, 1), the continue block stores next into iv.
        auto d = def_at_.find(cond);
        if (d == def_at_.end() || ins_[d->second].op != kULessThan || !defs.count(cond)) return false;
        L.t_bool = W(d->second, 1);
        const uint32_t next = W(d->second, 3);
        L.N = W(d->second, 4);
        if (defs.count(L.N)) return false;
        d = def_at_.find(next);
        if (d == def_at_.end() || ins_[d->second].op != kIAdd || !defs.count(next)) return false;
        L.t_uint = W(d->second, 1);
        const uint32_t cl = W(d->second, 3);
        L.one = W(d->second, 4);
        if (konst_.find(L.one) == konst_.end() || konst_[L.one] != 1u) return false;
        d = def_at_.find(cl);
        if (d == def_at_.end() || ins_[d->second].op != kLoad || !defs.count(cl)) return false;
        L.iv = W(d->second, 3);
        bool iv_ok = false;
        for (auto& [v, val] : L.tstores) iv_ok |= v == L.iv && val == next;
        if (!iv_ok) return false;
        // Every exit store copies a loop-carried value; every carried value is defined in the body.
        for (auto& [ov, val] : L.fstores) {
            bool found = false;
            for (auto& [v, tv] : L.tstores) found |= tv == val;
            if (!found || !defs.count(val)) return false;
        }
        for (auto& [v, tv] : L.tstores)
            if (!defs.count(tv)) return false;
        // Preheader: the only other OpBranch H; start = its last store to iv.
        size_t pre = ins_.size();
        const size_t c_branch = label_at_[C] + 1;
        for (size_t k = 0; k < ins_.size(); ++k) {
            if (k == c_branch || ins_[k].op != kBranch || W(k, 1) != L.H) continue;
            if (pre != ins_.size()) return false;
            pre = k;
        }
        for (size_t k = 0; k < ins_.size(); ++k)  // no conditional edge into H
            if ((ins_[k].op == kBranchConditional && (W(k, 2) == L.H || W(k, 3) == L.H)) || ins_[k].op == 251)
                return false;
        if (pre == ins_.size()) return false;
        L.p_branch = pre;
        L.start = 0;
        for (size_t k = pre; k-- > 0 && ins_[k].op != kLabel;)
            if (ins_[k].op == kStore && W(k, 1) == L.iv) {
                L.start = W(k, 2);
                break;
            }
        if (!L.start) return false;
        // Body values may not be used outside the loop's own blocks (the remainder can be skipped now).
        std::unordered_set<uint32_t> loop_labels{L.H, B, S, T, F, C};
        uint32_t cur = 0;
        for (size_t k = first_fn_; k < ins_.size(); ++k) {
            if (ins_[k].op == kLabel) cur = W(k, 1);
            if (ins_[k].op == kFunction) cur = 0;
            if (loop_labels.count(cur)) continue;
            for (uint32_t q = 1; q < ins_[k].n; ++q)
                if (defs.count(W(k, q))) return false;
        }
        return true;
    }

    uint32_t fresh() { return w_[3]++; }

    void put(Words& out, const Words& v) { out.insert(out.end(), v.begin(), v.end()); }

    // The 4x loop and the remainder guard, emitted in front of H.
    Words prologue(const Loop& L, std::vector<Words>& tail) {
        Words o;
        const uint32_t UH = fresh(), UB = fresh(), UC = fresh(), UM = fresh(), RS = fresh(), RJ = fresh();
        rj_[&L - loops_.data()] = RJ;
        // UH: guard i + 3 < N
        const uint32_t c0 = fresh(), t1 = fresh(), t2 = fresh(), t3 = fresh(), g = fresh();
        put(o, mk(kLabel, {UH}));
        put(o, mk(kLoad, {L.t_uint, c0, L.iv}));
        put(o, mk(kIAdd, {L.t_uint, t1, c0, L.one}));
        put(o, mk(kIAdd, {L.t_uint, t2, t1, L.one}));
        put(o, mk(kIAdd, {L.t_uint, t3, t2, L.one}));
        put(o, mk(kULessThan, {L.t_bool, g, t3, L.N}));
        put(o, mk(kLoopMerge, {UM, UC, 0}));
        put(o, mk(kBranchConditional, {g, UB, UM}));
        // UB: four chained copies of the body
        put(o, mk(kLabel, {UB}));
        std::unordered_map<uint32_t, uint32_t> carried;  // var -> value after the previous copy (0: load it)
        for (int k = 0; k < 4; ++k) {
            std::unordered_map<uint32_t, uint32_t> ren;
            for (size_t j = L.b_label + 1; j < L.b_end; ++j) {
                const Inst& in = ins_[j];
                if (in.op == kLoad && in.n >= 4) {
                    const auto c = carried.find(W(j, 3));
                    if (c != carried.end()) {
                        ren[W(j, 2)] = c->second;
                        continue;
                    }
                }
                Words cp(w_.begin() + static_cast<std::ptrdiff_t>(in.off),
                         w_.begin() + static_cast<std::ptrdiff_t>(in.off + in.n));
                const uint32_t first = no_result(in.op) ? 1 : 3;
                for (uint32_t q = first; q < in.n; ++q) {
                    const auto r = ren.find(cp[q]);
                    if (r != ren.end()) cp[q] = r->second;
                }
                if (!no_result(in.op)) ren[cp[2]] = fresh();
                if (!no_result(in.op)) cp[2] = ren[w_[in.off + 2]];
                put(o, cp);
            }
            for (auto& [v, tv] : L.tstores) carried[v] = ren.count(tv) ? ren[tv] : tv;
        }
        for (auto& [v, tv] : L.tstores) put(o, mk(kStore, {v, carried[v]}));
        put(o, mk(kBranch, {UC}));
        put(o, mk(kLabel, {UC}));
        put(o, mk(kBranch, {UH}));
        // UM: remainder when i < N or the 4x loop never ran
        const uint32_t r = fresh(), a = fresh(), b = fresh(), c = fresh();
        put(o, mk(kLabel, {UM}));
        put(o, mk(kLoad, {L.t_uint, r, L.iv}));
        put(o, mk(kULessThan, {L.t_bool, a, r, L.N}));
        put(o, mk(kIEqual, {L.t_bool, b, r, L.start}));
        put(o, mk(kLogicalOr, {L.t_bool, c, a, b}));
        put(o, mk(kSelectionMerge, {RJ, 0}));
        put(o, mk(kBranchConditional, {c, L.H, RS}));
        // RS / RJ go right after the merge block M.
        Words t;
        put(t, mk(kLabel, {RS}));
        for (auto& [ov, val] : L.fstores) {
            uint32_t var = 0;
            for (auto& [v, tv] : L.tstores)
                if (tv == val) var = v;
            const uint32_t ty = W(def_at_.at(val), 1), lv = fresh();
            put(t, mk(kLoad, {ty, lv, var}));
            put(t, mk(kStore, {ov, lv}));
        }
        put(t, mk(kBranch, {RJ}));
        put(t, mk(kLabel, {RJ}));
        put(t, mk(kBranch, {L.X}));
        tail.push_back(std::move(t));
        return o;
    }

    void emit() {
        rj_.assign(loops_.size(), 0);
        std::unordered_map<size_t, size_t> before, p_fix, m_fix;  // instruction index -> loop
        std::vector<Words> pro, tail;
        for (size_t l = 0; l < loops_.size(); ++l) {
            pro.push_back(prologue(loops_[l], tail));
            before[loops_[l].h_label] = l;
            p_fix[loops_[l].p_branch] = l;
            m_fix[loops_[l].m_branch] = l;
        }
        Words out(w_.begin(), w_.begin() + 5);
        for (size_t i = 0; i < ins_.size(); ++i) {
            if (auto b = before.find(i); b != before.end()) put(out, pro[b->second]);
            Words cp(w_.begin() + static_cast<std::ptrdiff_t>(ins_[i].off),
                     w_.begin() + static_cast<std::ptrdiff_t>(ins_[i].off + ins_[i].n));
            if (auto p = p_fix.find(i); p != p_fix.end()) {
                // preheader enters the 4x loop: its header label is the first word of the prologue
                cp[1] = pro[p->second][1];
            }
            const auto m = m_fix.find(i);
            if (m != m_fix.end()) cp[1] = rj_[m->second];  // remainder loop exits to RJ
            put(out, cp);
            if (m != m_fix.end()) put(out, tail[m->second]);  // RS, RJ right after the merge block
        }
        out[3] = w_[3];
        w_.swap(out);
    }

    Words& w_;
    std::vector<Inst> ins_;
    std::unordered_map<uint32_t, size_t> label_at_, def_at_;
    std::unordered_map<uint32_t, uint32_t> konst_;
    std::vector<Loop> loops_;
    std::vector<uint32_t> rj_;
    bool in_fn_ = false;
    size_t first_fn_ = 0;
};

}  // namespace

uint32_t unroll_depth_sum_loops_spirv(std::vector<uint32_t>& words) { return Unroller(words).run(); }

void maybe_unroll_depth_filters(const MetallibFunction& fn, std::vector<uint32_t>& spirv) {
    static const int mode = [] {
        const char* e = std::getenv("CYP_DEPTH_UNROLL");
        if (!e || !*e || *e == '0') return 0;
        return std::strcmp(e, "all") == 0 ? 2 : 1;
    }();
    if (!mode) return;
    if (mode == 1) {
        const std::string h = shader_hash_hex(fn, 6);
        if (h != "3b8a368ed1eb" && h != "61763dd60503") return;
    }
    static std::atomic<uint64_t> mods{0};
    const uint32_t n = unroll_depth_sum_loops_spirv(spirv);
    const uint64_t m = n ? mods.fetch_add(1, std::memory_order_relaxed) + 1 : 0;
    if (mode == 1 || (m && (m <= 64 || m % 64 == 0)))
        CYP_LOGI(kTag, "depth_unroll %s:%s (%s): %u loops unrolled x4 | totals %llu shaders", shader_stage_tag(fn.stage),
                 shader_hash_hex(fn, 6).c_str(), fn.name.c_str(), n, static_cast<unsigned long long>(m));
}

}  // namespace cyport::gfx::metal
