// air_lower_textures.cpp, part: Sample and read texture built-ins (3D/cube, 2D sample/read).
// Included once by air_lower_textures.cpp at the original location: one translation unit,
// so everything above in air_lower_textures.cpp is visible here. Split without changing
// the compiled code; see docs/runtime-audit.md, phase 5.
// air.sample_texture_3d, air.sample_texture_cube, air.read_texture_3d
bool AirLowering::call_sample_texture_3d_cube(const AirInst& inst, const std::string& cname) {
    if (!(((cname.rfind("air.sample_texture_3d", 0) == 0 && var_tex3d && inst.args.size() >= 3) ||
        (cname.rfind("air.sample_texture_cube", 0) == 0 && var_texcube && inst.args.size() >= 3) ||
        (cname.rfind("air.read_texture_3d", 0) == 0 &&
        (var_tex3d || var_simg3d_f || var_simg3d_u || var_simg3d_s) && inst.args.size() >= 2)))) {
        return false;
    }
    // sample_texture_3d:         (tex, smp, float3 coord, ...)            -> binding 3, Lod 0
    // sample_texture_cube[_array]: (tex, smp, float3 dir, [uint layer,] ...) -> binding 4, Lod 0
    // read_texture_3d:           (tex, uint3 coord, uint lod, ...)         -> binding 3 (or 5 for RW)
    const bool is_read = cname.rfind("air.read_texture_3d", 0) == 0;
    const bool is_rw_3d = is_read && is_rw_tex_read_3d(inst, cname);
    const bool is_cube = cname.rfind("air.sample_texture_cube", 0) == 0;
    const bool is_cube_arr = cname.rfind("air.sample_texture_cube_array", 0) == 0;
    auto slot_of = [&](uint32_t handle, uint64_t base) {
        uint32_t id32 = emit_slot32(handle, base);
        spv.add_decorate(id32, kSpvDecNonUniform);
        return id32;
    };
    auto to_f32 = [&](uint32_t air_val) -> uint32_t {
        uint32_t vt = mod.values[air_val].type_id;
        uint32_t v = get_val(air_val);
        if (vt >= mod.types.size()) return spv.const_f32(0.0f);
        if (mod.types[vt].kind == AirType::Float) return v;
        uint32_t r = spv.alloc_id();
        if (mod.types[vt].kind == AirType::Half) {
            spv.emit_op(115 /* OpFConvert */, {t_f32, r, v});
        } else if (mod.types[vt].kind == AirType::Int) {
            spv.emit_op(112 /* OpConvertUToF */, {t_f32, r, v});
        } else {
            return spv.const_f32(0.0f);
        }
        return r;
    };
    const bool is_sint3 = cname.find(".s.") != std::string::npos;
    const bool is_uint3 = cname.find(".u.") != std::string::npos;
    const uint32_t img_t = is_rw_3d ? (is_sint3 ? t_simg3d_s : (is_uint3 ? t_simg3d_u : t_simg3d_f))
                                    : (is_cube ? t_imgcube : t_img3d);
    const uint32_t img_var = is_rw_3d ? (is_sint3 ? var_simg3d_s : (is_uint3 ? var_simg3d_u : var_simg3d_f))
                                      : (is_cube ? var_texcube : var_tex3d);
    uint32_t tid32 = slot_of(get_val(inst.args[0]), kTexGpuIdBase);
    uint32_t tex_ptr = spv.alloc_id();
    spv.emit_op(65, {spv.type_pointer(kSpvStorageUniformConstant, img_t), tex_ptr, img_var, tid32});
    spv.add_decorate(tex_ptr, kSpvDecNonUniform);
    uint32_t tex_obj = spv.alloc_id();
    spv.emit_op(61, {img_t, tex_obj, tex_ptr});
    spv.add_decorate(tex_obj, kSpvDecNonUniform);
    uint32_t col = spv.alloc_id();
    if (is_rw_3d) {
        uint32_t xyz = get_val(inst.args[1]);
        if (is_sint3 || is_uint3) {
            uint32_t icol = spv.alloc_id();
            uint32_t iv_t = spv.type_vector(is_sint3 ? t_i32 : t_u32, 4);
            spv.emit_op(98 /* OpImageRead */, {iv_t, icol, tex_obj, xyz});
            spv.emit_op(124 /* OpBitcast */, {t_v4f32, col, icol});
        } else {
            spv.emit_op(98 /* OpImageRead */, {t_v4f32, col, tex_obj, xyz});
        }
    } else if (is_read) {
        uint32_t xyz = get_val(inst.args[1]);
        uint32_t lod = spv.const_u32(0);
        if (inst.args.size() > 2) {
            uint32_t lt = mod.values[inst.args[2]].type_id;
            if (lt < mod.types.size() && mod.types[lt].kind == AirType::Int) {
                lod = get_val(inst.args[2]);
            }
        }
        spv.emit_op(95 /* OpImageFetch */, {t_v4f32, col, tex_obj, xyz, 0x2 /* Lod */, lod});
    } else {
        uint32_t sid32 = slot_of(get_val(inst.args[1]), kSmpGpuIdBase);
        uint32_t smp_ptr = spv.alloc_id();
        spv.emit_op(65, {spv.type_pointer(kSpvStorageUniformConstant, t_sampler), smp_ptr, var_samplers, sid32});
        spv.add_decorate(smp_ptr, kSpvDecNonUniform);
        uint32_t smp_obj = spv.alloc_id();
        spv.emit_op(61, {t_sampler, smp_obj, smp_ptr});
        spv.add_decorate(smp_obj, kSpvDecNonUniform);
        uint32_t si = spv.alloc_id();
        spv.emit_op(86 /* OpSampledImage */, {is_cube ? t_sampled_imgcube : t_sampled_img3d, si, tex_obj, smp_obj});
        spv.add_decorate(si, kSpvDecNonUniform);
        uint32_t coord = get_val(inst.args[2]);
        uint32_t c[3];
        for (uint32_t k = 0; k < 3; ++k) {
            c[k] = spv.alloc_id();
            spv.emit_op(81 /* OpCompositeExtract */, {t_f32, c[k], coord, k});
        }
        uint32_t coord_v = spv.alloc_id();
        if (is_cube) {
            uint32_t layer = (is_cube_arr && inst.args.size() > 3) ? to_f32(inst.args[3]) : spv.const_f32(0.0f);
            spv.emit_op(80 /* OpCompositeConstruct */, {t_v4f32, coord_v, c[0], c[1], c[2], layer});
        } else {
            spv.emit_op(80 /* OpCompositeConstruct */, {t_v3f32, coord_v, c[0], c[1], c[2]});
        }
        // 3d: (.., float3, i1, int3 offset, i1 is_level, float, float min_lod, i32);
        // cube_array: (.., float3, layer, i1 is_level, float, float min_lod, i32); cube: no layer.
        const uint32_t lf = is_cube ? (is_cube_arr ? 4u : 3u) : 5u;
        SampleLod sl = sample_lod(inst, cname, lf, lf + 1, ~0u, is_cube ? ~0u : 4u, lf + 2);
        if (sl.min_lod) {
            fail_reason = "min_lod_clamp is not translated: " + cname;
            return true;
        }
        std::vector<uint32_t> sop{t_v4f32, col, si, coord_v};
        sop.insert(sop.end(), sl.ops.begin(), sl.ops.end());
        spv.emit_op(sl.opcode, sop);
    }
    uint32_t ret_st = map_type(inst.explicit_type);
    if (inst.explicit_type < mod.types.size() && mod.types[inst.explicit_type].kind == AirType::Struct) {
        const auto& st = mod.types[inst.explicit_type];
        std::vector<uint32_t> fields{ret_st, spv.alloc_id()};
        for (size_t mi = 0; mi < st.elems.size(); ++mi) {
            uint32_t m_air = st.elems[mi];
            uint32_t m_spv = map_type(m_air);
            uint32_t m_val = spv.const_null(m_spv);
            if (mi == 0) {
                m_val = col;
                if (m_spv != t_v4f32 && m_air < mod.types.size()) {
                    const auto& mt = mod.types[m_air];
                    if (mt.kind == AirType::Vector && !mt.elems.empty() && mt.elems[0] < mod.types.size() &&
                        mod.types[mt.elems[0]].kind == AirType::Half) {
                        m_val = spv.alloc_id();
                        spv.emit_op(115 /* OpFConvert */, {m_spv, m_val, col});
                    } else if (mt.kind == AirType::Vector && !mt.elems.empty() && mt.elems[0] < mod.types.size() &&
                               mod.types[mt.elems[0]].kind == AirType::Int) {
                        m_val = spv.alloc_id();
                        spv.emit_op(124 /* OpBitcast */, {m_spv, m_val, col});
                    } else {
                        m_val = spv.const_null(m_spv);
                    }
                }
            }
            fields.push_back(m_val);
        }
        uint32_t pack = fields[1];
        spv.emit_op(80 /* OpCompositeConstruct */, fields);
        mod.values[inst.val_idx].spv_id = pack;
        mod.values[inst.val_idx].spv_type = ret_st;
    } else {
        mod.values[inst.val_idx].spv_id = col;
        mod.values[inst.val_idx].spv_type = t_v4f32;
    }
    return true;
}

