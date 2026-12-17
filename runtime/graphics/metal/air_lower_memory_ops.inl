// air_lower_memory.cpp, part: GEP, LOAD, STORE and ATOMICRMW lowering.
// Included once by air_lower_memory.cpp at the original location: one translation unit,
// so everything above in air_lower_memory.cpp is visible here. Split without changing
// the compiled code; see docs/runtime-audit.md, phase 5.
void AirLowering::lower_gep(const AirInst& inst) {
    if (inst.args.empty()) return;
    uint32_t base_vi = inst.args[0];
    if (local_ptrs.count(base_vi) || multi_ptrs.count(base_vi)) {
        emit_local_gep(inst);
    } else {
        // PhysicalStorageBuffer u64 pointer arithmetic!
        auto has_guarded_ptr = [&](uint32_t vid) -> bool {
            if (vid >= mod.values.size()) return false;
            const auto& bv = mod.values[vid];
            if (bv.guarded_spv_id == 0) return false;
            if (struct_spill && vid < spill_escapes.size() && spill_escapes[vid] &&
                spill_def_bb[vid] != spill_cur_bb) {
                return false;
            }
            return true;
        };
        const bool base_has_guard = has_guarded_ptr(base_vi);
        uint32_t addr = base_has_guard ? mod.values[base_vi].guarded_spv_id : get_val(base_vi);
        uint32_t cur_air_t = inst.explicit_type;
        int64_t const_delta = 0;
        // Runtime indices with their element strides, emitted after the walk (u64 sum + full guard, or
        // a masked u32 word index off the guarded root).
        std::vector<std::pair<uint32_t, uint64_t>> dyn_terms;
        for (size_t k = 1; k < inst.args.size(); ++k) {
            uint32_t idx_vid = inst.args[k];
            const auto& idx_av = mod.values[idx_vid];
            const bool is_const_idx =
                (idx_av.kind == AirValue::Const && idx_av.ce_rec_code == 0 && !idx_av.is_undef);
            if (k == 1) {
                uint64_t stride = air_type_byte_size(mod, cur_air_t);
                if (is_const_idx) {
                    const_delta += idx_av.i_val * static_cast<int64_t>(stride);
                } else {
                    dyn_terms.emplace_back(idx_vid, stride);
                }
            } else if (cur_air_t < mod.types.size()) {
                const auto& ct = mod.types[cur_air_t];
                if (ct.kind == AirType::Struct) {
                    uint32_t fidx = static_cast<uint32_t>(idx_av.u_val);
                    uint64_t foff = air_struct_field_offset(mod, cur_air_t, fidx);
                    const_delta += static_cast<int64_t>(foff);
                    cur_air_t = (fidx < ct.elems.size()) ? ct.elems[fidx] : 0;
                } else if (ct.kind == AirType::Array || ct.kind == AirType::Vector) {
                    uint32_t et = ct.elems.empty() ? 0 : ct.elems[0];
                    uint64_t stride = air_type_byte_size(mod, et);
                    if (is_const_idx) {
                        const_delta += idx_av.i_val * static_cast<int64_t>(stride);
                    } else {
                        dyn_terms.emplace_back(idx_vid, stride);
                    }
                    cur_air_t = et;
                }
            }
        }
        const bool has_dynamic = !dyn_terms.empty();
        struct {
            uint32_t guarded_off, guarded_root, guarded_dyn, guard_mask;
            bool dyn_signed;
            uint32_t dyn_base;
        } const bv{mod.values[base_vi].guarded_off,        mod.values[base_vi].guarded_root,
                   mod.values[base_vi].guarded_dyn,        mod.values[base_vi].guard_mask,
                   mod.values[base_vi].guarded_dyn_signed, mod.values[base_vi].guarded_dyn_base};
        // Root-relative dynamic path: guarded base with a known root mask, every runtime index a 32/64-bit
        // integer times a stride that is a whole number of words, and a non-negative constant part.
        // Constant addends of an index (i + 1, (i << 2) | 3) move into the constant part, so arr[i] and
        // arr[i + 1] share one masked word index and their loads can be merged (ldg.4).
        // The 32-bit word sum equals the true offset mod 2^32 either way, so the split is exact for
        // a zext'ed (uint) index too; through a sext the remaining value decides signedness.
        int64_t const_total_delta = const_delta;
        struct PeeledTerm {
            uint32_t vid;
            uint64_t stride;
            bool nonneg;  // known non-negative regardless of is_nonneg(vid) (peeled through a zext)
        };
        std::vector<PeeledTerm> peeled_terms;
        for (const auto& [idx_vid0, stride0] : dyn_terms) peeled_terms.push_back({idx_vid0, stride0, false});
        auto const_val = [&](uint32_t c, int64_t& out) {
            const AirValue& cv = mod.values[c];
            if (cv.kind != AirValue::Const || cv.ce_rec_code != 0 || !cv.elems.empty() || cv.is_undef)
                return false;
            out = cv.i_val;
            return true;
        };
        for (auto& pt : peeled_terms) {
            uint32_t& idx_vid = pt.vid;
            const uint64_t stride = pt.stride;
            for (int peel = 0; peel < 6; ++peel) {
                const AirInst* di = def_of(idx_vid);
                if (di != nullptr && di->rec_code == 3 /* CAST */ && (di->op_kind == 1 || di->op_kind == 2) &&
                    !di->args.empty()) {
                    // zext / sext of an i32 add/or: step into it.
                    const uint32_t src = di->args[0];
                    const uint32_t st = mod.values[src].type_id;
                    const AirInst* si = def_of(src);
                    if (st >= mod.types.size() || mod.types[st].kind != AirType::Int || mod.types[st].bits != 32 ||
                        si == nullptr || si->rec_code != 2 || (si->op_kind != 0 && si->op_kind != 11)) {
                        break;
                    }
                    if (di->op_kind == 1) pt.nonneg = true;
                    idx_vid = src;
                    continue;
                }
                if (di == nullptr || di->rec_code != 2 /* BINOP */ || di->args.size() < 2) break;
                int64_t c = 0;
                uint32_t rest = ~0u;
                if (di->op_kind == 0 /* add */) {
                    if (const_val(di->args[1], c)) rest = di->args[0];
                    else if (const_val(di->args[0], c)) rest = di->args[1];
                } else if (di->op_kind == 11 /* or */ && const_val(di->args[1], c) && c >= 0) {
                    // (x << k) | c with c < 2^k: the or is an add.
                    const AirInst* si = def_of(di->args[0]);
                    int64_t k = 0;
                    if (si != nullptr && si->rec_code == 2 && si->op_kind == 7 /* shl */ &&
                        si->args.size() >= 2 && const_val(si->args[1], k) && k > 0 && k < 31 &&
                        c < (int64_t{1} << k)) {
                        rest = di->args[0];
                    }
                }
                if (rest == ~0u || c <= 0) break;
                const int64_t add = c * static_cast<int64_t>(stride);
                if (const_total_delta + add > static_cast<int64_t>(kMaxGuardedOffsetDyn)) break;
                const_total_delta += add;
                idx_vid = rest;
            }
        }
        const int64_t total_const = static_cast<int64_t>(bv.guarded_off) + const_total_delta;
        bool dyn_ok = has_dynamic && base_has_guard && bv.guard_mask != 0 && bv.guarded_root != 0 &&
                      const_delta >= 0 && total_const <= static_cast<int64_t>(kMaxGuardedOffsetDyn);
        // The word offset is unsigned (root-relative loads: Turnip zero-extends their 32-bit offset) when
        // every index is provably non-negative; otherwise it is sign-extended into a 64-bit base.
        bool dyn_signed = bv.dyn_signed;
        for (const auto& [idx_vid, stride, known_nonneg] : peeled_terms) {
            if (!dyn_ok) break;
            const uint32_t itid = mod.values[idx_vid].type_id;
            const bool int_ok = itid < mod.types.size() && mod.types[itid].kind == AirType::Int &&
                                (mod.types[itid].bits == 32 || mod.types[itid].bits == 64);
            dyn_ok = int_ok && stride != 0 && (stride % 4) == 0 && stride / 4 <= 0x7FFFFFFFull;
            if (dyn_ok && !known_nonneg && !is_nonneg(idx_vid)) dyn_signed = true;
        }
        if (dyn_ok) {
            uint32_t words = bv.guarded_dyn;  // 0 = none yet
            for (const auto& [idx_vid, stride, known_nonneg] : peeled_terms) {
                const uint32_t itid = mod.values[idx_vid].type_id;
                const uint32_t iv = get_val(idx_vid);
                uint32_t iv32 = iv;  // AIR i32 maps to t_u32
                if (mod.types[itid].bits == 64) {
                    iv32 = spv.alloc_id();
                    spv.emit_op(113 /* OpUConvert */, {t_u32, iv32, iv});  // low word
                }
                uint32_t term = iv32;
                if (stride != 4) {
                    term = spv.alloc_id();
                    spv.emit_op(132 /* OpIMul */,
                                {t_u32, term, iv32, spv.const_u32(static_cast<uint32_t>(stride / 4))});
                }
                if (words == 0) {
                    words = term;
                } else {
                    const uint32_t s = spv.alloc_id();
                    spv.emit_op(128 /* OpIAdd */, {t_u32, s, words, term});
                    words = s;
                }
            }
            // Redirected root (mask kDynNullWordMask): masked is a small non-negative index either way.
            const uint32_t masked = spv.alloc_id();
            spv.emit_op(199 /* OpBitwiseAnd */, {t_u32, masked, words, bv.guard_mask});
            // Generic consumers (stores, atomics, pointer casts) get root + 4 * masked + const as a u64.
            const uint32_t sh = spv.alloc_id();
            spv.emit_op(196 /* OpShiftLeftLogical */, {t_u32, sh, masked, spv.const_u32(2)});
            uint32_t a64 = 0;
            uint32_t dyn_base = 0;
            if (!dyn_signed) {
                uint32_t off32 = sh;
                if (total_const != 0) {
                    off32 = spv.alloc_id();
                    spv.emit_op(128 /* OpIAdd */,
                                {t_u32, off32, sh, spv.const_u32(static_cast<uint32_t>(total_const))});
                }
                const uint32_t off64 = spv.alloc_id();
                spv.emit_op(113 /* OpUConvert */, {t_u64, off64, off32});
                a64 = spv.alloc_id();
                spv.emit_op(128 /* OpIAdd */, {t_u64, a64, bv.guarded_root, off64});
            } else {
                // root + sext64(4 * words): the base loads index with constant word offsets.
                const uint32_t off64 = spv.alloc_id();
                spv.emit_op(114 /* OpSConvert */, {t_u64, off64, sh});
                dyn_base = spv.alloc_id();
                spv.emit_op(128 /* OpIAdd */, {t_u64, dyn_base, bv.guarded_root, off64});
                a64 = dyn_base;
                if (total_const != 0) {
                    a64 = spv.alloc_id();
                    spv.emit_op(128 /* OpIAdd */,
                                {t_u64, a64, dyn_base, spv.const_u64(static_cast<uint64_t>(total_const))});
                }
            }
            const uint32_t root = bv.guarded_root;
            const uint32_t mask = bv.guard_mask;
            auto& dst_v = mod.values[inst.val_idx];
            dst_v.spv_id = a64;
            dst_v.guarded_spv_id = a64;
            dst_v.guarded_off = static_cast<uint32_t>(total_const);
            dst_v.guarded_root = root;
            dst_v.guarded_dyn = masked;
            dst_v.guarded_dyn_signed = dyn_signed;
            dst_v.guarded_dyn_base = dyn_base;
            dst_v.guard_mask = mask;
            dst_v.spv_type = t_u64;
            dst_v.is_physical_ptr = true;
            return;
        }
        // Generic path: the index values as written (peeled constant addends are not used here).
        // GEP indices are signed (LLVM: narrower indices are sign-extended to the pointer width). Zero-extending
        // an i32 -1 with a 16-byte stride put the address 64 GiB past the buffer: the UCHE page faults at
        // 0x51_xxxx_xxxx (buffers at 0x41_...) seen in every Turnip run, and the DEVICE_LOST hangs (cache v47).
        for (const auto& [idx_vid, stride] : dyn_terms) {
            uint32_t iv64 = ensure_s64(get_val(idx_vid), mod.values[idx_vid].type_id);
            uint32_t mul_id = spv.alloc_id();
            spv.emit_op(132 /* OpIMul */, {t_u64, mul_id, iv64, spv.const_u64(stride)});
            uint32_t nxt = spv.alloc_id();
            spv.emit_op(128 /* OpIAdd */, {t_u64, nxt, addr, mul_id});
            addr = nxt;
        }
        if (const_delta != 0) {
            uint32_t nxt = spv.alloc_id();
            spv.emit_op(128 /* OpIAdd */, {t_u64, nxt, addr, spv.const_u64(static_cast<uint64_t>(const_delta))});
            addr = nxt;
        }
        auto& dst_v = mod.values[inst.val_idx];
        const uint32_t const_limit = bv.guarded_dyn != 0 ? kMaxGuardedOffsetDyn : kMaxGuardedOffset;
        if (!has_dynamic && base_has_guard && const_delta >= 0 &&
            static_cast<uint64_t>(bv.guarded_off) + static_cast<uint64_t>(const_delta) <= const_limit) {
            dst_v.spv_id = addr;
            dst_v.guarded_spv_id = addr;
            dst_v.guarded_off = bv.guarded_off + static_cast<uint32_t>(const_delta);
            dst_v.guarded_root = bv.guarded_root;
            dst_v.guarded_dyn = bv.guarded_dyn;
            dst_v.guarded_dyn_signed = bv.dyn_signed;
            dst_v.guarded_dyn_base = bv.dyn_base;
            dst_v.guard_mask = bv.guard_mask;
        } else {
            dst_v.guarded_dyn_signed = false;
            dst_v.guarded_dyn_base = 0;
            uint32_t gaddr = guard_addr(addr, &dst_v.guard_mask);
            dst_v.spv_id = gaddr;
            dst_v.guarded_spv_id = gaddr;
            dst_v.guarded_off = 0;
            dst_v.guarded_root = gaddr;
            dst_v.guarded_dyn = 0;
        }
        dst_v.spv_type = t_u64;
        dst_v.is_physical_ptr = true;
    }
}

