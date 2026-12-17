// CYP_BOUNDS_CULL (marker cyport_bounds_cull [count|on]): P19, CPU frustum test of the game's static-mesh draws.
// The G-buffer / depth vertex shaders of one family (vs:56bc, 0cbf, 2ba6, 5fc4, bfed, e734, ...) all compute
//   local = position0 (location 11, a normalized format) * dq.scale (+64) + dq.bias (+80)
//   rel   = (row17.xyz . local, row18.xyz . local, row19.xyz . local) + (int(rowN.w) - cam.int[608 + 4N]) * 2^-17
//   clip  = cam.m[448 + 16i] . (rel, 1)          i = 0..3 (x, y, z, w)
// with buffer(2) A: cam = *(*(A + 0) + 24), dq = *(*(A + 16) + 0) and rows 17..19 per-instance float4 attributes.
// A draw is culled when, for every instance, all 8 corners of the quantization box (bias + scale * [lo, hi]^3) lie
// outside one clip plane. The family is recognised by its vertex input (locations 11 and 17..19, the rows per
// instance); `count` tallies what would be culled, `on` also skips those draws.
std::atomic<uint64_t> g_bc_draws{0}, g_bc_verts{0}, g_bc_cull{0}, g_bc_cull_verts{0}, g_bc_miss{0}, g_bc_fmt{0},
    g_bc_inst{0}, g_bc_inst_cull{0}, g_bc_partial{0};
int bounds_cull_mode() {
    static const int m = [] {
        const char* e = ::getenv("CYP_BOUNDS_CULL");
        if (!e || !*e) return 0;
        return std::strcmp(e, "on") == 0 ? 2 : 1;
    }();
    return m;
}
// Range of a normalized vertex format's components (false: not normalized, the box is unknown).
bool bc_norm_range(VkFormat f, float& lo, float& hi) {
    switch (f) {
        case VK_FORMAT_R8G8B8A8_SNORM: case VK_FORMAT_R16G16B16A16_SNORM: case VK_FORMAT_R16G16_SNORM:
        case VK_FORMAT_R8G8_SNORM: case VK_FORMAT_A2B10G10R10_SNORM_PACK32: case VK_FORMAT_R16G16B16_SNORM:
            lo = -1.0f; hi = 1.0f; return true;
        case VK_FORMAT_R8G8B8A8_UNORM: case VK_FORMAT_R16G16B16A16_UNORM: case VK_FORMAT_R16G16_UNORM:
        case VK_FORMAT_R8G8_UNORM: case VK_FORMAT_A2B10G10R10_UNORM_PACK32: case VK_FORMAT_R16G16B16_UNORM:
        case VK_FORMAT_B8G8R8A8_UNORM:
            lo = 0.0f; hi = 1.0f; return true;
        default: return false;
    }
}
bool bc_read(uint64_t addr, void* dst, size_t n) {  // n a multiple of 8
    auto* d = static_cast<uint8_t*>(dst);
    for (size_t i = 0; i < n; i += 8) {
        uint64_t q = 0;
        if (!read_gpu_qword_fast(addr + i, q)) return false;
        std::memcpy(d + i, &q, 8);
    }
    return true;
}
struct BcVsStat {
    uint64_t draws = 0, verts = 0, cull = 0, cull_verts = 0;
};
std::mutex g_bc_vs_mtx;
std::map<std::string, BcVsStat> g_bc_vs;

