// metal_shaders.cpp, part: SpirvBuilder: SPIR-V module emission.
// Included once by metal_shaders.cpp at the original location: one translation unit,
// so everything above in metal_shaders.cpp is visible here. Split without changing
// the compiled code; see docs/runtime-audit.md, phase 5.
// --- SpirvBuilder ---
SpirvBuilder::SpirvBuilder(uint32_t addressing_model, uint32_t version)
    : version_(version), addr_model_(addressing_model) {}

void SpirvBuilder::push_word(std::vector<uint32_t>& out, uint16_t opcode, const std::vector<uint32_t>& words) {
    uint32_t wc = static_cast<uint32_t>(1 + words.size());
    out.push_back((wc << 16) | opcode);
    out.insert(out.end(), words.begin(), words.end());
}

void SpirvBuilder::push_str(std::vector<uint32_t>& out, const char* s) {
    size_t len = s ? std::strlen(s) : 0;
    size_t words = (len + 4) / 4;
    for (size_t w = 0; w < words; ++w) {
        uint32_t v = 0;
        for (size_t b = 0; b < 4; ++b) {
            size_t idx = w * 4 + b;
            uint8_t ch = (idx < len) ? static_cast<uint8_t>(s[idx]) : 0;
            v |= (static_cast<uint32_t>(ch) << (b * 8));
        }
        out.push_back(v);
    }
}

void SpirvBuilder::add_capability(uint32_t cap) {
    if (cap_set_.insert(cap).second) {
        push_word(caps_, 17 /* OpCapability */, {cap});
    }
}

void SpirvBuilder::add_extension(const char* ext) {
    if (ext && ext_set_.insert(ext).second) {
        std::vector<uint32_t> w;
        push_str(w, ext);
        push_word(exts_, 10 /* OpExtension */, w);
    }
}

void SpirvBuilder::add_source_extension(const std::string& text) {
    std::vector<uint32_t> w;
    push_str(w, text.c_str());
    push_word(debug_, 4 /* OpSourceExtension */, w);
}

uint32_t SpirvBuilder::import_ext_inst(const char* name) {
    uint32_t id = alloc_id();
    std::vector<uint32_t> w{id};
    push_str(w, name);
    push_word(ext_imports_, 11 /* OpExtInstImport */, w);
    return id;
}

void SpirvBuilder::set_memory_model(uint32_t addr_model, uint32_t mem_model) {
    addr_model_ = addr_model;
    mem_model_ = mem_model;
}

void SpirvBuilder::add_entry_point(uint32_t exec_model, uint32_t fn_id, const char* name, const std::vector<uint32_t>& iface) {
    std::vector<uint32_t> w{exec_model, fn_id};
    push_str(w, name);
    w.insert(w.end(), iface.begin(), iface.end());
    push_word(entry_points_, 15 /* OpEntryPoint */, w);
}

void SpirvBuilder::add_execution_mode(uint32_t fn_id, uint32_t mode, const std::vector<uint32_t>& params) {
    std::vector<uint32_t> w{fn_id, mode};
    w.insert(w.end(), params.begin(), params.end());
    push_word(exec_modes_, 16 /* OpExecutionMode */, w);
}

void SpirvBuilder::add_decorate(uint32_t target, uint32_t decoration, const std::vector<uint32_t>& params) {
    std::vector<uint32_t> w{target, decoration};
    w.insert(w.end(), params.begin(), params.end());
    push_word(annotations_, 71 /* OpDecorate */, w);
}

void SpirvBuilder::add_member_decorate(uint32_t struct_type, uint32_t member, uint32_t decoration, const std::vector<uint32_t>& params) {
    std::vector<uint32_t> w{struct_type, member, decoration};
    w.insert(w.end(), params.begin(), params.end());
    push_word(annotations_, 72 /* OpMemberDecorate */, w);
}

uint32_t SpirvBuilder::type_void() {
    if (t_void_) return t_void_;
    t_void_ = alloc_id();
    push_word(types_consts_, 19 /* OpTypeVoid */, {t_void_});
    return t_void_;
}

