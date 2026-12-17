// P36 skin_reuse (marker cyport_skin_reuse -> CYP_SKIN_REUSE). The game's skinned G-buffer vertex shaders
// (vs:914dc6801ecd / vs:97b59035d22d with 8 bones, vs:ae3e0fd2c09a / vs:00964bbe6fea with 4) load every bone matrix
// unconditionally: per bone index (a component of a uint4 vertex attribute) 12 scalar PhysicalStorageBuffer loads
// (3 float4 rows), all bones in one straight-line block. Unused slots usually repeat an index, so the same matrix
// is fetched again. The pass wraps the loads of bone k in
//     if (idx_k == idx_ref) {} else { <bone k address math + loads> }   ->  OpPhi(ref values, new values)
// where ref is the previous slot of the same uint4 (i1.y -> i1.x), or else the bone loaded right before.
//
// Bit-exactness: a bone's span (first instruction depending on its index .. its last load) is transformed only when
// it is isomorphic to the reference bone's span: the same opcodes, types and literals, in-span operands at the same
// positions, idx_k in place of idx_ref, every other operand the very same SSA id. With idx_k == idx_ref every value
// of the span therefore equals the reference's value at the same position (the same addresses; loads only from
// read-only storage classes, and the pass refuses modules that write any memory but Function / Private / Output).
// The phi takes exactly those values, so weights, the FP32 multiply/add order and all later code are untouched.
#include "spirv_relaxed.hpp"

#include <algorithm>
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
    kUndef = 1, kExtInst = 12, kTypeBool = 20, kTypePointer = 32, kFunction = 54, kFunctionEnd = 56,
    kFunctionCall = 57, kVariable = 59, kLoad = 61, kStore = 62, kCopyMemory = 63, kCopyMemorySized = 64,
    kAccessChain = 65, kInBoundsAccessChain = 66, kPtrAccessChain = 67, kInBoundsPtrAccessChain = 70,
    kDecorate = 71, kDecorateId = 332, kDecorateString = 5632, kVectorShuffle = 79, kCompositeConstruct = 80,
    kCompositeExtract = 81, kCompositeInsert = 82, kCopyObject = 83, kImageWrite = 99, kIEqual = 170, kPhi = 245,
    kLoopMerge = 246, kSelectionMerge = 247, kLabel = 248, kBranch = 249, kBranchConditional = 250,
};
// Storage classes.
constexpr uint32_t kScUniformConstant = 0, kScInput = 1, kScUniform = 2, kScOutput = 3, kScPrivate = 6,
                   kScFunction = 7, kScPushConstant = 9, kScStorageBuffer = 12, kScPhysical = 5349;

bool is_terminator(uint16_t op) { return op == kBranch || op == kBranchConditional || (op >= 251 && op <= 255); }

// Function-body instructions with <result type> <result id>.
bool has_type_result(uint16_t op) {
    if (op == kUndef || op == kExtInst || op == 55 || op == kFunctionCall || op == kVariable || op == 60 ||
        op == kLoad || (op >= kAccessChain && op <= 67) || op == kInBoundsPtrAccessChain || op == kPhi)
        return true;
    if (op >= 77 && op <= 84) return true;
    if (op >= 86 && op <= 107) return op != kImageWrite;
    if (op >= 109 && op <= 152) return op != 125;
    if (op >= 154 && op <= 191) return true;
    if (op >= 194 && op <= 205) return true;
    if (op >= 207 && op <= 215) return true;
    if (op >= 227 && op <= 242) return op != 228;
    if (op >= 333 && op <= 366) return true;
    return op == 400 || op == 5381;
}

// Pure instructions a span may hold (all <type> <result>): conversions (bitcast, u->ptr), integer / float
// arithmetic, comparisons, logic, select, bit operations, access chains, composites, copies, GLSL ext insts, loads.
bool span_op_ok(uint16_t op) {
    return (op >= 109 && op <= 124) || (op >= 126 && op <= 152) || (op >= 154 && op <= 191) ||
           (op >= 194 && op <= 205) || op == kAccessChain || op == kInBoundsAccessChain || op == kPtrAccessChain ||
           op == kInBoundsPtrAccessChain || (op >= kVectorShuffle && op <= kCopyObject) || op == kExtInst ||
           op == kLoad;
}

