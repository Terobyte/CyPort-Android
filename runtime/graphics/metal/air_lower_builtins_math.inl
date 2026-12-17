// air_lower_builtins.cpp, part: Scalar math, ray queries, barriers and other non-SIMD built-ins.
// Included once by air_lower_builtins.cpp at the original location: one translation unit,
// so everything above in air_lower_builtins.cpp is visible here. Split without changing
// the compiled code; see docs/runtime-audit.md, phase 5.
// GLSL.std.450 instruction with one operand, typed like the call's result.
uint32_t AirLowering::glsl1(const AirInst& inst, uint32_t ext_op, uint32_t a) {
    uint32_t rt = map_type(inst.explicit_type);
    uint32_t res = spv.alloc_id();
    spv.emit_op(12 /* OpExtInst */, {rt, res, glsl_ext, ext_op, a});
    return res;
}

// cyp.rq., cyp.rt.fn_id, air.get_function_pointer_visible_function_table, air.get_size_visible_function_table
bool AirLowering::call_ray_query(const AirInst& inst, const std::string& cname) {
    if (!(cname.rfind("cyp.rq.", 0) == 0 || cname == "cyp.rt.fn_id" ||
        cname == "air.get_function_pointer_visible_function_table" ||
        cname == "air.get_size_visible_function_table")) {
        return false;
    }
    // Ray tracing (air_rt_link.cpp). A function "pointer" is the function's id as a u64, 0 = none.
    auto set = [&](uint32_t id, uint32_t type) {
        mod.values[inst.val_idx].spv_id = id;
        mod.values[inst.val_idx].spv_type = type;
    };
    auto op = [&](uint16_t opcode, uint32_t type, std::vector<uint32_t> operands) -> uint32_t {
        const uint32_t id = spv.alloc_id();
        operands.insert(operands.begin(), {type, id});
        spv.emit_op(opcode, operands);
        return id;
    };
    auto arg = [&](size_t i) { return get_val(inst.args[i]); };
    // Entry min(index, count) of a function table { u32 count; u32 id[count]; u32 zero; }.
    auto table_entry = [&](uint32_t table_u64, uint32_t index_u32) -> uint32_t {
        const uint32_t count = emit_phys_load(t_u32, 4, table_u64);
        const uint32_t clamped = op(12 /* OpExtInst */, t_u32, {glsl_ext, 38 /* UMin */, index_u32, count});
        const uint32_t word = op(128 /* OpIAdd */, t_u32, {clamped, spv.const_u32(1)});
        const uint32_t off = op(196 /* OpShiftLeftLogical */, t_u32, {word, spv.const_u32(2)});
        const uint32_t off64 = op(113 /* OpUConvert */, t_u64, {off});
        return emit_phys_load(t_u32, 4, op(128 /* OpIAdd */, t_u64, {table_u64, off64}));
    };
    const uint32_t rq = var_rt_query;
    const uint32_t k_candidate = spv.const_u32(0), k_committed = spv.const_u32(1);
    static const std::pair<const char*, uint16_t> kCandidate[] = {
        {"cyp.rq.cand.obj_origin", 6028},   {"cyp.rq.cand.obj_direction", 6027},
        {"cyp.rq.cand.geometry", 6022},     {"cyp.rq.cand.primitive", 6023},
        {"cyp.rq.cand.instance", 6020},     {"cyp.rq.cand.user_instance", 6019},
        {"cyp.rq.cand.table_offset", 6021}, {"cyp.rq.cand.barycentrics", 6024},
        {"cyp.rq.cand.front_facing", 6025}, {"cyp.rq.cand.distance", 6018}};
    uint16_t getter = 0;
    for (const auto& g : kCandidate) {
        if (cname == g.first) getter = g.second;
    }
    if (cname.rfind("cyp.rq.", 0) == 0 && rq == 0) {
        fail_reason = "Ray query call without a query object: " + cname;
    } else if (getter != 0) {  // OpRayQueryGetIntersection*KHR of the candidate
        const uint32_t rt = map_type(inst.explicit_type);
        set(op(getter, rt, {rq, k_candidate}), rt);
    } else if (cname == "air.get_size_visible_function_table") {
        set(emit_phys_load(t_u32, 4, arg(0)), t_u32);
    } else if (cname == "air.get_function_pointer_visible_function_table") {
        set(op(113 /* OpUConvert */, t_u64, {table_entry(arg(0), arg(1))}), t_u64);
    } else if (cname == "cyp.rt.fn_id") {
        set(op(113 /* OpUConvert */, t_u32, {arg(0)}), t_u32);
    } else if (cname == "cyp.rq.init" && inst.args.size() == 9) {
        // (accel, mask, origin, min, direction, max, triangle cull mode, forced opacity, accept any)
        const uint32_t slot = op(199 /* OpBitwiseAnd */, t_u32,
                                 {op(113 /* OpUConvert */, t_u32, {arg(0)}), spv.const_u32(kRtAccelSlots - 1)});
        const uint32_t as_ptr = op(65 /* OpAccessChain */,
                                   spv.type_pointer(kSpvStorageUniformConstant, t_rt_accel), {var_rt_accel, slot});
        const uint32_t as = op(61 /* OpLoad */, t_rt_accel, {as_ptr});
        const uint64_t cull = mod.values[inst.args[6]].u_val, forced = mod.values[inst.args[7]].u_val;
        const uint32_t base = (cull == 2 ? 0x10u /* CullBackFacingTriangles */ : cull == 1 ? 0x20u : 0u) |
                              (forced == 2 ? 0x2u /* NoOpaque */ : forced == 1 ? 0x1u : 0u);
        const AirValue& any = mod.values[inst.args[8]];
        uint32_t flags = 0;
        if (any.kind == AirValue::Const) {
            const bool on = !any.is_null && !any.is_undef && any.u_val != 0;
            flags = spv.const_u32(base | (on ? 0x4u /* TerminateOnFirstHit */ : 0u));
        } else {
            flags = op(169 /* OpSelect */, t_u32, {arg(8), spv.const_u32(base | 0x4u), spv.const_u32(base)});
        }
        const uint32_t mask = op(199 /* OpBitwiseAnd */, t_u32, {arg(1), spv.const_u32(0xFF)});
        spv.emit_op(4473 /* OpRayQueryInitializeKHR */, {rq, as, flags, mask, arg(2), arg(3), arg(4), arg(5)});
    } else if (cname == "cyp.rq.proceed") {
        set(op(4477 /* OpRayQueryProceedKHR */, t_bool, {rq}), t_bool);
    } else if (cname == "cyp.rq.confirm") {
        spv.emit_op(4476 /* OpRayQueryConfirmIntersectionKHR */, {rq});
    } else if (cname == "cyp.rq.terminate") {
        spv.emit_op(4474 /* OpRayQueryTerminateKHR */, {rq});
    } else if (cname == "cyp.rq.hit") {
        const uint32_t type = op(4479 /* OpRayQueryGetIntersectionTypeKHR */, t_u32, {rq, k_committed});
        set(op(171 /* OpINotEqual */, t_bool, {type, spv.const_u32(0)}), t_bool);
    } else if (cname == "cyp.rq.cand_fn") {
        // The candidate's instance names its intersection function by a table offset, carried
        // in the instance's shader binding table record offset.
        const uint32_t off = op(6021, t_u32, {rq, k_candidate});
        set(table_entry(arg(0), off), t_u32);
    } else if (cname == "cyp.rq.result" && inst.explicit_type < mod.types.size()) {
        // %struct.IntersectRet = { type, distance, primitive, geometry, primitive data, instance,
        // user instance id, barycentrics, front facing, 8 x float3 (transforms) }. No kernel reads
        // the primitive data pointer or the transforms: they are zero.
        static const uint16_t kField[9] = {4479, 6018, 6023, 6022, 0, 6020, 6019, 6024, 6025};
        const uint32_t rt = map_type(inst.explicit_type);
        const auto& fields = mod.types[inst.explicit_type].elems;
        std::vector<uint32_t> members;
        for (size_t f = 0; f < fields.size(); ++f) {
            const uint32_t mt = map_type(fields[f]);
            members.push_back(f < 9 && kField[f] != 0 ? op(kField[f], mt, {rq, k_committed})
                                                      : spv.const_null(mt));
        }
        set(op(80 /* OpCompositeConstruct */, rt, members), rt);
    } else {
        fail_reason = "Unsupported call " + cname + " (argc=" + std::to_string(inst.args.size()) + ")";
    }
    return true;
}