uint32_t SpirvBuilder::type_bool() {
    if (t_bool_) return t_bool_;
    t_bool_ = alloc_id();
    push_word(types_consts_, 20 /* OpTypeBool */, {t_bool_});
    return t_bool_;
}

uint32_t SpirvBuilder::type_int(uint32_t width, uint32_t signedness) {
    uint64_t key = (static_cast<uint64_t>(width) << 1) | (signedness & 1u);
    if (auto it = t_ints_.find(key); it != t_ints_.end()) return it->second;
    uint32_t id = alloc_id();
    push_word(types_consts_, 21 /* OpTypeInt */, {id, width, signedness});
    t_ints_[key] = id;
    return id;
}

uint32_t SpirvBuilder::type_float(uint32_t width) {
    if (auto it = t_floats_.find(width); it != t_floats_.end()) return it->second;
    uint32_t id = alloc_id();
    push_word(types_consts_, 22 /* OpTypeFloat */, {id, width});
    t_floats_[width] = id;
    return id;
}

uint32_t SpirvBuilder::type_vector(uint32_t comp_type, uint32_t count) {
    uint64_t key = (static_cast<uint64_t>(comp_type) << 8) | count;
    if (auto it = t_vecs_.find(key); it != t_vecs_.end()) return it->second;
    uint32_t id = alloc_id();
    push_word(types_consts_, 23 /* OpTypeVector */, {id, comp_type, count});
    t_vecs_[key] = id;
    return id;
}

uint32_t SpirvBuilder::numeric_type_bits(uint32_t type_id) const {
    for (const auto& [key, id] : t_ints_) {
        if (id == type_id) return static_cast<uint32_t>(key >> 1);
    }
    for (const auto& [width, id] : t_floats_) {
        if (id == type_id) return width;
    }
    for (const auto& [key, id] : t_vecs_) {
        if (id == type_id) return numeric_type_bits(static_cast<uint32_t>(key >> 8)) * static_cast<uint32_t>(key & 0xFF);
    }
    return 0;
}

uint32_t SpirvBuilder::type_array(uint32_t elem_type, uint32_t len_const_id) {
    uint64_t key = (static_cast<uint64_t>(elem_type) << 32) | len_const_id;
    if (auto it = t_arrays_.find(key); it != t_arrays_.end()) return it->second;
    uint32_t id = alloc_id();
    push_word(types_consts_, 28 /* OpTypeArray */, {id, elem_type, len_const_id});
    t_arrays_[key] = id;
    return id;
}

uint32_t SpirvBuilder::type_runtime_array(uint32_t elem_type) {
    if (auto it = t_rarrays_.find(elem_type); it != t_rarrays_.end()) return it->second;
    uint32_t id = alloc_id();
    push_word(types_consts_, 29 /* OpTypeRuntimeArray */, {id, elem_type});
    t_rarrays_[elem_type] = id;
    return id;
}

uint32_t SpirvBuilder::type_struct(const std::vector<uint32_t>& members) {
    std::string key;
    for (uint32_t m : members) {
        key.append(reinterpret_cast<const char*>(&m), sizeof(m));
    }
    if (auto it = t_structs_.find(key); it != t_structs_.end()) return it->second;
    uint32_t id = alloc_id();
    std::vector<uint32_t> w{id};
    w.insert(w.end(), members.begin(), members.end());
    push_word(types_consts_, 30 /* OpTypeStruct */, w);
    t_structs_[key] = id;
    return id;
}

uint32_t SpirvBuilder::type_struct_unique(const std::vector<uint32_t>& members) {
    uint32_t id = alloc_id();
    std::vector<uint32_t> w{id};
    w.insert(w.end(), members.begin(), members.end());
    push_word(types_consts_, 30 /* OpTypeStruct */, w);
    return id;
}