// Is word k (k >= 3: after type and result) of a span instruction an id? Literal positions of span_op_ok ops.
bool operand_is_id(uint16_t op, uint32_t k) {
    switch (op) {
        case kCompositeExtract: return k == 3;
        case kCompositeInsert: return k == 3 || k == 4;
        case kVectorShuffle: return k == 3 || k == 4;
        case kExtInst: return k != 4;
        case kLoad: return k == 3;
        default: return true;
    }
}

struct Inst {
    size_t at;
    uint16_t op, n;
};

struct Bone {
    uint32_t idx = 0, vec = 0, comp = 0, bit = 0;
    size_t start = 0, end = 0;  // span: instruction indices [start, end]
    int ref = -1;               // bone index of the reference, -1 = untouched
    std::vector<size_t> need;   // span positions that get a phi
};

class SkinReuse {
public:
    explicit SkinReuse(std::vector<uint32_t>& w) : w_(w) {}

    uint32_t run() {
        if (w_.size() < 5 || w_[0] != kMagic || !parse()) return 0;
        uint32_t total = 0;
        std::vector<std::vector<Bone>> plans(blocks_.size());
        for (size_t b = 0; b < blocks_.size(); ++b) total += plan_block(b, plans[b]);
        if (total) emit(plans);
        return total;
    }

private:
    struct Block {
        size_t label, end;  // instruction index of OpLabel / terminator
        size_t fn;          // index of the function's OpFunction
    };

    uint32_t word(size_t i, uint32_t k) const { return w_[ins_[i].at + k]; }

    bool parse() {
        size_t fn = 0, cur = SIZE_MAX;
        for (size_t i = 5; i < w_.size();) {
            const uint16_t op = static_cast<uint16_t>(w_[i] & 0xffff), n = static_cast<uint16_t>(w_[i] >> 16);
            if (n == 0 || i + n > w_.size()) return false;
            const size_t ix = ins_.size();
            ins_.push_back({i, op, n});
            if (op == kTypeBool) bool_ = w_[i + 1];
            if (op == kTypePointer && n >= 3) ptr_sc_[w_[i + 1]] = w_[i + 2];
            if ((op == kDecorate || op == kDecorateId || op == kDecorateString) && n >= 2) decorated_.insert(w_[i + 1]);
            if (op == kFunction) {
                fn = ix;
                if (first_fn_ == SIZE_MAX) first_fn_ = ix;
                in_fn_ = true;
            }
            if (op == kFunctionEnd) in_fn_ = false;
            if (op == kLoopMerge && n >= 3) continue_targets_.insert(w_[i + 2]);
            if (op == kLabel) cur = ix;
            if (is_terminator(op) && cur != SIZE_MAX) {
                blocks_.push_back({cur, ix, fn});
                cur = SIZE_MAX;
            }
            // Types and results: globals (variables, constants) and function bodies.
            const bool tr = in_fn_ ? (op != kFunction && has_type_result(op)) : (op == kVariable || (op >= 41 && op <= 52));
            if ((tr || op == kFunction) && n >= 3) {
                type_of_[w_[i + 2]] = w_[i + 1];
                def_[w_[i + 2]] = ix;
            }
            if (in_fn_ && !memory_ok(ix)) return false;
            i += n;
        }
        return first_fn_ != SIZE_MAX;
    }

    uint32_t sc_of_ptr(uint32_t id) const {
        const auto t = type_of_.find(id);
        if (t == type_of_.end()) return UINT32_MAX;
        const auto s = ptr_sc_.find(t->second);
        return s == ptr_sc_.end() ? UINT32_MAX : s->second;
    }