// air.fast_fabs, air.fabs
bool AirLowering::call_fabs(const AirInst& inst, const std::string& cname) {
    if (!(cname.rfind("@air.fast_fabs", 0) == 0 || cname.rfind("air.fast_fabs", 0) == 0 || cname.rfind("air.fabs", 0) == 0)) return false;
    if (!inst.args.empty()) {
        mod.values[inst.val_idx].spv_id = glsl1(inst, 4 /* FAbs */, get_val(inst.args[0]));
        mod.values[inst.val_idx].spv_type = map_type(inst.explicit_type);
    }
    return true;
}

// air.fast_floor
bool AirLowering::call_fast_floor(const AirInst& inst, const std::string& cname) {
    if (!(cname.find("air.fast_floor") != std::string::npos)) return false;
    if (!inst.args.empty()) {
        mod.values[inst.val_idx].spv_id = glsl1(inst, 8 /* Floor */, get_val(inst.args[0]));
        mod.values[inst.val_idx].spv_type = map_type(inst.explicit_type);
    }
    return true;
}

// air.fast_ceil
bool AirLowering::call_fast_ceil(const AirInst& inst, const std::string& cname) {
    if (!(cname.find("air.fast_ceil") != std::string::npos)) return false;
    if (!inst.args.empty()) {
        mod.values[inst.val_idx].spv_id = glsl1(inst, 9 /* Ceil */, get_val(inst.args[0]));
        mod.values[inst.val_idx].spv_type = map_type(inst.explicit_type);
    }
    return true;
}