// air.sample_compare_depth_2d
bool AirLowering::call_sample_compare_depth(const AirInst& inst, const std::string& cname) {
    if (!(cname.rfind("air.sample_compare_depth_2d", 0) == 0 && inst.args.size() >= 5 &&
        var_tex_depth != 0)) {
        return false;
    }
    // (depth tex, smp, [i32 0,] float2 coord, [uint layer,] float ref, ...) -> float.
    // Depth=1 image from binding 6 + compare sampler from binding 7, sampled with an explicit Lod 0. The game's calls
    // all pass explicit level 0, offset 0. Until cache v45 this was Grad (0,0),(0,0) (what glslc emits for
    // textureGrad(sampler2DArrayShadow): GLSL has no textureLod for that sampler type, SPIR-V and Vulkan do); on ir3 a
    // gradient sample is a separate, slower instruction, and the shadow PCF loops repeat it per tap
    // (docs/runtime-audit.md, S11). Same texel: a zero gradient gives lambda -inf, Lod 0 gives 0, both clamp to the
    // sampler's minLod and both pick the magnification filter; the compare twins have mipLodBias 0
    // (metal_runtime_setup_register.inl), which a zero gradient ignored and an explicit Lod would not.
    const bool is_arr = cname.rfind("air.sample_compare_depth_2d_array", 0) == 0;
    auto kind_of = [&](uint32_t air_val) -> int {
        uint32_t vt = mod.values[air_val].type_id;
        return vt < mod.types.size() ? static_cast<int>(mod.types[vt].kind) : -1;
    };
    size_t ci = 2;
    while (ci < inst.args.size() && kind_of(inst.args[ci]) != static_cast<int>(AirType::Vector)) ++ci;
    size_t li = ci + 1;
    size_t ri = is_arr ? ci + 2 : ci + 1;
    // After the reference: (i1, int2 offset, i1 is_level, float level_or_bias, float min_lod, i32).
    // The lowering samples level 0 without offset; until cache v43 it assumed the arguments said so.
    // Anything else (an offset, a bias, a level above 0, a min_lod clamp) fails the translation.
    auto zero_arg = [&](size_t i) { return i < inst.args.size() && const_is_zero(inst.args[i]); };
    if (ri + 5 < inst.args.size() &&
        !(zero_arg(ri + 2) && const_flag(inst.args[ri + 3]) == 1 && zero_arg(ri + 4) && zero_arg(ri + 5))) {
        fail_reason = "sample_compare with an offset, a bias, a level above 0 or a min_lod clamp: " + cname;
        return true;
    }
    if (ri < inst.args.size() && kind_of(inst.args[ri]) == static_cast<int>(AirType::Float)) {
        uint32_t tex_h = get_val(inst.args[0]);
        uint32_t smp_h = get_val(inst.args[1]);
        uint32_t tid32 = emit_slot32(tex_h, kTexGpuIdBase);
        spv.add_decorate(tid32, kSpvDecNonUniform);
        uint32_t sid32 = emit_slot32(smp_h, kSmpGpuIdBase);
        spv.add_decorate(sid32, kSpvDecNonUniform);
        uint32_t tex_ptr = spv.alloc_id();
        spv.emit_op(65, {spv.type_pointer(kSpvStorageUniformConstant, t_img2d_arr_depth), tex_ptr,
                         var_tex_depth, tid32});
        spv.add_decorate(tex_ptr, kSpvDecNonUniform);
        uint32_t tex_obj = spv.alloc_id();
        spv.emit_op(61, {t_img2d_arr_depth, tex_obj, tex_ptr});
        spv.add_decorate(tex_obj, kSpvDecNonUniform);
        uint32_t smp_ptr = spv.alloc_id();
        spv.emit_op(65, {spv.type_pointer(kSpvStorageUniformConstant, t_sampler), smp_ptr, var_cmp_samplers,
                         sid32});
        spv.add_decorate(smp_ptr, kSpvDecNonUniform);
        uint32_t smp_obj = spv.alloc_id();
        spv.emit_op(61, {t_sampler, smp_obj, smp_ptr});
        spv.add_decorate(smp_obj, kSpvDecNonUniform);
        uint32_t si = spv.alloc_id();
        spv.emit_op(86 /* OpSampledImage */, {t_sampled_img_depth, si, tex_obj, smp_obj});
        spv.add_decorate(si, kSpvDecNonUniform);
        uint32_t uv = get_val(inst.args[ci]);
        uint32_t u0 = spv.alloc_id(), v0 = spv.alloc_id();
        spv.emit_op(81, {t_f32, u0, uv, 0});
        spv.emit_op(81, {t_f32, v0, uv, 1});
        uint32_t w0 = spv.const_f32(0.0f);
        if (is_arr && kind_of(inst.args[li]) == static_cast<int>(AirType::Int)) {
            w0 = spv.alloc_id();
            spv.emit_op(112 /* OpConvertUToF */, {t_f32, w0, get_val(inst.args[li])});
        }
        uint32_t uvw = spv.alloc_id();
        spv.emit_op(80 /* OpCompositeConstruct */, {t_v3f32, uvw, u0, v0, w0});
        uint32_t res = spv.alloc_id();
        spv.emit_op(90 /* OpImageSampleDrefExplicitLod */,
                    {t_f32, res, si, uvw, get_val(inst.args[ri]), 0x2 /* Lod */, spv.const_f32(0.0f)});
        if (inst.explicit_type < mod.types.size() && mod.types[inst.explicit_type].kind == AirType::Struct) {
            // { float value, <residency/extra fields> }
            const auto& st = mod.types[inst.explicit_type];
            uint32_t ret_st = map_type(inst.explicit_type);
            std::vector<uint32_t> fields{ret_st, spv.alloc_id()};
            for (size_t mi = 0; mi < st.elems.size(); ++mi) {
                uint32_t m_spv = map_type(st.elems[mi]);
                uint32_t m_val = spv.const_null(m_spv);
                if (mi == 0) {
                    if (m_spv == t_f32) {
                        m_val = res;
                    } else if (st.elems[0] < mod.types.size() && mod.types[st.elems[0]].kind == AirType::Half) {
                        m_val = spv.alloc_id();
                        spv.emit_op(115 /* OpFConvert */, {m_spv, m_val, res});
                    }
                }
                fields.push_back(m_val);
            }
            spv.emit_op(80 /* OpCompositeConstruct */, fields);
            mod.values[inst.val_idx].spv_id = fields[1];
            mod.values[inst.val_idx].spv_type = ret_st;
        } else {
            mod.values[inst.val_idx].spv_id = res;
            mod.values[inst.val_idx].spv_type = t_f32;
        }
    } else {
        fail_reason = "Unsupported sample_compare_depth argument layout: " + cname;
        return true;
    }
    return true;
}