uint32_t SpirvBuilder::type_pointer(uint32_t storage_class, uint32_t pointee) {
    uint64_t key = (static_cast<uint64_t>(storage_class) << 32) | pointee;
    if (auto it = t_ptrs_.find(key); it != t_ptrs_.end()) return it->second;
    uint32_t id = alloc_id();
    push_word(types_consts_, 32 /* OpTypePointer */, {id, storage_class, pointee});
    t_ptrs_[key] = id;
    return id;
}

uint32_t SpirvBuilder::type_function(uint32_t ret_type, const std::vector<uint32_t>& params) {
    std::string key(reinterpret_cast<const char*>(&ret_type), sizeof(ret_type));
    for (uint32_t p : params) key.append(reinterpret_cast<const char*>(&p), sizeof(p));
    if (auto it = t_funcs_.find(key); it != t_funcs_.end()) return it->second;
    uint32_t id = alloc_id();
    std::vector<uint32_t> w{id, ret_type};
    w.insert(w.end(), params.begin(), params.end());
    push_word(types_consts_, 33 /* OpTypeFunction */, w);
    t_funcs_[key] = id;
    return id;
}

uint32_t SpirvBuilder::type_image(uint32_t sampled_type, uint32_t dim, uint32_t depth, uint32_t arrayed, uint32_t ms, uint32_t sampled, uint32_t format) {
    uint32_t vals[7] = {sampled_type, dim, depth, arrayed, ms, sampled, format};
    std::string key(reinterpret_cast<const char*>(vals), sizeof(vals));
    if (auto it = t_imgs_.find(key); it != t_imgs_.end()) return it->second;
    uint32_t id = alloc_id();
    push_word(types_consts_, 25 /* OpTypeImage */, {id, sampled_type, dim, depth, arrayed, ms, sampled, format});
    t_imgs_[key] = id;
    return id;
}

uint32_t SpirvBuilder::type_sampler() {
    if (t_sampler_) return t_sampler_;
    t_sampler_ = alloc_id();
    push_word(types_consts_, 26 /* OpTypeSampler */, {t_sampler_});
    return t_sampler_;
}

uint32_t SpirvBuilder::type_plain(uint16_t opcode) {
    if (auto it = t_plain_.find(opcode); it != t_plain_.end()) return it->second;
    const uint32_t id = alloc_id();
    push_word(types_consts_, opcode, {id});
    t_plain_[opcode] = id;
    return id;
}

uint32_t SpirvBuilder::type_sampled_image(uint32_t img_type) {
    if (auto it = t_sampled_imgs_.find(img_type); it != t_sampled_imgs_.end()) return it->second;
    uint32_t id = alloc_id();
    push_word(types_consts_, 27 /* OpTypeSampledImage */, {id, img_type});
    t_sampled_imgs_[img_type] = id;
    return id;
}

uint32_t SpirvBuilder::const_bool(bool v) {
    if (v) {
        if (c_true_) return c_true_;
        c_true_ = alloc_id();
        push_word(types_consts_, 41 /* OpConstantTrue */, {type_bool(), c_true_});
        return c_true_;
    }
    if (c_false_) return c_false_;
    c_false_ = alloc_id();
    push_word(types_consts_, 42 /* OpConstantFalse */, {type_bool(), c_false_});
    return c_false_;
}

uint32_t SpirvBuilder::const_u8(uint8_t v) {
    uint32_t t = type_int(8, 0);
    uint32_t id = alloc_id();
    push_word(types_consts_, 43 /* OpConstant */, {t, id, static_cast<uint32_t>(v)});
    return id;
}

uint32_t SpirvBuilder::const_u16(uint16_t v) {
    uint32_t t = type_int(16, 0);
    uint32_t id = alloc_id();
    push_word(types_consts_, 43 /* OpConstant */, {t, id, static_cast<uint32_t>(v)});
    return id;
}

uint32_t SpirvBuilder::const_u32(uint32_t v) {
    if (auto it = c_u32_.find(v); it != c_u32_.end()) return it->second;
    uint32_t t = type_int(32, 0);
    uint32_t id = alloc_id();
    push_word(types_consts_, 43 /* OpConstant */, {t, id, v});
    c_u32_[v] = id;
    return id;
}