// air.fast_rint
bool AirLowering::call_fast_rint(const AirInst& inst, const std::string& cname) {
    if (!(cname.find("air.fast_rint") != std::string::npos)) return false;
    if (!inst.args.empty()) {
        mod.values[inst.val_idx].spv_id = glsl1(inst, 1 /* Round */, get_val(inst.args[0]));
        mod.values[inst.val_idx].spv_type = map_type(inst.explicit_type);
    }
    return true;
}

// air.fast_clamp
bool AirLowering::call_fast_clamp(const AirInst& inst, const std::string& cname) {
    if (!(cname.find("air.fast_clamp") != std::string::npos && inst.args.size() >= 3)) return false;
    uint32_t rt = map_type(inst.explicit_type);
    uint32_t res = spv.alloc_id();
    spv.emit_op(12, {rt, res, glsl_ext, 43 /* FClamp */, get_val(inst.args[0]), get_val(inst.args[1]), get_val(inst.args[2])});
    mod.values[inst.val_idx].spv_id = res;
    mod.values[inst.val_idx].spv_type = rt;
    return true;
}

// air.min.s., llvm.smin
bool AirLowering::call_min_s(const AirInst& inst, const std::string& cname) {
    if (!((cname.find("air.min.s.") != std::string::npos || cname.find("llvm.smin") != std::string::npos) && inst.args.size() >= 2)) return false;
    uint32_t rt = map_type(inst.explicit_type);
    uint32_t res = spv.alloc_id();
    spv.emit_op(12, {rt, res, glsl_ext, 39 /* SMin */, get_val(inst.args[0]), get_val(inst.args[1])});
    mod.values[inst.val_idx].spv_id = res;
    mod.values[inst.val_idx].spv_type = rt;
    return true;
}

// air.min.u., llvm.umin
bool AirLowering::call_min_u(const AirInst& inst, const std::string& cname) {
    if (!((cname.find("air.min.u.") != std::string::npos || cname.find("llvm.umin") != std::string::npos) && inst.args.size() >= 2)) return false;
    uint32_t rt = map_type(inst.explicit_type);
    uint32_t res = spv.alloc_id();
    spv.emit_op(12, {rt, res, glsl_ext, 38 /* UMin */, get_val(inst.args[0]), get_val(inst.args[1])});
    mod.values[inst.val_idx].spv_id = res;
    mod.values[inst.val_idx].spv_type = rt;
    return true;
}

// air.max.s., llvm.smax
bool AirLowering::call_max_s(const AirInst& inst, const std::string& cname) {
    if (!((cname.find("air.max.s.") != std::string::npos || cname.find("llvm.smax") != std::string::npos) && inst.args.size() >= 2)) return false;
    uint32_t rt = map_type(inst.explicit_type);
    uint32_t res = spv.alloc_id();
    spv.emit_op(12, {rt, res, glsl_ext, 42 /* SMax */, get_val(inst.args[0]), get_val(inst.args[1])});
    mod.values[inst.val_idx].spv_id = res;
    mod.values[inst.val_idx].spv_type = rt;
    return true;
}