void AirLowering::lower_load(const AirInst& inst) {
    if (inst.args.empty()) return;
    uint32_t pvi = inst.args[0];
    uint32_t res_t = map_type(inst.explicit_type);
    uint32_t out_id = spv.alloc_id();
    if (auto rit = resolved_k.find(inst.val_idx); rit != resolved_k.end() && res_t == t_u64) {
        // CYP_RESOLVE_PTRS: the runtime resolved this argument-buffer pointer on the CPU for the draw.
        const uint32_t k = rit->second;
        const bool frag = fn.stage == ShaderStage::Fragment;
        const uint32_t n_inline = frag ? kPcResolvedInlineB : kPcResolvedInlineA;
        auto pc_load = [&](uint32_t member) {
            const uint32_t bp = spv.alloc_id();
            spv.emit_op(65 /* OpAccessChain */,
                        {spv.type_pointer(kSpvStoragePushConstant, t_u64), bp, var_pc, spv.const_u32(member)});
            const uint32_t v = spv.alloc_id();
            spv.emit_op(61 /* OpLoad */, {t_u64, v, bp});
            return v;
        };
        if (k < n_inline) {
            out_id = pc_load(kPcFirstResolvedInline + (frag ? kPcResolvedInlineA : 0u) + k);
        } else {
            const uint32_t table = pc_load(frag ? kPcResolvedBdaB : kPcResolvedBdaA);
            const uint32_t addr = spv.alloc_id();
            spv.emit_op(128 /* OpIAdd */, {t_u64, addr, table, spv.const_u64(8ULL * (k - n_inline))});
            out_id = emit_stage_args_load(t_u64, 8, addr);
        }
        AirValue& dv = mod.values[inst.val_idx];
        dv.is_physical_ptr = true;
        dv.guarded_spv_id = guard_addr(out_id, &dv.guard_mask);
        dv.guarded_off = 0;
        dv.guarded_dyn = 0;
        dv.guarded_dyn_signed = false;
        dv.guarded_dyn_base = 0;
        dv.guarded_root = dv.guarded_spv_id;
        dv.spv_id = out_id;
        dv.spv_type = res_t;
        return;
    }
    if (auto mit = multi_ptrs.find(pvi); mit != multi_ptrs.end()) {
        // Load every candidate and keep the selected one.
        const MultiLocalPtr& m = mit->second;
        const uint32_t et = multi_elem(m);
        const uint32_t eb = spv.numeric_type_bits(et);
        if ((et != res_t && (eb == 0 || eb != spv.numeric_type_bits(res_t))) ||
            (m.roots.size() > 1 && eb == 0)) {
            fail_reason = "Load type through a phi/select of local pointers";
            return;
        }
        const std::vector<uint32_t> chains = multi_chains(m);
        uint32_t v = spv.alloc_id();
        spv.emit_op(61 /* OpLoad */, {et, v, chains[0]});
        for (size_t c = 1; c < chains.size(); ++c) {
            const uint32_t lc = spv.alloc_id();
            spv.emit_op(61 /* OpLoad */, {et, lc, chains[c]});
            const uint32_t eq = multi_is(m, c);
            const uint32_t nv = spv.alloc_id();
            spv.emit_op(169 /* OpSelect */, {et, nv, eq, lc, v});
            v = nv;
        }
        if (et == res_t) {
            out_id = v;
        } else {
            spv.emit_op(124 /* OpBitcast */, {res_t, out_id, v});
        }
        mod.values[inst.val_idx].spv_id = out_id;
        mod.values[inst.val_idx].spv_type = res_t;
        return;
    }
    if (local_ptrs.count(pvi)) {
        uint32_t et = local_ptrs[pvi].elem_spv_type;
        if (et != 0 && et != res_t && spv.numeric_type_bits(res_t) != 0 &&
            spv.numeric_type_bits(et) != spv.numeric_type_bits(res_t)) {
            // Scalar load from an aggregate / wider-vector base address = its first element.
            auto [leaf_ptr, leaf_t] = first_leaf_ptr(local_ptrs[pvi], spv.numeric_type_bits(res_t));
            if (leaf_t == res_t || spv.numeric_type_bits(leaf_t) == spv.numeric_type_bits(res_t)) {
                uint32_t raw = spv.alloc_id();
                spv.emit_op(61 /* OpLoad */, {leaf_t, raw, leaf_ptr});
                if (leaf_t == res_t) {
                    out_id = raw;
                } else {
                    spv.emit_op(124 /* OpBitcast */, {res_t, out_id, raw});
                }
                mod.values[inst.val_idx].spv_id = out_id;
                mod.values[inst.val_idx].spv_type = res_t;
                return;
            }
        }
        if (et != 0 && et != res_t) {
            // Type-punned load (e.g. i32 from a float array element): load + bitcast.
            auto same_width = [&](uint32_t x, uint32_t y) {
                auto norm = [&](uint32_t t) -> uint32_t {
                    if (t == t_f32 || t == t_i32) return t_u32;
                    for (uint32_t n = 2; n <= 4; ++n) {
                        if (t == spv.type_vector(t_f32, n)) return spv.type_vector(t_u32, n);
                    }
                    return t;
                };
                return norm(x) == norm(y);
            };
            if (!same_width(et, res_t)) {
                fail_reason = "Mismatched local load type";
                return;
            }
            uint32_t raw = spv.alloc_id();
            spv.emit_op(61 /* OpLoad */, {et, raw, local_ptrs[pvi].spv_ptr});
            spv.emit_op(124 /* OpBitcast */, {res_t, out_id, raw});
        } else {
            spv.emit_op(61 /* OpLoad */, {res_t, out_id, local_ptrs[pvi].spv_ptr});
        }
    } else {
        // The alignment the load states (none: the type's ABI alignment). Until cache v43 it was
        // min(16, size), stronger than AIR promises for e.g. a <4 x i32> raw-buffer load at align 4.
        const uint64_t align = inst.align ? inst.align : air_type_align(mod, inst.explicit_type);
        const bool ptr_preguarded =
            pvi < mod.values.size() && mod.values[pvi].guarded_spv_id != 0 &&
            !(struct_spill && pvi < spill_escapes.size() && spill_escapes[pvi] &&
              spill_def_bb[pvi] != spill_cur_bb);
        // A signed dynamic offset is already folded into guarded_dyn_base (64-bit), the load indexes
        // it with constant words only.
        uint32_t root_id = 0;
        const bool ro = is_constant_ptr(pvi);  // read-only Block access (see ro_block_ptr_type)
        if (ptr_preguarded && align >= 4) {  // emit_root_load reads whole words (Aligned 4)
            const AirValue& pv = mod.values[pvi];  // emit_root_load does not touch mod.values
            root_id = pv.guarded_dyn_signed
                          ? emit_root_load(inst.explicit_type, res_t, pv.guarded_dyn_base, pv.guarded_off, 0,
                                           ro)
                          : emit_root_load(inst.explicit_type, res_t, pv.guarded_root, pv.guarded_off,
                                           pv.guarded_dyn, ro);
        }
        if (root_id != 0) {
            out_id = root_id;
        } else if (ptr_preguarded) {
            out_id = emit_phys_load(res_t, align, mod.values[pvi].guarded_spv_id, true, ro);
        } else {
            out_id = emit_phys_load(res_t, align, get_val(pvi), false, ro);
        }
        if (inst.explicit_type < mod.types.size() && mod.types[inst.explicit_type].kind == AirType::Pointer) {
            mod.values[inst.val_idx].is_physical_ptr = true;
            mod.values[inst.val_idx].guarded_spv_id =
                guard_addr(out_id, &mod.values[inst.val_idx].guard_mask);
            mod.values[inst.val_idx].guarded_off = 0;
            mod.values[inst.val_idx].guarded_dyn = 0;
            mod.values[inst.val_idx].guarded_dyn_signed = false;
            mod.values[inst.val_idx].guarded_dyn_base = 0;
            mod.values[inst.val_idx].guarded_root = mod.values[inst.val_idx].guarded_spv_id;
        }
    }
    mod.values[inst.val_idx].spv_id = out_id;
    mod.values[inst.val_idx].spv_type = res_t;
}

