// metal_shaders.cpp, part: Minimal LLVM bitcode bitstream reader, metallib parsing and bitcode inspection.
// Included once by metal_shaders.cpp at the original location: one translation unit,
// so everything above in metal_shaders.cpp is visible here. Split without changing
// the compiled code; see docs/runtime-audit.md, phase 5.
// --- Minimal LLVM Bitcode Bitstream Reader ---
struct BitReader {
    const uint8_t* data = nullptr;
    size_t byte_len = 0;
    size_t bit_pos = 0;

    bool at_end() const { return bit_pos >= byte_len * 8; }

    uint64_t read_bits(uint32_t n) {
        if (n == 0) return 0;
        uint64_t out = 0;
        uint32_t shift = 0;
        while (n > 0) {
            size_t byte_idx = bit_pos >> 3;
            uint32_t bit_off = static_cast<uint32_t>(bit_pos & 7u);
            if (byte_idx >= byte_len) return out;
            uint32_t take = std::min(n, 8u - bit_off);
            uint32_t mask = (1u << take) - 1u;
            uint64_t chunk = (static_cast<uint64_t>(data[byte_idx]) >> bit_off) & mask;
            out |= (chunk << shift);
            bit_pos += take;
            shift += take;
            n -= take;
        }
        return out;
    }

    uint64_t read_vbr(uint32_t width) {
        uint64_t result = 0;
        uint32_t shift = 0;
        while (true) {
            uint64_t piece = read_bits(width);
            uint64_t cont = 1ULL << (width - 1);
            result |= (piece & (cont - 1)) << shift;
            if ((piece & cont) == 0) break;
            shift += (width - 1);
            if (shift >= 64) break;
        }
        return result;
    }

    void align32() {
        bit_pos = (bit_pos + 31u) & ~size_t{31u};
    }
};

struct AbbrevOp {
    enum Kind { Literal, Fixed, VBR, Array, Char6, Blob };
    Kind kind = Fixed;
    uint64_t data = 0;
};

using AbbrevDef = std::vector<AbbrevOp>;

char decode_char6(uint64_t v) {
    if (v < 26) return static_cast<char>('a' + v);
    if (v < 52) return static_cast<char>('A' + (v - 26));
    if (v < 62) return static_cast<char>('0' + (v - 52));
    if (v == 62) return '.';
    return '_';
}

uint64_t read_abbrev_scalar(BitReader& r, const AbbrevOp& op) {
    switch (op.kind) {
        case AbbrevOp::Literal: return op.data;
        case AbbrevOp::Fixed: return r.read_bits(static_cast<uint32_t>(op.data));
        case AbbrevOp::VBR: return r.read_vbr(static_cast<uint32_t>(op.data));
        case AbbrevOp::Char6: return static_cast<uint64_t>(decode_char6(r.read_bits(6)));
        default: return 0;
    }
}

void decode_abbrev_record(
    BitReader& r,
    const AbbrevDef& def,
    uint32_t& out_code,
    std::vector<uint64_t>& out_ops,
    std::vector<uint8_t>& out_blob) {
    out_ops.clear();
    out_blob.clear();
    std::vector<uint64_t> all;
    for (size_t i = 0; i < def.size(); ++i) {
        const auto& op = def[i];
        if (op.kind == AbbrevOp::Array && i + 1 < def.size()) {
            uint64_t len = r.read_vbr(6);
            const auto& elem_op = def[i + 1];
            for (uint64_t j = 0; j < len; ++j) {
                all.push_back(read_abbrev_scalar(r, elem_op));
            }
            break;
        } else if (op.kind == AbbrevOp::Blob) {
            uint64_t len = r.read_vbr(6);
            r.align32();
            out_blob.resize(static_cast<size_t>(len));
            for (uint64_t j = 0; j < len; ++j) {
                out_blob[static_cast<size_t>(j)] = static_cast<uint8_t>(r.read_bits(8));
            }
            r.align32();
            break;
        } else {
            all.push_back(read_abbrev_scalar(r, op));
        }
    }
    if (!all.empty()) {
        out_code = static_cast<uint32_t>(all[0]);
        out_ops.assign(all.begin() + 1, all.end());
    }
}

AbbrevDef read_define_abbrev(BitReader& r) {
    uint64_t num_ops = r.read_vbr(5);
    AbbrevDef def;
    def.reserve(static_cast<size_t>(num_ops));
    for (uint64_t i = 0; i < num_ops; ++i) {
        bool is_lit = r.read_bits(1) != 0;
        if (is_lit) {
            def.push_back({AbbrevOp::Literal, r.read_vbr(8)});
        } else {
            uint64_t enc = r.read_bits(3);
            if (enc == 1) def.push_back({AbbrevOp::Fixed, r.read_vbr(5)});
            else if (enc == 2) def.push_back({AbbrevOp::VBR, r.read_vbr(5)});
            else if (enc == 3) def.push_back({AbbrevOp::Array, 0});
            else if (enc == 4) def.push_back({AbbrevOp::Char6, 0});
            else if (enc == 5) def.push_back({AbbrevOp::Blob, 0});
        }
    }
    return def;
}

}  // namespace