    // The module may write only Function / Private / Output memory, so every load of the read-only classes sees
    // the same value wherever it runs.
    bool memory_ok(size_t i) const {
        const uint16_t op = ins_[i].op;
        if (op == kCopyMemory || op == kCopyMemorySized || op == kImageWrite || op == kFunctionCall) return false;
        if (op >= 227 && op <= 242) return false;  // atomics
        if (op == kStore) {
            const uint32_t sc = sc_of_ptr(word(i, 1));
            return sc == kScFunction || sc == kScPrivate || sc == kScOutput;
        }
        return true;
    }

    // Candidate bone index: an integer component of a vector loaded from an Input variable (a vertex attribute).
    bool index_candidate(size_t i, uint32_t& vec, uint32_t& comp) const {
        if (ins_[i].op != kCompositeExtract || ins_[i].n != 5) return false;
        const auto d = def_.find(word(i, 3));
        if (d == def_.end() || ins_[d->second].op != kLoad) return false;
        const auto v = def_.find(word(d->second, 3));
        if (v == def_.end() || ins_[v->second].op != kVariable || word(v->second, 3) != kScInput) return false;
        vec = word(i, 3);
        comp = word(i, 4);
        return true;
    }

    bool load_ok(size_t i) const {
        if (ins_[i].n > 4) {
            const uint32_t mask = word(i, 4);
            if (mask & ~0x6u) return false;  // only Aligned / Nontemporal (no Volatile, no availability scopes)
        }
        const uint32_t sc = sc_of_ptr(word(i, 3));
        return sc == kScPhysical || sc == kScStorageBuffer || sc == kScUniform || sc == kScPushConstant ||
               sc == kScInput || sc == kScUniformConstant;
    }

    // Span k isomorphic to span r with idx_k standing for idx_r (see the file comment).
    bool iso(const Bone& k, const Bone& r) const {
        if (k.end - k.start != r.end - r.start) return false;
        std::unordered_map<uint32_t, size_t> pk, pr;  // in-span result id -> position
        for (size_t p = 0; p <= k.end - k.start; ++p) {
            const size_t a = k.start + p, b = r.start + p;
            if (ins_[a].op != ins_[b].op || ins_[a].n != ins_[b].n || word(a, 1) != word(b, 1)) return false;
            for (uint32_t q = 3; q < ins_[a].n; ++q) {
                const uint32_t x = word(a, q), y = word(b, q);
                if (!operand_is_id(ins_[a].op, q)) {
                    if (x != y) return false;
                    continue;
                }
                const auto ix = pk.find(x);
                const auto iy = pr.find(y);
                if (ix != pk.end() || iy != pr.end()) {
                    if (ix == pk.end() || iy == pr.end() || ix->second != iy->second) return false;
                } else if (x == k.idx || y == r.idx) {
                    if (x != k.idx || y != r.idx) return false;
                } else if (x != y) {
                    return false;
                }
            }
            pk[word(a, 2)] = p;
            pr[word(b, 2)] = p;
        }
        return true;
    }