void AirLowering::lower_store(const AirInst& inst) {
    if (inst.args.size() < 2) return;
    uint32_t pvi = inst.args[0];
    uint32_t vvi = inst.args[1];
    // LLVM 15 STORE arg ordering: check whether args[0] is value & args[1] is pointer
    if (!local_ptrs.count(pvi) && !multi_ptrs.count(pvi) && !mod.values[pvi].is_physical_ptr &&
        (local_ptrs.count(vvi) || multi_ptrs.count(vvi) || mod.values[vvi].is_physical_ptr)) {
        std::swap(pvi, vvi);
    }
    if (multi_ptrs.count(vvi)) {
        fail_reason = "Store of a phi/select of local pointers";
        return;
    }
    uint32_t val_id = get_val(vvi);
    if (auto mit = multi_ptrs.find(pvi); mit != multi_ptrs.end()) {
        // Store to the selected candidate; the others get their own value back (Function/Private
        // memory is per invocation, so the rewrite is invisible).
        const MultiLocalPtr& m = mit->second;
        const uint32_t et = multi_elem(m);
        const uint32_t val_spv_t = mod.values[vvi].spv_type ? mod.values[vvi].spv_type
                                                             : map_type(mod.values[vvi].type_id);
        const uint32_t eb = spv.numeric_type_bits(et);
        if ((et != val_spv_t && (eb == 0 || eb != spv.numeric_type_bits(val_spv_t))) ||
            (m.roots.size() > 1 && (eb == 0 || m.storage == kSpvStorageWorkgroup))) {
            fail_reason = "Store type/storage through a phi/select of local pointers";
            return;
        }
        if (et != val_spv_t) {
            const uint32_t bc = spv.alloc_id();
            spv.emit_op(124 /* OpBitcast */, {et, bc, val_id});
            val_id = bc;
        }
        const std::vector<uint32_t> chains = multi_chains(m);
        if (chains.size() == 1) {
            spv.emit_op(62 /* OpStore */, {chains[0], val_id});
            return;
        }
        for (size_t c = 0; c < chains.size(); ++c) {
            const uint32_t old = spv.alloc_id();
            spv.emit_op(61 /* OpLoad */, {et, old, chains[c]});
            const uint32_t eq = multi_is(m, c);
            const uint32_t nv = spv.alloc_id();
            spv.emit_op(169 /* OpSelect */, {et, nv, eq, val_id, old});
            spv.emit_op(62 /* OpStore */, {chains[c], nv});
        }
        return;
    }
    if (local_ptrs.count(pvi)) {
        uint32_t dst_et = local_ptrs[pvi].elem_spv_type;
        uint32_t val_spv_t = mod.values[vvi].spv_type ? mod.values[vvi].spv_type : map_type(mod.values[vvi].type_id);
        if (dst_et != 0 && val_spv_t != dst_et) {
            // Type-punned store into a local (e.g. uint4 into a float4 array element, half2 into
            // a uint): bitcast between scalar/vector types of the same total width.
            uint32_t dst_ptr = local_ptrs[pvi].spv_ptr;
            const uint32_t val_bits = spv.numeric_type_bits(val_spv_t);
            if (spv.numeric_type_bits(dst_et) != val_bits && val_bits != 0) {
                auto [leaf_ptr, leaf_t] = first_leaf_ptr(local_ptrs[pvi], val_bits);
                dst_ptr = leaf_ptr;
                dst_et = leaf_t;
            }
            const uint32_t db = spv.numeric_type_bits(dst_et), vb = spv.numeric_type_bits(val_spv_t);
            if (dst_et == val_spv_t) {
                spv.emit_op(62 /* OpStore */, {dst_ptr, val_id});
            } else if (db != 0 && db == vb) {
                uint32_t bc = spv.alloc_id();
                spv.emit_op(124 /* OpBitcast */, {dst_et, bc, val_id});
                spv.emit_op(62 /* OpStore */, {dst_ptr, bc});
            } else {
                fail_reason = "Mismatched local alloca OpStore type (dst " + std::to_string(db) + " bits, value " +
                              std::to_string(vb) + " bits)";
            }
        } else {
            spv.emit_op(62 /* OpStore */, {local_ptrs[pvi].spv_ptr, val_id});
        }
    } else {
        uint32_t val_spv_t = map_type(mod.values[vvi].type_id);
        uint32_t ptr_ty = spv.type_pointer(kSpvStoragePhysicalStorageBuffer, val_spv_t);
        uint32_t ptr_id = spv.alloc_id();
        spv.emit_op(120 /* OpConvertUToPtr */, {ptr_ty, ptr_id, store_addr_of(pvi)});
        // The alignment the store states (none: the type's ABI alignment), as for LOAD.
        const uint64_t align = inst.align ? inst.align : air_type_align(mod, mod.values[vvi].type_id);
        spv.emit_op(62 /* OpStore */, {ptr_id, val_id, 0x2, static_cast<uint32_t>(std::max<uint64_t>(1, align))});
    }
}