bool parse_metallib(const uint8_t* data, size_t size, ParsedMetallib& out, std::string& out_error) {
    out.functions.clear();
    if (!data || size < 88 || std::memcmp(data, "MTLB", 4) != 0) {
        out_error = "Invalid MTLB magic or truncated header";
        return false;
    }

    uint64_t fn_list_off = read_u64(data + 24);
    uint64_t fn_list_sz = read_u64(data + 32);
    uint64_t bc_base_off = read_u64(data + 72);
    uint64_t bc_total_sz = read_u64(data + 80);

    if (fn_list_off + fn_list_sz > size || bc_base_off + bc_total_sz > size) {
        out_error = "MTLB section offsets out of bounds";
        return false;
    }

    const uint8_t* fn_ptr = data + fn_list_off;
    size_t fn_bytes = std::min<size_t>(static_cast<size_t>(fn_list_sz) + 4, size - static_cast<size_t>(fn_list_off));
    uint32_t fn_count = read_u32(fn_ptr);
    size_t pos = 4;

    for (uint32_t i = 0; i < fn_count && pos + 4 <= fn_bytes; ++i) {
        uint32_t entry_size = read_u32(fn_ptr + pos);
        if (entry_size < 4 || pos + entry_size > fn_bytes) break;
        const uint8_t* rec = fn_ptr + pos + 4;
        size_t rpos = 0;
        size_t rlen = entry_size - 4;

        MetallibFunction fn;
        uint64_t sub_bc_off = 0;
        uint64_t sub_bc_sz = 0;

        while (rpos + 4 <= rlen) {
            const char* tag = reinterpret_cast<const char*>(rec + rpos);
            rpos += 4;
            if (std::memcmp(tag, "ENDT", 4) == 0) break;
            if (rpos + 2 > rlen) break;
            uint16_t plen = read_u16(rec + rpos);
            rpos += 2;
            if (rpos + plen > rlen) break;
            const uint8_t* pdata = rec + rpos;

            if (std::memcmp(tag, "NAME", 4) == 0 && plen > 0) {
                size_t slen = plen;
                while (slen > 0 && pdata[slen - 1] == 0) --slen;
                fn.name.assign(reinterpret_cast<const char*>(pdata), slen);
            } else if (std::memcmp(tag, "TYPE", 4) == 0 && plen >= 1) {
                fn.stage = static_cast<ShaderStage>(pdata[0]);
            } else if (std::memcmp(tag, "HASH", 4) == 0 && plen >= 32) {
                std::memcpy(fn.hash.data(), pdata, 32);
            } else if (std::memcmp(tag, "MDSZ", 4) == 0 && plen >= 8) {
                sub_bc_sz = read_u64(pdata);
            } else if (std::memcmp(tag, "OFFT", 4) == 0 && plen >= 24) {
                sub_bc_off = read_u64(pdata + 16);
            }
            rpos += plen;
        }

        if (sub_bc_sz == 0 && fn_count == 1) {
            sub_bc_sz = bc_total_sz - sub_bc_off;
        }
        if (bc_base_off + sub_bc_off + sub_bc_sz <= size && sub_bc_sz > 0) {
            const uint8_t* bc_start = data + bc_base_off + sub_bc_off;
            fn.bitcode.assign(bc_start, bc_start + sub_bc_sz);
        }
        out.functions.push_back(std::move(fn));
        pos += entry_size;
    }
    return !out.functions.empty();
}