// air.max.u., llvm.umax
bool AirLowering::call_max_u(const AirInst& inst, const std::string& cname) {
    if (!((cname.find("air.max.u.") != std::string::npos || cname.find("llvm.umax") != std::string::npos) && inst.args.size() >= 2)) return false;
    uint32_t rt = map_type(inst.explicit_type);
    uint32_t res = spv.alloc_id();
    spv.emit_op(12, {rt, res, glsl_ext, 41 /* UMax */, get_val(inst.args[0]), get_val(inst.args[1])});
    mod.values[inst.val_idx].spv_id = res;
    mod.values[inst.val_idx].spv_type = rt;
    return true;
}

// air.dfdx
bool AirLowering::call_dfdx(const AirInst& inst, const std::string& cname) {
    if (!(cname.find("air.dfdx") != std::string::npos && !inst.args.empty())) return false;
    uint32_t rt = map_type(inst.explicit_type);
    uint32_t res = spv.alloc_id();
    spv.emit_op(207 /* OpDPdx */, {rt, res, get_val(inst.args[0])});
    mod.values[inst.val_idx].spv_id = res;
    mod.values[inst.val_idx].spv_type = rt;
    return true;
}

// air.dfdy
bool AirLowering::call_dfdy(const AirInst& inst, const std::string& cname) {
    if (!(cname.find("air.dfdy") != std::string::npos && !inst.args.empty())) return false;
    uint32_t rt = map_type(inst.explicit_type);
    uint32_t res = spv.alloc_id();
    spv.emit_op(208 /* OpDPdy */, {rt, res, get_val(inst.args[0])});
    mod.values[inst.val_idx].spv_id = res;
    mod.values[inst.val_idx].spv_type = rt;
    return true;
}

// air.fast_sqrt
bool AirLowering::call_fast_sqrt(const AirInst& inst, const std::string& cname) {
    if (!(cname.find("air.fast_sqrt") != std::string::npos)) return false;
    if (!inst.args.empty()) {
        mod.values[inst.val_idx].spv_id = glsl1(inst, 31 /* Sqrt */, get_val(inst.args[0]));
        mod.values[inst.val_idx].spv_type = map_type(inst.explicit_type);
    }
    return true;
}

// air.fast_rsqrt
bool AirLowering::call_fast_rsqrt(const AirInst& inst, const std::string& cname) {
    if (!(cname.find("air.fast_rsqrt") != std::string::npos)) return false;
    if (!inst.args.empty()) {
        mod.values[inst.val_idx].spv_id = glsl1(inst, 32 /* InverseSqrt */, get_val(inst.args[0]));
        mod.values[inst.val_idx].spv_type = map_type(inst.explicit_type);
    }
    return true;
}

// air.fast_sin
bool AirLowering::call_fast_sin(const AirInst& inst, const std::string& cname) {
    if (!(cname.find("air.fast_sin") != std::string::npos)) return false;
    if (!inst.args.empty()) {
        mod.values[inst.val_idx].spv_id = glsl1(inst, 13 /* Sin */, get_val(inst.args[0]));
        mod.values[inst.val_idx].spv_type = map_type(inst.explicit_type);
    }
    return true;
}

// air.fast_cos
bool AirLowering::call_fast_cos(const AirInst& inst, const std::string& cname) {
    if (!(cname.find("air.fast_cos") != std::string::npos)) return false;
    if (!inst.args.empty()) {
        mod.values[inst.val_idx].spv_id = glsl1(inst, 14 /* Cos */, get_val(inst.args[0]));
        mod.values[inst.val_idx].spv_type = map_type(inst.explicit_type);
    }
    return true;
}

// air.fast_exp2
bool AirLowering::call_fast_exp2(const AirInst& inst, const std::string& cname) {
    if (!(cname.find("air.fast_exp2") != std::string::npos)) return false;
    if (!inst.args.empty()) {
        mod.values[inst.val_idx].spv_id = glsl1(inst, 29 /* Exp2 */, get_val(inst.args[0]));
        mod.values[inst.val_idx].spv_type = map_type(inst.explicit_type);
    }
    return true;
}