// air.sample_texture_2d_array, air.sample_texture_2d
bool AirLowering::call_sample_texture_2d(const AirInst& inst, const std::string& cname) {
    if (!((cname.find("air.sample_texture_2d_array") != std::string::npos ||
        cname.find("air.sample_texture_2d") != std::string::npos) && inst.args.size() >= 3)) {
        return false;
    }
    // args[0]=tex handle (u64), args[1]=smp handle (u64), args[2]=vec2 coord, args[3]=array idx
    uint32_t tex_h = get_val(inst.args[0]);
    uint32_t smp_h = get_val(inst.args[1]);
    uint32_t uv = get_val(inst.args[2]);
    uint32_t tid32 = emit_slot32(tex_h, kTexGpuIdBase);
    spv.add_decorate(tid32, kSpvDecNonUniform);
    uint32_t sid32 = emit_slot32(smp_h, kSmpGpuIdBase);
    spv.add_decorate(sid32, kSpvDecNonUniform);

    uint32_t tex_ptr = spv.alloc_id();
    spv.emit_op(65, {spv.type_pointer(kSpvStorageUniformConstant, t_img2d_arr), tex_ptr, var_textures, tid32});
    spv.add_decorate(tex_ptr, kSpvDecNonUniform);
    uint32_t tex_obj = spv.alloc_id();
    spv.emit_op(61, {t_img2d_arr, tex_obj, tex_ptr});
    spv.add_decorate(tex_obj, kSpvDecNonUniform);
    uint32_t smp_ptr = spv.alloc_id();
    spv.emit_op(65, {spv.type_pointer(kSpvStorageUniformConstant, t_sampler), smp_ptr, var_samplers, sid32});
    spv.add_decorate(smp_ptr, kSpvDecNonUniform);
    uint32_t smp_obj = spv.alloc_id();
    spv.emit_op(61, {t_sampler, smp_obj, smp_ptr});
    spv.add_decorate(smp_obj, kSpvDecNonUniform);

    uint32_t si = spv.alloc_id();
    spv.emit_op(86 /* OpSampledImage */, {t_sampled_img, si, tex_obj, smp_obj});
    spv.add_decorate(si, kSpvDecNonUniform);
    // Append slice 0 (or args[3]) to make vec3 UVW for arrayed 2D image
    uint32_t u0 = spv.alloc_id(), v0 = spv.alloc_id();
    spv.emit_op(81, {t_f32, u0, uv, 0});
    spv.emit_op(81, {t_f32, v0, uv, 1});
    uint32_t w0 = spv.const_f32(0.0f);
    if (cname.find("array") != std::string::npos && inst.args.size() > 3) {
        uint32_t sl_t = mod.values[inst.args[3]].type_id;
        uint32_t sl_v = get_val(inst.args[3]);
        if (sl_t < mod.types.size()) {
            if (mod.types[sl_t].kind == AirType::Float) {
                w0 = sl_v;
            } else if (mod.types[sl_t].kind == AirType::Half) {
                uint32_t wf = spv.alloc_id();
                spv.emit_op(115 /* OpFConvert */, {t_f32, wf, sl_v});
                w0 = wf;
            } else if (mod.types[sl_t].kind == AirType::Int) {
                uint32_t wf = spv.alloc_id();
                spv.emit_op(112 /* OpConvertUToF */, {t_f32, wf, sl_v});
                w0 = wf;
            }
        }
    }
    uint32_t uvw = spv.alloc_id();
    spv.emit_op(80 /* OpCompositeConstruct */, {t_v3f32, uvw, u0, v0, w0});
    uint32_t col = spv.alloc_id();
    // Mip selection (was a fixed level 0 before cache v31: no mipmapping or anisotropy anywhere,
    // i.e. shimmering detail and full-resolution texture traffic). See sample_lod for the layouts.
    const bool is_grad = cname.find("_grad") != std::string::npos;
    const uint32_t a0 = (cname.find("array") != std::string::npos) ? 4u : 3u;  // first arg after coord/layer
    SampleLod sl = is_grad ? sample_lod(inst, cname, ~0u, ~0u, a0, a0 + 4, a0 + 2)
                           : sample_lod(inst, cname, a0 + 2, a0 + 3, ~0u, a0 + 1, a0 + 4);
    if (sl.min_lod) {
        fail_reason = "min_lod_clamp is not translated: " + cname;
        return true;
    }
    std::vector<uint32_t> sop{t_v4f32, col, si, uvw};
    sop.insert(sop.end(), sl.ops.begin(), sl.ops.end());
    spv.emit_op(sl.opcode, sop);
    auto pack_tex_ret = [&](uint32_t c_v4f) {
        uint32_t ret_st = map_type(inst.explicit_type);
        if (inst.explicit_type < mod.types.size() && mod.types[inst.explicit_type].kind == AirType::Struct) {
            const auto& st = mod.types[inst.explicit_type];
            std::vector<uint32_t> fields{ret_st, spv.alloc_id()};
            if (!st.elems.empty()) {
                uint32_t m0_air = st.elems[0];
                uint32_t m0_spv = map_type(m0_air);
                uint32_t m0_val = c_v4f;
                if (m0_spv != t_v4f32 && m0_air < mod.types.size()) {
                    const auto& m0t = mod.types[m0_air];
                    if (m0t.kind == AirType::Vector && !m0t.elems.empty() && m0t.elems[0] < mod.types.size()) {
                        if (mod.types[m0t.elems[0]].kind == AirType::Half) {
                            m0_val = spv.alloc_id();
                            spv.emit_op(115 /* OpFConvert */, {m0_spv, m0_val, c_v4f});
                        } else if (mod.types[m0t.elems[0]].kind == AirType::Int) {
                            m0_val = spv.alloc_id();
                            spv.emit_op(124 /* OpBitcast */, {m0_spv, m0_val, c_v4f});
                        }
                    } else {
                        m0_val = spv.const_null(m0_spv);
                    }
                }
                fields.push_back(m0_val);
                for (size_t mi = 1; mi < st.elems.size(); ++mi) {
                    fields.push_back(spv.const_null(map_type(st.elems[mi])));
                }
            }
            uint32_t pack = fields[1];
            spv.emit_op(80 /* OpCompositeConstruct */, fields);
            mod.values[inst.val_idx].spv_id = pack;
            mod.values[inst.val_idx].spv_type = ret_st;
        } else {
            mod.values[inst.val_idx].spv_id = c_v4f;
            mod.values[inst.val_idx].spv_type = t_v4f32;
        }
    };
    pack_tex_ret(col);
    return true;
}