uint32_t SpirvBuilder::const_i32(int32_t v) {
    if (auto it = c_i32_.find(v); it != c_i32_.end()) return it->second;
    uint32_t t = type_int(32, 1);
    uint32_t id = alloc_id();
    push_word(types_consts_, 43 /* OpConstant */, {t, id, static_cast<uint32_t>(v)});
    c_i32_[v] = id;
    return id;
}

uint32_t SpirvBuilder::const_u64(uint64_t v) {
    if (auto it = c_u64_.find(v); it != c_u64_.end()) return it->second;
    uint32_t t = type_int(64, 0);
    uint32_t id = alloc_id();
    push_word(types_consts_, 43 /* OpConstant */, {t, id, static_cast<uint32_t>(v & 0xFFFFFFFFULL), static_cast<uint32_t>(v >> 32)});
    c_u64_[v] = id;
    return id;
}

uint32_t SpirvBuilder::const_i64(int64_t v) {
    uint32_t t = type_int(64, 1);
    uint32_t id = alloc_id();
    uint64_t u = static_cast<uint64_t>(v);
    push_word(types_consts_, 43 /* OpConstant */, {t, id, static_cast<uint32_t>(u & 0xFFFFFFFFULL), static_cast<uint32_t>(u >> 32)});
    return id;
}

uint32_t SpirvBuilder::const_f32(float v) {
    uint32_t bits = 0;
    std::memcpy(&bits, &v, 4);
    if (auto it = c_f32_.find(bits); it != c_f32_.end()) return it->second;
    uint32_t t = type_float(32);
    uint32_t id = alloc_id();
    push_word(types_consts_, 43 /* OpConstant */, {t, id, bits});
    c_f32_[bits] = id;
    return id;
}

uint32_t SpirvBuilder::const_f16_bits(uint16_t bits) {
    if (auto it = c_f16_.find(bits); it != c_f16_.end()) return it->second;
    uint32_t t = type_float(16);
    uint32_t id = alloc_id();
    push_word(types_consts_, 43 /* OpConstant */, {t, id, static_cast<uint32_t>(bits)});
    c_f16_[bits] = id;
    return id;
}

uint32_t SpirvBuilder::const_null(uint32_t type_id) {
    if (auto it = c_null_.find(type_id); it != c_null_.end()) return it->second;
    uint32_t id = alloc_id();
    push_word(types_consts_, 46 /* OpConstantNull */, {type_id, id});
    c_null_[type_id] = id;
    return id;
}

uint32_t SpirvBuilder::const_undef(uint32_t type_id) {
    if (auto it = c_undef_.find(type_id); it != c_undef_.end()) return it->second;
    uint32_t id = alloc_id();
    push_word(types_consts_, 1 /* OpUndef */, {type_id, id});
    c_undef_[type_id] = id;
    return id;
}

uint32_t SpirvBuilder::const_composite(uint32_t type_id, const std::vector<uint32_t>& constituents) {
    uint32_t id = alloc_id();
    std::vector<uint32_t> w{type_id, id};
    w.insert(w.end(), constituents.begin(), constituents.end());
    push_word(types_consts_, 44 /* OpConstantComposite */, w);
    return id;
}

uint32_t SpirvBuilder::spec_const_u32(uint32_t type_id, uint32_t default_value, uint32_t spec_id) {
    uint32_t id = alloc_id();
    push_word(types_consts_, 50 /* OpSpecConstant */, {type_id, id, default_value});
    add_decorate(id, 1 /* SpecId */, {spec_id});
    return id;
}

uint32_t SpirvBuilder::spec_const_composite(uint32_t type_id, const std::vector<uint32_t>& constituents) {
    uint32_t id = alloc_id();
    std::vector<uint32_t> w{type_id, id};
    w.insert(w.end(), constituents.begin(), constituents.end());
    push_word(types_consts_, 51 /* OpSpecConstantComposite */, w);
    return id;
}