// air.fast_log2
bool AirLowering::call_fast_log2(const AirInst& inst, const std::string& cname) {
    if (!(cname.find("air.fast_log2") != std::string::npos)) return false;
    if (!inst.args.empty()) {
        mod.values[inst.val_idx].spv_id = glsl1(inst, 30 /* Log2 */, get_val(inst.args[0]));
        mod.values[inst.val_idx].spv_type = map_type(inst.explicit_type);
    }
    return true;
}

// air.fast_fract
bool AirLowering::call_fast_fract(const AirInst& inst, const std::string& cname) {
    if (!(cname.find("air.fast_fract") != std::string::npos)) return false;
    if (!inst.args.empty()) {
        mod.values[inst.val_idx].spv_id = glsl1(inst, 10 /* Fract */, get_val(inst.args[0]));
        mod.values[inst.val_idx].spv_type = map_type(inst.explicit_type);
    }
    return true;
}

// air.fast_fmin
bool AirLowering::call_fast_fmin(const AirInst& inst, const std::string& cname) {
    if (!(cname.find("air.fast_fmin") != std::string::npos && inst.args.size() >= 2)) return false;
    uint32_t rt = map_type(inst.explicit_type);
    uint32_t res = spv.alloc_id();
    spv.emit_op(12, {rt, res, glsl_ext, 37 /* FMin */, get_val(inst.args[0]), get_val(inst.args[1])});
    mod.values[inst.val_idx].spv_id = res;
    mod.values[inst.val_idx].spv_type = rt;
    return true;
}

// air.fast_fmax
bool AirLowering::call_fast_fmax(const AirInst& inst, const std::string& cname) {
    if (!(cname.find("air.fast_fmax") != std::string::npos && inst.args.size() >= 2)) return false;
    uint32_t rt = map_type(inst.explicit_type);
    uint32_t res = spv.alloc_id();
    spv.emit_op(12, {rt, res, glsl_ext, 40 /* FMax */, get_val(inst.args[0]), get_val(inst.args[1])});
    mod.values[inst.val_idx].spv_id = res;
    mod.values[inst.val_idx].spv_type = rt;
    return true;
}

// air.fma
bool AirLowering::call_fma(const AirInst& inst, const std::string& cname) {
    if (!(cname.find("air.fma") != std::string::npos && inst.args.size() >= 3)) return false;
    uint32_t rt = map_type(inst.explicit_type);
    uint32_t res = spv.alloc_id();
    spv.emit_op(12, {rt, res, glsl_ext, 50 /* Fma */, get_val(inst.args[0]), get_val(inst.args[1]), get_val(inst.args[2])});
    mod.values[inst.val_idx].spv_id = res;
    mod.values[inst.val_idx].spv_type = rt;
    return true;
}

// air.fast_saturate
bool AirLowering::call_fast_saturate(const AirInst& inst, const std::string& cname) {
    if (!(cname.find("air.fast_saturate") != std::string::npos && !inst.args.empty())) return false;
    uint32_t rt = map_type(inst.explicit_type);
    uint32_t res = spv.alloc_id();
    // Scalar or vector (half/float) 0 and 1 matching the result type.
    uint32_t lo = 0, hi = 0;
    const AirType* st = inst.explicit_type < mod.types.size() ? &mod.types[inst.explicit_type] : nullptr;
    uint32_t scalar_air = (st && st->kind == AirType::Vector && !st->elems.empty()) ? st->elems[0] : inst.explicit_type;
    bool is_half = scalar_air < mod.types.size() && mod.types[scalar_air].kind == AirType::Half;
    uint32_t s0 = is_half ? spv.const_f16_bits(0x0000) : spv.const_f32(0.0f);
    uint32_t s1 = is_half ? spv.const_f16_bits(0x3C00) : spv.const_f32(1.0f);
    if (st && st->kind == AirType::Vector) {
        std::vector<uint32_t> z(std::max(2u, st->count), s0), o(std::max(2u, st->count), s1);
        lo = spv.const_composite(rt, z);
        hi = spv.const_composite(rt, o);
    } else {
        lo = s0;
        hi = s1;
    }
    spv.emit_op(12, {rt, res, glsl_ext, 43 /* FClamp */, get_val(inst.args[0]), lo, hi});
    mod.values[inst.val_idx].spv_id = res;
    mod.values[inst.val_idx].spv_type = rt;
    return true;
}