bool walk_llvm_bitcode(
    const uint8_t* data,
    size_t size,
    const std::function<void(const BitcodeRecord&)>& visitor,
    std::string& out_error) {
    if (!data || size < 8) {
        out_error = "Bitcode buffer too small";
        return false;
    }

    size_t stream_off = 0;
    size_t stream_len = size;
    if (read_u32(data) == kBitcodeWrapperMagic && size >= 20) {
        stream_off = read_u32(data + 8);
        stream_len = read_u32(data + 12);
        if (stream_off + stream_len > size) {
            out_error = "Bitcode wrapper bounds invalid";
            return false;
        }
    }

    const uint8_t* stream = data + stream_off;
    if (stream_len < 4 || stream[0] != 'B' || stream[1] != 'C' || stream[2] != 0xC0 || stream[3] != 0xDE) {
        out_error = "Missing BC\\xc0\\xde bitstream magic";
        return false;
    }

    struct BlockScope {
        uint32_t block_id = 0;
        uint32_t abbrev_len = 2;
        std::vector<AbbrevDef> local_abbrevs;
    };

    std::unordered_map<uint32_t, std::vector<AbbrevDef>> blockinfo_abbrevs;
    std::vector<BlockScope> stack;
    stack.push_back({0, 2, {}});

    BitReader r{stream + 4, stream_len - 4, 0};
    uint32_t active_blockinfo_target = 0;
    std::vector<uint64_t> ops;
    std::vector<uint8_t> blob;

    while (!r.at_end() && !stack.empty()) {
        uint32_t abbrev_id = static_cast<uint32_t>(r.read_bits(stack.back().abbrev_len));
        if (abbrev_id == 0) {
            r.align32();
            if (visitor) {
                BitcodeRecord ev;
                ev.kind = BitcodeRecord::Kind::EndBlock;
                ev.block_id = stack.back().block_id;
                visitor(ev);
            }
            if (stack.size() <= 1) break;
            stack.pop_back();
        } else if (abbrev_id == 1) {
            uint32_t sub_id = static_cast<uint32_t>(r.read_vbr(8));
            uint32_t new_abbrev_len = static_cast<uint32_t>(r.read_vbr(4));
            r.align32();
            uint32_t num_words = static_cast<uint32_t>(r.read_bits(32));
            (void)num_words;
            BlockScope sub{sub_id, new_abbrev_len, {}};
            if (auto it = blockinfo_abbrevs.find(sub_id); it != blockinfo_abbrevs.end()) {
                sub.local_abbrevs = it->second;
            }
            stack.push_back(std::move(sub));
            if (visitor) {
                BitcodeRecord ev;
                ev.kind = BitcodeRecord::Kind::EnterSubblock;
                ev.block_id = sub_id;
                visitor(ev);
            }
        } else if (abbrev_id == 2) {
            AbbrevDef def = read_define_abbrev(r);
            if (stack.back().block_id == 0 /* BLOCKINFO */) {
                blockinfo_abbrevs[active_blockinfo_target].push_back(std::move(def));
            } else {
                stack.back().local_abbrevs.push_back(std::move(def));
            }
        } else {
            uint32_t rec_code = 0;
            ops.clear();
            blob.clear();
            if (abbrev_id == 3) {
                rec_code = static_cast<uint32_t>(r.read_vbr(6));
                uint64_t nops = r.read_vbr(6);
                ops.reserve(static_cast<size_t>(nops));
                for (uint64_t i = 0; i < nops; ++i) {
                    ops.push_back(r.read_vbr(6));
                }
            } else {
                uint32_t idx = abbrev_id - 4;
                if (idx >= stack.back().local_abbrevs.size()) {
                    out_error = "Invalid bitcode abbrev id";
                    return false;
                }
                decode_abbrev_record(r, stack.back().local_abbrevs[idx], rec_code, ops, blob);
            }
            uint32_t bid = stack.back().block_id;
            if (bid == 0 && rec_code == 1 && !ops.empty()) {
                active_blockinfo_target = static_cast<uint32_t>(ops[0]);
            }
            if (visitor) {
                BitcodeRecord ev;
                ev.kind = BitcodeRecord::Kind::Record;
                ev.block_id = bid;
                ev.rec_code = rec_code;
                ev.ops = &ops;
                ev.blob = &blob;
                visitor(ev);
            }
        }
    }
    return true;
}

bool inspect_llvm_bitcode(const uint8_t* data, size_t size, BitcodeSummary& out, std::string& out_error) {
    out = BitcodeSummary{};
    bool ok = walk_llvm_bitcode(
        data, size,
        [&](const BitcodeRecord& ev) {
            if (ev.kind == BitcodeRecord::Kind::EnterSubblock) {
                ++out.block_count;
                if (ev.block_id == 12 /* FUNCTION_BLOCK_ID */) ++out.function_blocks;
            } else if (ev.kind == BitcodeRecord::Kind::Record) {
                ++out.record_count;
                if (ev.block_id == 8 /* MODULE_BLOCK */ && ev.rec_code == 2 /* MODULE_CODE_TRIPLE */ && ev.ops) {
                    out.target_triple.reserve(ev.ops->size());
                    for (uint64_t c : *ev.ops) out.target_triple.push_back(static_cast<char>(c));
                } else if (ev.block_id == 14 /* VALUE_SYMTAB_BLOCK */ && ev.rec_code == 1 /* VST_CODE_ENTRY */ &&
                           ev.ops && ev.ops->size() >= 2) {
                    std::string s;
                    s.reserve(ev.ops->size() - 1);
                    for (size_t i = 1; i < ev.ops->size(); ++i) s.push_back(static_cast<char>((*ev.ops)[i]));
                    out.symbol_names.push_back(std::move(s));
                }
            }
        },
        out_error);
    return ok && out.block_count > 0;
}