    uint32_t plan_block(size_t b, std::vector<Bone>& bones) {
        const Block& bl = blocks_[b];
        size_t last = bl.end;  // first instruction that stays at the block end (merge + terminator)
        if (last > bl.label + 1 && (ins_[last - 1].op == kSelectionMerge || ins_[last - 1].op == kLoopMerge)) --last;
        if (last < bl.end && ins_[last].op == kLoopMerge) return 0;  // a loop header cannot be split
        if (continue_targets_.count(word(bl.label, 1))) return 0;
        std::unordered_map<uint32_t, uint32_t> bit;  // candidate id -> bit
        std::vector<Bone> cand;
        // Candidates used in this block (defined anywhere).
        for (size_t i = bl.label + 1; i < last; ++i) {
            if (!has_type_result(ins_[i].op)) continue;
            for (uint32_t q = 3; q < ins_[i].n; ++q) {
                const uint32_t x = word(i, q);
                if (bit.count(x) || cand.size() >= 64) continue;
                const auto d = def_.find(x);
                Bone c;
                if (d == def_.end() || !index_candidate(d->second, c.vec, c.comp)) continue;
                c.idx = x;
                c.bit = static_cast<uint32_t>(cand.size());
                bit[x] = c.bit;
                cand.push_back(c);
            }
        }
        if (cand.size() < 2) return 0;
        // Dependence on the candidates, through this block's instructions.
        std::unordered_map<uint32_t, uint64_t> mask;
        std::vector<uint64_t> imask(last, 0);
        for (size_t i = bl.label + 1; i < last; ++i) {
            const Inst& in = ins_[i];
            if (!has_type_result(in.op)) continue;
            uint64_t m = 0;
            for (uint32_t q = 3; q < in.n; ++q) {
                if (span_op_ok(in.op) && !operand_is_id(in.op, q)) continue;
                const uint32_t x = word(i, q);
                if (const auto it = bit.find(x); it != bit.end()) m |= 1ull << it->second;
                if (const auto it = mask.find(x); it != mask.end()) m |= it->second;
            }
            imask[i] = m;
            mask[word(i, 2)] = m;
        }
        std::vector<std::vector<size_t>> loads(cand.size());
        for (size_t i = bl.label + 1; i < last; ++i)
            if (ins_[i].op == kLoad)
                for (size_t c = 0; c < cand.size(); ++c)
                    if (imask[i] >> c & 1) loads[c].push_back(i);
        // Bones: candidates whose load sets are non-empty and minimal (a shared stride / base feeds every load).
        uint64_t bones_mask = 0;
        for (size_t c = 0; c < cand.size(); ++c) {
            if (loads[c].empty()) continue;
            bool minimal = true;
            for (size_t d = 0; d < cand.size() && minimal; ++d) {
                if (d == c || loads[d].empty()) continue;
                if (std::includes(loads[c].begin(), loads[c].end(), loads[d].begin(), loads[d].end())) minimal = false;
            }
            if (minimal) bones_mask |= 1ull << c;
        }
        for (size_t c = 0; c < cand.size(); ++c) {
            if (!(bones_mask >> c & 1)) continue;
            Bone bo = cand[c];
            bo.end = loads[c].back();
            for (size_t i = bl.label + 1; i <= bo.end; ++i)
                if (imask[i] >> c & 1) { bo.start = i; break; }
            bones.push_back(bo);
        }
        if (bones.size() < 2) return 0;
        std::sort(bones.begin(), bones.end(), [](const Bone& a, const Bone& z) { return a.start < z.start; });
        for (size_t k = 0; k < bones.size(); ++k) {
            if (k && bones[k].start <= bones[k - 1].end) return 0;  // interleaved bones: leave the block alone
            for (size_t i = bones[k].start; i <= bones[k].end; ++i) {
                if (!span_op_ok(ins_[i].op) || (ins_[i].op == kLoad && !load_ok(i)) ||
                    (imask[i] & bones_mask & ~(1ull << bones[k].bit)) || decorated_.count(word(i, 2)))
                    return 0;
            }
        }
        // References and the values each transformed span must hand on through a phi.
        uint32_t done = 0;
        for (size_t k = 1; k < bones.size(); ++k) {
            Bone& bk = bones[k];
            int pref = -1;
            for (size_t r = 0; r < k; ++r)
                if (bones[r].vec == bk.vec && bones[r].comp + 1 == bk.comp) pref = static_cast<int>(r);
            for (const int r : {pref, static_cast<int>(k) - 1}) {
                if (r < 0 || type_of_[bones[r].idx] != type_of_[bk.idx] || !iso(bk, bones[r])) continue;
                bk.ref = r;
                break;
            }
            if (bk.ref < 0) continue;
            for (size_t p = 0; p <= bk.end - bk.start; ++p)
                if (used_outside(b, bk.start + p, bk.start, bk.end)) bk.need.push_back(p);
            bool ptr = false;
            for (const size_t p : bk.need) ptr |= ptr_sc_.count(word(bk.start + p, 1)) != 0;
            if (ptr) {
                bk.ref = -1;
                bk.need.clear();
                continue;
            }
            ++done;
        }
        for (size_t k = bones.size(); k-- > 1;) {  // a transformed reference must also hand on what k takes from it
            Bone& bk = bones[k];
            if (bk.ref < 0 || bones[bk.ref].ref < 0) continue;
            auto& nr = bones[bk.ref].need;
            nr.insert(nr.end(), bk.need.begin(), bk.need.end());
            std::sort(nr.begin(), nr.end());
            nr.erase(std::unique(nr.begin(), nr.end()), nr.end());
        }
        return done;
    }