// air.dot.
bool AirLowering::call_dot(const AirInst& inst, const std::string& cname) {
    if (!(cname.find("air.dot.") != std::string::npos && inst.args.size() >= 2)) return false;
    uint32_t rt = map_type(inst.explicit_type);
    uint32_t res = spv.alloc_id();
    spv.emit_op(148 /* OpDot */, {rt, res, get_val(inst.args[0]), get_val(inst.args[1])});
    mod.values[inst.val_idx].spv_id = res;
    mod.values[inst.val_idx].spv_type = rt;
    return true;
}

// air.convert.f.
bool AirLowering::call_convert_f(const AirInst& inst, const std::string& cname) {
    if (!(cname.find("air.convert.f.") != std::string::npos && !inst.args.empty())) return false;
    uint32_t rt = map_type(inst.explicit_type);
    uint32_t res = spv.alloc_id();
    spv.emit_op(115 /* OpFConvert */, {rt, res, get_val(inst.args[0])});
    mod.values[inst.val_idx].spv_id = res;
    mod.values[inst.val_idx].spv_type = rt;
    return true;
}

// llvm.lifetime., llvm.dbg., llvm.assume, llvm.experimental.noalias, llvm.donothing
bool AirLowering::call_ignored_intrinsic(const AirInst& /*inst*/, const std::string& cname) {
    if (!(cname.rfind("llvm.lifetime.", 0) == 0 || cname.rfind("llvm.dbg.", 0) == 0 ||
        cname.rfind("llvm.assume", 0) == 0 || cname.rfind("llvm.experimental.noalias", 0) == 0 ||
        cname == "llvm.donothing")) {
        return false;
    }
    // Optimizer hints without runtime semantics.
    return true;
}

// air.simdgroup.barrier, air.wg.barrier
bool AirLowering::call_barrier(const AirInst& inst, const std::string& cname) {
    if (!(cname.rfind("air.simdgroup.barrier", 0) == 0 || cname.rfind("air.wg.barrier", 0) == 0)) return false;
    // (mem_flags, scope): mem_flags bit0 = device, bit1 = threadgroup, bit2 = texture.
    uint32_t flags = 0;
    if (!inst.args.empty() && mod.values[inst.args[0]].kind == AirValue::Const) {
        flags = static_cast<uint32_t>(mod.values[inst.args[0]].u_val);
    }
    uint32_t sem = 0;
    if (flags & 1u) sem |= 0x40;   // UniformMemory (device buffers)
    if (flags & 2u) sem |= 0x100;  // WorkgroupMemory
    if (flags & 4u) sem |= 0x800;  // ImageMemory
    if (sem) sem |= 0x8;           // AcquireRelease
    bool simd = cname.rfind("air.simdgroup.barrier", 0) == 0;
    if (fn.stage == ShaderStage::Compute) {
        uint32_t exec_scope = simd ? 3u /* Subgroup */ : 2u /* Workgroup */;
        uint32_t mem_scope = (flags & 1u) ? 1u /* Device */ : exec_scope;
        if (simd) {
            // simdgroup_barrier: Metal code issues it inside per-thread loops with differing trip
            // counts (e.g. `for (i = tid; i < 216; i += 64)`), which Apple GPUs tolerate but an
            // OpControlBarrier in non-uniform control flow hangs Adreno (DEVICE_LOST). SIMD lanes
            // already execute in lockstep, so only the memory ordering is kept (OpMemoryBarrier is
            // valid anywhere).
            if (sem) spv.emit_op(225 /* OpMemoryBarrier */, {spv.const_u32(mem_scope), spv.const_u32(sem)});
        } else {
            spv.emit_op(224 /* OpControlBarrier */, {spv.const_u32(exec_scope), spv.const_u32(mem_scope), spv.const_u32(sem)});
        }
    } else if (sem) {
        spv.emit_op(225 /* OpMemoryBarrier */, {spv.const_u32(1 /* Device */), spv.const_u32(sem)});
    }
    return true;
}

// irconverter_discard
bool AirLowering::call_irconverter_discard(const AirInst& inst, const std::string& cname) {
    if (!(cname == "irconverter_discard")) return false;
    // irconverter_discard(cond): demote to helper when cond holds (see demote_fn).
    if (fn.stage == ShaderStage::Fragment && demote_fn != 0) {
        uint32_t c = spv.const_bool(true);
        if (!inst.args.empty()) {
            uint32_t a = get_val(inst.args[0]);
            uint32_t at = mod.values[inst.args[0]].spv_type ? mod.values[inst.args[0]].spv_type
                                                              : map_type(mod.values[inst.args[0]].type_id);
            if (at == t_bool) {
                c = a;
            } else {
                fail_reason = "irconverter_discard with a non-bool condition";
                return true;
            }
        }
        spv.emit_op(57 /* OpFunctionCall */, {t_void, spv.alloc_id(), demote_fn, c});
    }
    return true;
}