uint32_t SpirvBuilder::add_variable(uint32_t ptr_type_id, uint32_t storage_class, uint32_t initializer) {
    uint32_t id = alloc_id();
    if (initializer != 0) {
        push_word(types_consts_, 59 /* OpVariable */, {ptr_type_id, id, storage_class, initializer});
    } else {
        push_word(types_consts_, 59 /* OpVariable */, {ptr_type_id, id, storage_class});
    }
    return id;
}

void SpirvBuilder::begin_function(uint32_t ret_type_id, uint32_t fn_id, uint32_t fn_type_id) {
    push_word(functions_, 54 /* OpFunction */, {ret_type_id, fn_id, 0, fn_type_id});
}

uint32_t SpirvBuilder::add_label() {
    uint32_t id = alloc_id();
    push_word(functions_, 248 /* OpLabel */, {id});
    return id;
}

void SpirvBuilder::add_label_id(uint32_t id) {
    push_word(functions_, 248 /* OpLabel */, {id});
}

namespace {
// Function-body opcodes that do NOT start with <result type, result id>.
bool op_lacks_result_type(uint16_t op) {
    switch (op) {
        case 0: case 8: case 56: case 57: case 62: case 63: case 64: case 99: case 218: case 219:
        case 224: case 225: case 228: case 246: case 247: case 248: case 249: case 250: case 251:
        case 252: case 253: case 254: case 255: case 256: case 257: case 317: case 4416:
        case 4473: case 4474: case 4475: case 4476:  // OpRayQuery Initialize / Terminate / Generate / Confirm
        case 5364: case 5365: case 5380:
            return true;
        default:
            return false;
    }
}
}  // namespace

void SpirvBuilder::emit_op(uint16_t opcode, const std::vector<uint32_t>& operands) {
    if (operands.size() >= 2 && !op_lacks_result_type(opcode)) fn_result_types_[operands[1]] = operands[0];
    push_word(functions_, opcode, operands);
}

void SpirvBuilder::insert_function_words(size_t pos, const std::vector<uint32_t>& words) {
    if (pos > functions_.size()) pos = functions_.size();
    functions_.insert(functions_.begin() + static_cast<std::ptrdiff_t>(pos), words.begin(), words.end());
}

uint32_t SpirvBuilder::result_type_of(uint32_t id) const {
    auto it = fn_result_types_.find(id);
    return it == fn_result_types_.end() ? 0u : it->second;
}

size_t SpirvBuilder::emit_placeholder_op(uint16_t opcode, size_t operand_count) {
    uint32_t wc = static_cast<uint32_t>(1 + operand_count);
    functions_.push_back((wc << 16) | opcode);
    size_t start = functions_.size();
    functions_.resize(start + operand_count, 0u);
    return start;
}

void SpirvBuilder::patch_function_word(size_t idx, uint32_t val) {
    if (idx < functions_.size()) functions_[idx] = val;
}

void SpirvBuilder::end_function() {
    push_word(functions_, 56 /* OpFunctionEnd */, {});
}

std::vector<uint32_t> SpirvBuilder::finalize() const {
    std::vector<uint32_t> out;
    out.push_back(kSpirvMagic);
    out.push_back(version_);
    out.push_back(0u);           // generator
    out.push_back(next_id_);
    out.push_back(0u);           // reserved

    out.insert(out.end(), caps_.begin(), caps_.end());
    out.insert(out.end(), exts_.begin(), exts_.end());
    out.insert(out.end(), ext_imports_.begin(), ext_imports_.end());
    push_word(out, 14 /* OpMemoryModel */, {addr_model_, mem_model_});
    out.insert(out.end(), entry_points_.begin(), entry_points_.end());
    out.insert(out.end(), exec_modes_.begin(), exec_modes_.end());
    out.insert(out.end(), debug_.begin(), debug_.end());
    out.insert(out.end(), annotations_.begin(), annotations_.end());
    out.insert(out.end(), types_consts_.begin(), types_consts_.end());
    out.insert(out.end(), functions_.begin(), functions_.end());
    return out;
}