    // Any word of another instruction of the function equal to the id counts as a use (literals only add phis).
    bool used_outside(size_t b, size_t i, size_t s, size_t e) {
        const size_t fn = blocks_[b].fn;
        auto& uses = uses_[fn];
        if (uses.empty()) {
            for (size_t j = fn + 1; j < ins_.size() && ins_[j].op != kFunctionEnd; ++j) {
                const uint32_t from = has_type_result(ins_[j].op) ? 3 : 1;
                for (uint32_t q = from; q < ins_[j].n; ++q) uses[word(j, q)].push_back(j);
            }
            uses[0].push_back(0);  // mark built
        }
        const auto it = uses.find(word(i, 2));
        if (it == uses.end()) return false;
        for (const size_t j : it->second)
            if (j < s || j > e) return true;
        return false;
    }

    void put(std::vector<uint32_t>& o, uint16_t op, std::initializer_list<uint32_t> ops) {
        o.push_back(static_cast<uint32_t>(ops.size() + 1) << 16 | op);
        o.insert(o.end(), ops.begin(), ops.end());
    }

    void put_inst(std::vector<uint32_t>& o, size_t i) {
        o.insert(o.end(), w_.begin() + static_cast<std::ptrdiff_t>(ins_[i].at),
                 w_.begin() + static_cast<std::ptrdiff_t>(ins_[i].at + ins_[i].n));
    }

    void emit(const std::vector<std::vector<Bone>>& plans) {
        uint32_t bound = w_[3];
        std::vector<uint32_t> o(w_.begin(), w_.begin() + 5);
        const bool add_bool = bool_ == 0;
        if (add_bool) bool_ = bound++;
        std::unordered_map<size_t, size_t> block_at;  // label instruction index -> block
        for (size_t b = 0; b < blocks_.size(); ++b) block_at[blocks_[b].label] = b;
        std::unordered_map<uint32_t, uint32_t> tail;  // old label id -> label of its last part
        // Pass 1: block tails (phis elsewhere name a split block's last part as their predecessor).
        std::vector<std::vector<uint32_t>> m_label(blocks_.size()), l_label(blocks_.size()), c_id(blocks_.size());
        for (size_t b = 0; b < blocks_.size(); ++b) {
            for (const Bone& bo : plans[b]) {
                if (bo.ref < 0) continue;
                c_id[b].push_back(bound++);
                l_label[b].push_back(bound++);
                m_label[b].push_back(bound++);
            }
            if (!m_label[b].empty()) tail[word(blocks_[b].label, 1)] = m_label[b].back();
        }
        for (size_t i = 0; i < ins_.size();) {
            if (add_bool && i == first_fn_) put(o, kTypeBool, {bool_});
            const auto bi = block_at.find(i);
            if (bi == block_at.end() || m_label[bi->second].empty()) {
                if (ins_[i].op == kPhi) {
                    const size_t at = o.size();
                    put_inst(o, i);
                    for (uint32_t q = 4; q < ins_[i].n; q += 2)
                        if (const auto t = tail.find(o[at + q]); t != tail.end()) o[at + q] = t->second;
                } else {
                    put_inst(o, i);
                }
                ++i;
                continue;
            }
            const size_t b = bi->second;
            uint32_t cur = word(i, 1);
            size_t next = i, t = 0;
            for (const Bone& bo : plans[b]) {
                if (bo.ref < 0) continue;
                for (; next < bo.start; ++next) {
                    if (ins_[next].op == kPhi) {
                        const size_t at = o.size();
                        put_inst(o, next);
                        for (uint32_t q = 4; q < ins_[next].n; q += 2)
                            if (const auto tt = tail.find(o[at + q]); tt != tail.end()) o[at + q] = tt->second;
                    } else {
                        put_inst(o, next);
                    }
                }
                const Bone& rf = plans[b][static_cast<size_t>(bo.ref)];
                const uint32_t C = c_id[b][t], L = l_label[b][t], M = m_label[b][t];
                ++t;
                put(o, kIEqual, {bool_, C, bo.idx, rf.idx});
                put(o, kSelectionMerge, {M, 0});
                put(o, kBranchConditional, {C, M, L});
                put(o, kLabel, {L});
                std::unordered_map<uint32_t, uint32_t> ren;  // phi'd result id -> new id inside the branch
                for (const size_t p : bo.need) ren[word(bo.start + p, 2)] = bound++;
                for (size_t j = bo.start; j <= bo.end; ++j) {
                    const size_t at = o.size();
                    put_inst(o, j);
                    if (const auto r = ren.find(o[at + 2]); r != ren.end()) o[at + 2] = r->second;
                    for (uint32_t q = 3; q < ins_[j].n; ++q)
                        if (operand_is_id(ins_[j].op, q))
                            if (const auto r = ren.find(o[at + q]); r != ren.end()) o[at + q] = r->second;
                }
                put(o, kBranch, {M});
                put(o, kLabel, {M});
                for (const size_t p : bo.need) {
                    const uint32_t id = word(bo.start + p, 2);
                    put(o, kPhi, {word(bo.start + p, 1), id, word(rf.start + p, 2), cur, ren[id], L});
                }
                cur = M;
                next = bo.end + 1;
            }
            for (; next <= blocks_[b].end; ++next) put_inst(o, next);
            i = blocks_[b].end + 1;
        }
        o[3] = bound;
        w_.swap(o);
    }