// air.simd_broadcast_first
bool AirLowering::call_simd_broadcast_first(const AirInst& inst, const std::string& cname) {
    if (!(cname.rfind("air.simd_broadcast_first", 0) == 0 && !inst.args.empty() && inst.val_idx != ~0u)) return false;
    // Value of the first active lane. Not an identity: "leader" code computes a value in one lane
    // only (`if (simd_is_first()) base = atomic_add(...)`) and broadcasts it, and waterfall loops
    // compare a lane's value with the broadcast one. Vertex shaders keep the identity (subgroup
    // operations are not supported there on every device).
    const uint32_t val = get_val(inst.args[0]);
    const uint32_t rt = map_type(inst.explicit_type);
    uint32_t elem_t = inst.explicit_type, lanes = 1;
    if (elem_t < mod.types.size() && mod.types[elem_t].kind == AirType::Vector && !mod.types[elem_t].elems.empty()) {
        lanes = mod.types[elem_t].count;
        elem_t = mod.types[elem_t].elems[0];
    }
    const AirType* et = elem_t < mod.types.size() ? &mod.types[elem_t] : nullptr;
    const bool is_bool = et && (et->kind == AirType::Bool || (et->kind == AirType::Int && et->bits == 1));
    const bool is_int = et && et->kind == AirType::Int && !is_bool;
    const bool is_ptr = et && et->kind == AirType::Pointer && rt == t_u64;
    const bool is_half = et && et->kind == AirType::Half;
    const bool is_f32 = et && et->kind == AirType::Float;
    uint32_t res = 0;
    if (fn.stage != ShaderStage::Vertex && var_sg_lane != 0 && (is_bool || is_int || is_ptr || is_half || is_f32)) {
        // First active lane of this lane's 32-lane SIMD-group (see var_sg_lane), loop-free.
        (void)lanes;
        if ((is_int || is_ptr) && waterfall_bf(inst)) {
            // Waterfall loop (see waterfall_bf): whole-wave first lane, wave-uniform result.
            res = sg_xfer(338 /* OpGroupNonUniformBroadcastFirst */, val, rt, inst.explicit_type, 0);
            CYP_LOGD("AIR2SPV", "%s: %s in a waterfall loop: wave-wide broadcast", fn.name.c_str(),
                     cname.c_str());
        } else {
            res = sg_read_first_of(val, rt, inst.explicit_type, sg_ballot_vec(spv.const_bool(true)));
        }
    } else {
        if (fn.stage != ShaderStage::Vertex) {
            CYP_LOGW("AIR2SPV", "%s: %s on an unsupported operand type: lane value kept (identity)",
                     fn.name.c_str(), cname.c_str());
        }
        res = val;
    }
    mod.values[inst.val_idx].spv_id = res;
    mod.values[inst.val_idx].spv_type = rt;
    return true;
}

// air.simd_is_helper_thread
bool AirLowering::call_simd_is_helper_thread(const AirInst& inst, const std::string& cname) {
    if (!(cname == "air.simd_is_helper_thread" && inst.val_idx != ~0u)) return false;
    // Helper invocation (quad padding or demoted by a discard); compute/vertex have none.
    uint32_t h = spv.const_bool(false);
    if (fs_helper_query) {
        h = spv.alloc_id();
        spv.emit_op(5381 /* OpIsHelperInvocationEXT */, {t_bool, h});
    }
    mod.values[inst.val_idx].spv_id = h;
    mod.values[inst.val_idx].spv_type = t_bool;
    return true;
}