// air.read_texture_2d_array, air.read_texture_2d
bool AirLowering::call_read_texture_2d(const AirInst& inst, const std::string& cname) {
    if (!((cname.find("air.read_texture_2d_array") != std::string::npos ||
        cname.find("air.read_texture_2d") != std::string::npos) && inst.args.size() >= 2)) {
        return false;
    }
    uint32_t tex_h = get_val(inst.args[0]);
    uint32_t xy = get_val(inst.args[1]);
    uint32_t tid32 = emit_slot32(tex_h, kTexGpuIdBase);
    spv.add_decorate(tid32, kSpvDecNonUniform);
    uint32_t x0 = spv.alloc_id(), y0 = spv.alloc_id();
    spv.emit_op(81, {t_u32, x0, xy, 0});
    spv.emit_op(81, {t_u32, y0, xy, 1});
    uint32_t z0 = spv.const_u32(0);
    if (cname.find("array") != std::string::npos && inst.args.size() > 2) {
        uint32_t zt = mod.values[inst.args[2]].type_id;
        if (zt < mod.types.size() && mod.types[zt].kind == AirType::Int) {
            z0 = get_val(inst.args[2]);
        }
    }
    uint32_t xyz = spv.alloc_id();
    spv.emit_op(80, {t_v3u32, xyz, x0, y0, z0});
    uint32_t col = spv.alloc_id();
    if (is_rw_tex_read_2d(inst, cname)) {
        const bool is_sint = cname.find(".s.") != std::string::npos;
        const bool is_uint = cname.find(".u.") != std::string::npos;
        const uint32_t simg_t = is_sint ? t_simg_s : (is_uint ? t_simg_u : t_simg_f);
        const uint32_t simg_var = is_sint ? var_simg_s : (is_uint ? var_simg_u : var_simg_f);
        uint32_t img_ptr = spv.alloc_id();
        spv.emit_op(65, {spv.type_pointer(kSpvStorageUniformConstant, simg_t), img_ptr, simg_var, tid32});
        spv.add_decorate(img_ptr, kSpvDecNonUniform);
        uint32_t img_obj = spv.alloc_id();
        spv.emit_op(61, {simg_t, img_obj, img_ptr});
        spv.add_decorate(img_obj, kSpvDecNonUniform);
        if (is_sint || is_uint) {
            uint32_t icol = spv.alloc_id();
            uint32_t iv_t = spv.type_vector(is_sint ? t_i32 : t_u32, 4);
            spv.emit_op(98 /* OpImageRead */, {iv_t, icol, img_obj, xyz});
            spv.emit_op(124 /* OpBitcast */, {t_v4f32, col, icol});
        } else {
            spv.emit_op(98 /* OpImageRead */, {t_v4f32, col, img_obj, xyz});
        }
    } else {
        const Tex2DView view = tex2d_view_for(cname);
        uint32_t tex_ptr = spv.alloc_id();
        spv.emit_op(65, {spv.type_pointer(kSpvStorageUniformConstant, view.img_t), tex_ptr, view.var, tid32});
        spv.add_decorate(tex_ptr, kSpvDecNonUniform);
        uint32_t tex_obj = spv.alloc_id();
        spv.emit_op(61, {view.img_t, tex_obj, tex_ptr});
        spv.add_decorate(tex_obj, kSpvDecNonUniform);
        uint32_t lod_arg = (cname.find("array") != std::string::npos) ? 3u : 2u;
        uint32_t lod = spv.const_u32(0);
        if (inst.args.size() > lod_arg) {
            uint32_t lt = mod.values[inst.args[lod_arg]].type_id;
            if (lt < mod.types.size() && mod.types[lt].kind == AirType::Int) {
                lod = get_val(inst.args[lod_arg]);
            }
        }
        if (view.is_int) {
            // Fetch with the integer texel type, then reuse the float-carrier packing below
            // (it bitcasts back to the AIR integer vector).
            uint32_t icol = spv.alloc_id();
            spv.emit_op(95 /* OpImageFetch */, {view.texel_t, icol, tex_obj, xyz, 0x2 /* Lod */, lod});
            spv.emit_op(124 /* OpBitcast */, {t_v4f32, col, icol});
        } else {
            spv.emit_op(95 /* OpImageFetch */, {t_v4f32, col, tex_obj, xyz, 0x2 /* Lod */, lod});
        }
    }
    auto pack_tex_ret = [&](uint32_t c_v4f) {
        uint32_t ret_st = map_type(inst.explicit_type);
        if (inst.explicit_type < mod.types.size() && mod.types[inst.explicit_type].kind == AirType::Struct) {
            const auto& st = mod.types[inst.explicit_type];
            std::vector<uint32_t> fields{ret_st, spv.alloc_id()};
            if (!st.elems.empty()) {
                uint32_t m0_air = st.elems[0];
                uint32_t m0_spv = map_type(m0_air);
                uint32_t m0_val = c_v4f;
                if (m0_spv != t_v4f32 && m0_air < mod.types.size()) {
                    const auto& m0t = mod.types[m0_air];
                    if (m0t.kind == AirType::Vector && !m0t.elems.empty() && m0t.elems[0] < mod.types.size()) {
                        if (mod.types[m0t.elems[0]].kind == AirType::Half) {
                            m0_val = spv.alloc_id();
                            spv.emit_op(115 /* OpFConvert */, {m0_spv, m0_val, c_v4f});
                        } else if (mod.types[m0t.elems[0]].kind == AirType::Int) {
                            m0_val = spv.alloc_id();
                            spv.emit_op(124 /* OpBitcast */, {m0_spv, m0_val, c_v4f});
                        }
                    } else {
                        m0_val = spv.const_null(m0_spv);
                    }
                }
                fields.push_back(m0_val);
                for (size_t mi = 1; mi < st.elems.size(); ++mi) {
                    fields.push_back(spv.const_null(map_type(st.elems[mi])));
                }
            }
            uint32_t pack = fields[1];
            spv.emit_op(80 /* OpCompositeConstruct */, fields);
            mod.values[inst.val_idx].spv_id = pack;
            mod.values[inst.val_idx].spv_type = ret_st;
        } else {
            mod.values[inst.val_idx].spv_id = c_v4f;
            mod.values[inst.val_idx].spv_type = t_v4f32;
        }
    };
    pack_tex_ret(col);
    return true;
}