void AirLowering::lower_atomicrmw(const AirInst& inst) {
    if (inst.args.size() < 2) return;
    uint32_t pvi = inst.args[0];
    uint32_t rt = map_type(inst.explicit_type);
    uint32_t val = get_val(inst.args[1]);
    bool is_float = inst.explicit_type < mod.types.size() &&
                    (mod.types[inst.explicit_type].kind == AirType::Float ||
                     mod.types[inst.explicit_type].kind == AirType::Half);
    uint32_t res = spv.alloc_id();
    bool wg_ptr = local_ptrs.count(pvi) && local_ptrs[pvi].storage == kSpvStorageWorkgroup;
    if (local_ptrs.count(pvi) && !wg_ptr) {
        // Private/Function memory is per-invocation: a plain read-modify-write is exact.
        uint32_t ptr = local_ptrs[pvi].spv_ptr;
        spv.emit_op(61 /* OpLoad */, {rt, res, ptr});
        uint32_t nv = 0;
        uint16_t op = 0;
        switch (inst.op_kind) {
            case 0: nv = val; break;
            case 1: op = is_float ? 129 : 128; break;  // add
            case 2: op = is_float ? 131 : 130; break;  // sub
            case 3: op = 199; break;                   // and
            case 5: op = 197; break;                   // or
            case 6: op = 198; break;                   // xor
            case 11: op = 129; break;                  // fadd
            case 12: op = 131; break;                  // fsub
            default: break;
        }
        if (op != 0) {
            nv = spv.alloc_id();
            spv.emit_op(op, {rt, nv, res, val});
        } else if (nv == 0) {
            // GLSL.std.450: UMin=38, SMin=39, UMax=41, SMax=42
            uint32_t ext = 0;
            switch (inst.op_kind) {
                case 7: ext = 42; break;   // max
                case 8: ext = 39; break;   // min
                case 9: ext = 41; break;   // umax
                case 10: ext = 38; break;  // umin
                default: break;
            }
            if (ext == 0) {
                fail_reason = "Unsupported local atomicrmw op " + std::to_string(inst.op_kind);
                return;
            }
            nv = spv.alloc_id();
            spv.emit_op(12 /* OpExtInst */, {rt, nv, glsl_ext, ext, res, val});
        }
        spv.emit_op(62 /* OpStore */, {ptr, nv});
    } else {
        uint16_t op = 0;
        switch (inst.op_kind) {
            case 0: op = 229; break;   // OpAtomicExchange
            case 1: op = 234; break;   // OpAtomicIAdd
            case 2: op = 235; break;   // OpAtomicISub
            case 3: op = 240; break;   // OpAtomicAnd
            case 5: op = 241; break;   // OpAtomicOr
            case 6: op = 242; break;   // OpAtomicXor
            case 7: op = 238; break;   // OpAtomicSMax
            case 8: op = 236; break;   // OpAtomicSMin
            case 9: op = 239; break;   // OpAtomicUMax
            case 10: op = 237; break;  // OpAtomicUMin
            default: break;
        }
        if (op == 0 || is_float) {
            fail_reason = "Unsupported atomicrmw op " + std::to_string(inst.op_kind);
            return;
        }
        if (wg_ptr) {
            spv.emit_op(op, {rt, res, local_ptrs[pvi].spv_ptr, spv.const_u32(2 /* Workgroup */),
                             spv.const_u32(0 /* Relaxed */), val});
        } else {
            uint32_t ptr_ty = spv.type_pointer(kSpvStoragePhysicalStorageBuffer, rt);
            uint32_t ptr_id = spv.alloc_id();
            spv.emit_op(120 /* OpConvertUToPtr */, {ptr_ty, ptr_id, store_addr_of(pvi)});
            spv.emit_op(op, {rt, res, ptr_id, spv.const_u32(1 /* Device */), spv.const_u32(0 /* Relaxed */), val});
        }
    }
    mod.values[inst.val_idx].spv_id = res;
    mod.values[inst.val_idx].spv_type = rt;
}