// air.atomic.global., air.atomic.local.
bool AirLowering::call_atomic_memory(const AirInst& inst, const std::string& cname) {
    if (!((cname.rfind("air.atomic.global.", 0) == 0 || cname.rfind("air.atomic.local.", 0) == 0) &&
        inst.args.size() >= 2 && inst.val_idx != ~0u)) {
        return false;
    }
    // air.atomic.<space>.<op>.<s|u>.<type>(ptr, val, order, scope, volatile)
    std::string rest = cname.substr(cname.find('.', 11) + 1);
    std::string opn = rest.substr(0, rest.find('.'));
    bool is_signed = rest.find(".s.") != std::string::npos;
    uint16_t op = 0;
    if (opn == "add") op = 234;
    else if (opn == "sub") op = 235;
    else if (opn == "and") op = 240;
    else if (opn == "or") op = 241;
    else if (opn == "xor") op = 242;
    else if (opn == "xchg") op = 229;
    else if (opn == "min") op = is_signed ? 236 : 237;
    else if (opn == "max") op = is_signed ? 238 : 239;
    uint32_t pvi = inst.args[0];
    bool wg_ptr = local_ptrs.count(pvi) && local_ptrs[pvi].storage == kSpvStorageWorkgroup;
    if (op == 0 || (local_ptrs.count(pvi) && !wg_ptr)) {
        fail_reason = "Unsupported call " + cname + " (argc=" + std::to_string(inst.args.size()) + ")";
    } else {
        uint32_t rt = map_type(inst.explicit_type);
        uint32_t ptr_id = 0;
        uint32_t scope = 1 /* Device */;
        if (wg_ptr) {
            ptr_id = local_ptrs[pvi].spv_ptr;
            scope = 2 /* Workgroup */;
        } else {
            ptr_id = spv.alloc_id();
            spv.emit_op(120 /* OpConvertUToPtr */, {spv.type_pointer(kSpvStoragePhysicalStorageBuffer, rt), ptr_id,
                                                    store_addr_of(pvi)});
        }
        uint32_t res = spv.alloc_id();
        spv.emit_op(op, {rt, res, ptr_id, spv.const_u32(scope), spv.const_u32(0), get_val(inst.args[1])});
        mod.values[inst.val_idx].spv_id = res;
        mod.values[inst.val_idx].spv_type = rt;
    }
    return true;
}

// air.fast_atan., air.atan., air.fast_acos., air.acos., air.fast_asin., air.asin.
bool AirLowering::call_inverse_trig(const AirInst& inst, const std::string& cname) {
    if (!((cname.rfind("air.fast_atan.", 0) == 0 || cname.rfind("air.atan.", 0) == 0 ||
        cname.rfind("air.fast_acos.", 0) == 0 || cname.rfind("air.acos.", 0) == 0 ||
        cname.rfind("air.fast_asin.", 0) == 0 || cname.rfind("air.asin.", 0) == 0) &&
        !inst.args.empty() && inst.val_idx != ~0u)) {
        return false;
    }
    uint32_t ext = cname.find("atan") != std::string::npos ? 18u : (cname.find("acos") != std::string::npos ? 17u : 16u);
    mod.values[inst.val_idx].spv_id = glsl1(inst, ext, get_val(inst.args[0]));
    mod.values[inst.val_idx].spv_type = map_type(inst.explicit_type);
    return true;
}

// air.atomic.fence
bool AirLowering::call_atomic_fence(const AirInst& /*inst*/, const std::string& cname) {
    if (!(cname == "air.atomic.fence")) return false;
    spv.emit_op(225 /* OpMemoryBarrier */, {spv.const_u32(1 /* Device */), spv.const_u32(0x8 | 0x40 | 0x100 | 0x800)});
    return true;
}

// air.fast_tan., air.tan.
bool AirLowering::call_tan(const AirInst& inst, const std::string& cname) {
    if (!((cname.rfind("air.fast_tan.", 0) == 0 || cname.rfind("air.tan.", 0) == 0) && !inst.args.empty() &&
        inst.val_idx != ~0u)) {
        return false;
    }
    mod.values[inst.val_idx].spv_id = glsl1(inst, 15 /* Tan */, get_val(inst.args[0]));
    mod.values[inst.val_idx].spv_type = map_type(inst.explicit_type);
    return true;
}

// air.reverse_bits.
bool AirLowering::call_reverse_bits(const AirInst& inst, const std::string& cname) {
    if (!(cname.rfind("air.reverse_bits.", 0) == 0 && !inst.args.empty() && inst.val_idx != ~0u)) return false;
    uint32_t rt = map_type(inst.explicit_type);
    uint32_t res = spv.alloc_id();
    spv.emit_op(204 /* OpBitReverse */, {rt, res, get_val(inst.args[0])});
    mod.values[inst.val_idx].spv_id = res;
    mod.values[inst.val_idx].spv_type = rt;
    return true;
}