    std::vector<uint32_t>& w_;
    std::vector<Inst> ins_;
    std::vector<Block> blocks_;
    std::unordered_map<uint32_t, uint32_t> type_of_, ptr_sc_;
    std::unordered_map<uint32_t, size_t> def_;
    std::unordered_set<uint32_t> decorated_, continue_targets_;
    std::unordered_map<size_t, std::unordered_map<uint32_t, std::vector<size_t>>> uses_;
    uint32_t bool_ = 0;
    size_t first_fn_ = SIZE_MAX;
    bool in_fn_ = false;
};

}  // namespace

uint32_t skin_reuse_spirv(std::vector<uint32_t>& words) { return SkinReuse(words).run(); }

bool maybe_skin_reuse(const MetallibFunction& fn, std::vector<uint32_t>& spirv) {
    static const int mode = [] {
        const char* e = std::getenv("CYP_SKIN_REUSE");
        if (!e || !*e || *e == '0') return 0;
        return std::strcmp(e, "all") == 0 ? 2 : 1;
    }();
    if (!mode || fn.stage != ShaderStage::Vertex) return false;
    const std::string h = shader_hash_hex(fn, 6);
    if (mode == 1 && h != "914dc6801ecd" && h != "97b59035d22d" && h != "ae3e0fd2c09a" && h != "00964bbe6fea")
        return false;
    static std::atomic<uint64_t> mods{0}, total{0};
    const uint32_t n = skin_reuse_spirv(spirv);
    const uint64_t m = n ? mods.fetch_add(1, std::memory_order_relaxed) + 1 : mods.load(std::memory_order_relaxed);
    const uint64_t t = total.fetch_add(n, std::memory_order_relaxed) + n;
    if (mode == 1 || (n && (m <= 64 || m % 64 == 0)))
        CYP_LOGI(kTag, "skin_reuse vs:%s (%s): %u bone loads made conditional | totals %llu shaders, %llu bones",
                 h.c_str(), fn.name.c_str(), n, static_cast<unsigned long long>(m),
                 static_cast<unsigned long long>(t));
    return n != 0;
}

}  // namespace cyport::gfx::metal