bool bounds_cull_skip(CypMTLRenderCommandEncoder* enc, const PushConstantsData& pc, uint64_t idx_count,
                      uint64_t inst_count, uint64_t base_inst) {
    const int mode = bounds_cull_mode();
    if (mode == 0 || !enc->active_pso) return false;
    const VertexInputState* vi = enc->active_pso->vertex_input;
    if (!vi) return false;
    const VkVertexInputAttributeDescription* a_pos = nullptr;
    const VkVertexInputAttributeDescription* a_row[3] = {};
    for (const auto& a : vi->attrs) {
        if (a.location == 11) a_pos = &a;
        else if (a.location >= 17 && a.location <= 19) a_row[a.location - 17] = &a;
    }
    if (!a_pos || !a_row[0] || !a_row[1] || !a_row[2]) return false;
    const uint32_t rb = a_row[0]->binding;
    if (a_row[1]->binding != rb || a_row[2]->binding != rb || rb >= 32 || a_pos->binding == kZeroVertexBinding) {
        return false;
    }
    const VkVertexInputBindingDescription* bd = nullptr;
    for (const auto& b : vi->bindings) {
        if (b.binding == rb) bd = &b;
    }
    if (!bd || bd->inputRate != VK_VERTEX_INPUT_RATE_INSTANCE) return false;
    const uint64_t inst = std::max<uint64_t>(1, inst_count);
    const uint64_t verts = idx_count * inst;
    g_bc_draws.fetch_add(1, std::memory_order_relaxed);
    g_bc_verts.fetch_add(verts, std::memory_order_relaxed);
    const char* tag = enc->active_pso->vertex_fn ? enc->active_pso->vertex_fn->trace_tag : "?";

    bool culled = false;
    [&] {
        float lo = 0, hi = 0;
        bool fmt_ok = bc_norm_range(a_pos->format, lo, hi);
        for (int r = 0; r < 3 && fmt_ok; ++r) fmt_ok = a_row[r]->format == VK_FORMAT_R32G32B32A32_SFLOAT;
        if (!fmt_ok) {
            const uint64_t n = g_bc_fmt.fetch_add(1, std::memory_order_relaxed);
            if (n < 4) {
                CYP_LOGI("CYP_MTL", "bounds_cull: %s position format %d, row format %d: not bounded", tag,
                         static_cast<int>(a_pos->format), static_cast<int>(a_row[0]->format));
            }
            return;
        }
        uint64_t A = pc.bufs_a[2], T = 0, cam = 0, D = 0, dq = 0;
        float m[16], sb[8];
        int32_t ci[4];
        uint64_t stride = bd->stride;
        if (rb < 32 && (vi->dyn_stride_mask & (1u << rb))) stride = enc->vb_stride[rb];
        const uint64_t rows_base = enc->vs_args.buffers[rb];
        if (A == 0 || !read_gpu_qword_fast(A, T) || T == 0 || !read_gpu_qword_fast(T + 24, cam) || cam == 0 ||
            !read_gpu_qword_fast(A + 16, D) || D == 0 || !read_gpu_qword_fast(D, dq) || dq == 0 ||
            !bc_read(cam + 448, m, sizeof(m)) || !bc_read(cam + 608, ci, 16) || !bc_read(dq + 64, sb, 32) ||
            rows_base == 0 || stride == 0) {
            g_bc_miss.fetch_add(1, std::memory_order_relaxed);
            return;
        }
        // Local box corners.
        float corner[8][3];
        for (int c = 0; c < 8; ++c) {
            for (int k = 0; k < 3; ++k) corner[c][k] = ((c >> k) & 1 ? hi : lo) * sb[k] + sb[4 + k];
        }
        const uint64_t n_test = std::min<uint64_t>(inst, 512);  // more instances: assume visible
        uint64_t inst_cull = 0;
        for (uint64_t i = 0; i < n_test; ++i) {
            float row[3][4];
            const uint64_t ia = rows_base + (base_inst + i) * stride;
            bool ok = true;
            for (int r = 0; r < 3 && ok; ++r) {
                // Attribute offsets are 4-aligned; read the 16 bytes as two qwords when 8-aligned, else per float.
                const uint64_t ra = ia + a_row[r]->offset;
                if ((ra & 7u) == 0) {
                    ok = bc_read(ra, row[r], 16);
                } else {
                    uint64_t q0 = 0, q1 = 0, q2 = 0;
                    ok = read_gpu_qword_fast(ra - 4, q0) && read_gpu_qword_fast(ra + 4, q1) &&
                         read_gpu_qword_fast(ra + 8, q2);
                    if (ok) {
                        const uint32_t w0 = static_cast<uint32_t>(q0 >> 32), w1 = static_cast<uint32_t>(q1),
                                       w2 = static_cast<uint32_t>(q1 >> 32), w3 = static_cast<uint32_t>(q2 >> 32);
                        std::memcpy(&row[r][0], &w0, 4);
                        std::memcpy(&row[r][1], &w1, 4);
                        std::memcpy(&row[r][2], &w2, 4);
                        std::memcpy(&row[r][3], &w3, 4);
                    }
                }
            }
            if (!ok) {
                g_bc_miss.fetch_add(1, std::memory_order_relaxed);
                return;
            }
            float tr[3];
            for (int r = 0; r < 3; ++r) {
                int32_t wi;
                std::memcpy(&wi, &row[r][3], 4);
                tr[r] = static_cast<float>(wi - ci[r]) * (1.0f / 131072.0f);
            }
            // Outside flags per plane: bit p set while every corner so far is outside plane p.
            uint32_t all_out = 0x3Fu;
            for (int c = 0; c < 8 && all_out; ++c) {
                float p[3];
                for (int r = 0; r < 3; ++r) {
                    p[r] = row[r][0] * corner[c][0] + row[r][1] * corner[c][1] + row[r][2] * corner[c][2] + tr[r];
                }
                float cl[4];
                for (int k = 0; k < 4; ++k) {
                    cl[k] = m[4 * k] * p[0] + m[4 * k + 1] * p[1] + m[4 * k + 2] * p[2] + m[4 * k + 3];
                }
                const float w = cl[3], eps = 1e-3f * (std::fabs(w) + 1.0f);
                uint32_t out = 0;
                if (cl[0] + w < -eps) out |= 1u;
                if (w - cl[0] < -eps) out |= 2u;
                if (cl[1] + w < -eps) out |= 4u;
                if (w - cl[1] < -eps) out |= 8u;
                if (cl[2] < -eps) out |= 16u;
                if (w - cl[2] < -eps) out |= 32u;
                all_out &= out;
            }
            if (all_out) ++inst_cull;
        }
        g_bc_inst.fetch_add(inst, std::memory_order_relaxed);
        g_bc_inst_cull.fetch_add(inst_cull, std::memory_order_relaxed);
        if (inst_cull == inst) {
            culled = true;
        } else if (inst_cull) {
            g_bc_partial.fetch_add(1, std::memory_order_relaxed);
        }
    }();
    if (culled) {
        g_bc_cull.fetch_add(1, std::memory_order_relaxed);
        g_bc_cull_verts.fetch_add(verts, std::memory_order_relaxed);
    }
    {
        std::lock_guard lk(g_bc_vs_mtx);
        BcVsStat& s = g_bc_vs[tag];
        ++s.draws;
        s.verts += verts;
        if (culled) {
            ++s.cull;
            s.cull_verts += verts;
        }
    }
    const uint64_t n = g_bc_draws.load(std::memory_order_relaxed);
    if (n <= 4 || (n & 0x7FFFu) == 0) {
        CYP_LOGI("CYP_MTL",
                 "bounds_cull(%s): %llu draws / %llu M verts, culled %llu draws / %llu M verts; instances %llu, culled "
                 "%llu, draws partly culled %llu; unreadable %llu, unbounded format %llu",
                 mode == 2 ? "on" : "count", static_cast<unsigned long long>(n),
                 static_cast<unsigned long long>(g_bc_verts.load(std::memory_order_relaxed) / 1000000),
                 static_cast<unsigned long long>(g_bc_cull.load(std::memory_order_relaxed)),
                 static_cast<unsigned long long>(g_bc_cull_verts.load(std::memory_order_relaxed) / 1000000),
                 static_cast<unsigned long long>(g_bc_inst.load(std::memory_order_relaxed)),
                 static_cast<unsigned long long>(g_bc_inst_cull.load(std::memory_order_relaxed)),
                 static_cast<unsigned long long>(g_bc_partial.load(std::memory_order_relaxed)),
                 static_cast<unsigned long long>(g_bc_miss.load(std::memory_order_relaxed)),
                 static_cast<unsigned long long>(g_bc_fmt.load(std::memory_order_relaxed)));
        if ((n & 0x3FFFFu) == 0) {
            std::lock_guard lk(g_bc_vs_mtx);
            for (const auto& [k, s] : g_bc_vs) {
                if (s.verts < 1000000) continue;
                CYP_LOGI("CYP_MTL", "bounds_cull   %s: %llu draws / %llu M verts, culled %llu / %llu M", k.c_str(),
                         static_cast<unsigned long long>(s.draws), static_cast<unsigned long long>(s.verts / 1000000),
                         static_cast<unsigned long long>(s.cull),
                         static_cast<unsigned long long>(s.cull_verts / 1000000));
            }
        }
    }
    return mode == 2 && culled;
}
