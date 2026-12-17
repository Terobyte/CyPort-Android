struct ComputeLimits {
    uint32_t max_size[3] = {1024, 1024, 64};
    uint32_t max_invocations = 1024;
    uint32_t subgroup_size = 64;
    uint32_t max_groups[3] = {65535, 65535, 65535};  // maxComputeWorkGroupCount (Vulkan's guaranteed minimum)
};
const ComputeLimits& compute_limits() {
    static ComputeLimits lim = [] {
        ComputeLimits l;
        if (!g_vk || g_vk->physical_device() == VK_NULL_HANDLE) return l;
        VkPhysicalDeviceSubgroupProperties sgp{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES};
        VkPhysicalDeviceProperties2 pp2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
        pp2.pNext = &sgp;
        vkGetPhysicalDeviceProperties2(g_vk->physical_device(), &pp2);
        for (int i = 0; i < 3; ++i) l.max_size[i] = pp2.properties.limits.maxComputeWorkGroupSize[i];
        l.max_invocations = pp2.properties.limits.maxComputeWorkGroupInvocations;
        // With the wave pinned to 64 a workgroup holds at most maxComputeWorkgroupSubgroups waves (Turnip on
        // Adreno 6xx / 7xx reports invocations for 128-lane waves).
        if (const uint32_t w64 = g_vk->wave64_max_invocations()) l.max_invocations = std::min(l.max_invocations, w64);
        for (int i = 0; i < 3; ++i) {
            l.max_size[i] = std::min(l.max_size[i], l.max_invocations);
            if (pp2.properties.limits.maxComputeWorkGroupCount[i]) l.max_groups[i] = pp2.properties.limits.maxComputeWorkGroupCount[i];
        }
        l.subgroup_size = g_vk->translated_subgroup_size();
        if (!l.subgroup_size && sgp.subgroupSize) l.subgroup_size = sgp.subgroupSize;
        CYP_LOGI(kTag, "Compute limits: workgroup %ux%ux%u, %u invocations, subgroup %u, group count %ux%ux%u",
                 l.max_size[0], l.max_size[1], l.max_size[2], l.max_invocations, l.subgroup_size, l.max_groups[0],
                 l.max_groups[1], l.max_groups[2]);
        return l;
    }();
    return lim;
}

VkPipeline create_compute_pipeline(CypMTLFunction* fn, uint32_t x, uint32_t y, uint32_t z) {
    const uint32_t spec_data[3] = {x, y, z};
    const VkSpecializationMapEntry entries[3] = {{0, 0, 4}, {1, 4, 4}, {2, 8, 4}};
    VkSpecializationInfo spec{3, entries, sizeof(spec_data), spec_data};

    VkComputePipelineCreateInfo cpci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    cpci.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    cpci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    // The function's module, or one made from the SPIR-V cache for this compile (fn_module_for_compile); the latter
    // is destroyed when this function returns, after the driver statistics / IR dump below have used the pipeline.
    struct TempModules {
        std::vector<VkShaderModule> v;
        ~TempModules() {
            for (VkShaderModule m : v) vkDestroyShaderModule(g_vk->device(), m, nullptr);
        }
    } temp_modules;
    // First by module identifier (a pipeline-cache hit reads no SPIR-V), then from the module.
    VkPipelineShaderStageModuleIdentifierCreateInfoEXT idci{};
    const bool by_id = fn_has_identifier(fn);
    cpci.stage.module = by_id ? VK_NULL_HANDLE : fn_module_for_compile(fn, temp_modules.v);
    if (!by_id && cpci.stage.module == VK_NULL_HANDLE) return VK_NULL_HANDLE;  // logged by fn_module_for_compile
    cpci.stage.pName = "main";
    cpci.stage.pSpecializationInfo = &spec;
    // 64-lane waves on GPUs that could run 128 (Adreno 6xx / 7xx; vk_context.hpp kTranslatorWave). compute_variant
    // keeps the workgroup within maxComputeWorkgroupSubgroups * 64.
    cpci.stage.pNext = g_vk->wave64_stage_pnext(VK_SHADER_STAGE_COMPUTE_BIT);
    const void* const stage_pnext = cpci.stage.pNext;
    if (by_id) fn_stage_by_identifier(fn, cpci.stage, idci);
    // A kernel translated with its linked ray tracing functions reads the set of top-level structures.
    cpci.layout = fn->rt_linked ? rt::pipeline_layout() : g_shared_pipeline_layout;
    if (g_perf_diag && g_vk->supports_executable_stats()) cpci.flags |= VK_PIPELINE_CREATE_CAPTURE_STATISTICS_BIT_KHR;
    VkPipeline pipe = VK_NULL_HANDLE;
    InflightPipeline* inflight = inflight_begin();
    if (inflight) {
        std::snprintf(inflight->desc, sizeof(inflight->desc), "compute fn=%s(%zu w) %s tg=%ux%ux%u",
                      fn_name_or(fn, "?"), fn_words(fn), trace_fn_tag(fn).c_str(), x, y, z);
        inflight_set_stage(inflight, 0, fn);
        inflight_set_stage(inflight, 1, nullptr);
    }
    const int64_t t0 = steady_now_ns();
    g_pipeline_compile_depth.fetch_add(1, std::memory_order_relaxed);
    VkResult r = VK_PIPELINE_COMPILE_REQUIRED;
    if (by_id) {
        const VkPipelineCreateFlags flags = cpci.flags;
        cpci.flags |= VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT;
        r = vkCreateComputePipelines(g_vk->device(), g_vk->pipeline_cache(), 1, &cpci, nullptr, &pipe);
        (r == VK_SUCCESS ? g_stat_fn_id_hits : g_stat_fn_id_misses).fetch_add(1, std::memory_order_relaxed);
        cpci.flags = flags;
        if (r != VK_SUCCESS) {  // not cached: from the module
            pipe = VK_NULL_HANDLE;
            cpci.stage.pNext = stage_pnext;
            cpci.stage.module = fn_module_for_compile(fn, temp_modules.v);
            r = cpci.stage.module != VK_NULL_HANDLE ? VK_PIPELINE_COMPILE_REQUIRED : VK_ERROR_INITIALIZATION_FAILED;
        }
    }
    if (r == VK_PIPELINE_COMPILE_REQUIRED) {
        r = vkCreateComputePipelines(g_vk->device(), g_vk->pipeline_cache(), 1, &cpci, nullptr, &pipe);
    }
    g_pipeline_compile_depth.fetch_sub(1, std::memory_order_relaxed);
    inflight_end(inflight);
    const int64_t dt = steady_now_ns() - t0;
    g_pipeline_compile_ns.fetch_add(static_cast<uint64_t>(dt), std::memory_order_relaxed);
    if (dt >= kSlowPipelineNs && note_slow_pipeline()) {
        // Compute pipelines are built lazily at the first dispatch, i.e. on the game's render thread.
        CYP_LOGI(kTag, "Slow pipeline compile: %.0f ms compute fn=%s(%zu)%s tg=%ux%ux%u", static_cast<double>(dt) * 1e-6,
                 !fn->meta.name.empty() ? fn->meta.name.c_str() : "cs", fn_words(fn), fn_tag(fn), x, y, z);
    }
    if (r != VK_SUCCESS) {
        CYP_LOGE(kTag, "vkCreateComputePipelines failed (%d): fn=%s tg=%ux%ux%u%s", static_cast<int>(r),
                 !fn->meta.name.empty() ? fn->meta.name.c_str() : "cs", x, y, z, fn_tag(fn));
        return VK_NULL_HANDLE;
    }
    g_pipelines_created.fetch_add(1, std::memory_order_relaxed);
    maybe_save_pipeline_cache();
    // The PSO library replays a compute pipeline from its function alone; a ray tracing one is its kernel plus the
    // linked functions, which the library does not record.
    if (!fn->rt_linked) psolib_record_compute(fn, x, y, z);
    if (!t_psolib_warmup) note_driver_stats(trace_fn_tag(fn), pipe);
    if (cpci.stage.module != VK_NULL_HANDLE) maybe_dump_compute_ir(trace_fn_tag(fn), cpci);  // needs the module
    return pipe;
}

constexpr uint32_t kDefaultTg[3] = {8, 8, 1};

std::mutex g_cs_variant_mtx;
struct CsVariantKey {
    const void* pso;
    uint32_t x, y, z;
    bool operator==(const CsVariantKey& o) const { return pso == o.pso && x == o.x && y == o.y && z == o.z; }
};
struct CsVariantKeyHash {
    size_t operator()(const CsVariantKey& k) const {
        uint64_t h = reinterpret_cast<uintptr_t>(k.pso) * 0x9E3779B97F4A7C15ULL;
        h ^= (static_cast<uint64_t>(k.x) << 40) ^ (static_cast<uint64_t>(k.y) << 20) ^ k.z;
        return static_cast<size_t>(h ^ (h >> 29));
    }
};
std::unordered_map<CsVariantKey, VkPipeline, CsVariantKeyHash> g_cs_variants;  // guarded by g_cs_variant_mtx
// PSOs with a variant being compiled (outside the lock); compute_pso_dtor waits for them on g_cs_compiled_cv, so no
// variant of a dead PSO enters g_cs_variants for a later PSO at the same address to inherit.
std::unordered_multiset<const void*> g_cs_compiling;  // guarded by g_cs_variant_mtx
std::condition_variable g_cs_compiled_cv;
// 0.1.270: variants being compiled right now (a dispatch waits for a background compile of the same variant instead
// of compiling it a second time), variants a background thread built that no dispatch has asked for yet, and how often
// each threadgroup size was asked for by a dispatch (the guess for functions the PSO library does not know). All
// guarded by g_cs_variant_mtx.
std::unordered_set<CsVariantKey, CsVariantKeyHash> g_cs_inflight;
std::unordered_set<CsVariantKey, CsVariantKeyHash> g_cs_pre_unused;
std::unordered_map<uint64_t, uint32_t> g_cs_tg_hist;  // x | y << 21 | z << 42 -> new variants at a dispatch
uint32_t g_cs_tg_hist_total = 0;
std::atomic<uint64_t> g_cs_dispatch_compiles{0}, g_cs_dispatch_compile_ns{0};
std::atomic<uint64_t> g_cs_precompiled{0}, g_cs_precompiled_used{0};

// Compute PSO released by the game: drop its function and its cached variants (a later PSO at the same address
// must not inherit them). Their VkPipelines go once command buffers in flight are done with them (retire_pipelines).
// The PSO's variant_slots hold only pipelines that are also in g_cs_variants, so they are retired here too.
void compute_pso_dtor(objc::ObjcObject* o) {
    auto* pso = static_cast<CypMTLComputePipelineState*>(o);
    bg_cancel_owner(pso);  // queued background compiles of its variants are dropped, a running one finishes
    std::vector<VkPipeline> pipes{pso->pipeline};
    pso->pipeline = VK_NULL_HANDLE;
    {
        std::unique_lock lock(g_cs_variant_mtx);
        g_cs_compiled_cv.wait(lock, [pso] { return g_cs_compiling.count(pso) == 0; });
        std::erase_if(g_cs_pre_unused, [pso](const CsVariantKey& k) { return k.pso == pso; });
        std::erase_if(g_cs_variants, [pso, &pipes](const auto& kv) {
            if (kv.first.pso != pso) return false;
            pipes.push_back(kv.second);
            return true;
        });
    }
    retire_pipelines(std::move(pipes));
    hold_function(pso->fn, nullptr);
    rt::pso_release(pso);
}

// Pipeline specialised for Metal's threadsPerThreadgroup (translated shaders take WorkgroupSize from
// SpecIds 0..2). Returns VK_NULL_HANDLE when the size is not supported by the device.
VkPipeline compute_variant(CypMTLComputePipelineState* pso, MTLSize tg) {
    if (!pso || !fn_has_module(pso->fn)) return pso ? pso->pipeline : VK_NULL_HANDLE;
    uint32_t x = static_cast<uint32_t>(std::max<uint64_t>(1, tg.width));
    uint32_t y = static_cast<uint32_t>(std::max<uint64_t>(1, tg.height));
    uint32_t z = static_cast<uint32_t>(std::max<uint64_t>(1, tg.depth));
    if (x == kDefaultTg[0] && y == kDefaultTg[1] && z == kDefaultTg[2] && pso->pipeline != VK_NULL_HANDLE) {
        return pso->pipeline;
    }
    const ComputeLimits& lim = compute_limits();
    if (x > lim.max_size[0] || y > lim.max_size[1] || z > lim.max_size[2] ||
        static_cast<uint64_t>(x) * y * z > lim.max_invocations) {
        static std::atomic<uint32_t> warn{0};
        if (warn.fetch_add(1, std::memory_order_relaxed) < 20) {
            CYP_LOGE(kTag, "threadsPerThreadgroup %ux%ux%u exceeds device limits (%ux%ux%u, %u); dispatch dropped (fn=%s)",
                     x, y, z, lim.max_size[0], lim.max_size[1], lim.max_size[2], lim.max_invocations,
                     pso->fn->meta.name.c_str());
        }
        return VK_NULL_HANDLE;
    }
    const CsVariantKey key{pso, x, y, z};
    // R10: the PSO's own slots first (no lock); see CypMTLComputePipelineState::variant_slots.
    const bool use_slots = !legacy_record_paths();
    const uint64_t slot_key = static_cast<uint64_t>(x) | (static_cast<uint64_t>(y) << 21) | (static_cast<uint64_t>(z) << 42);
    if (use_slots) {
        for (const auto& s : pso->variant_slots) {
            const uint64_t k = s.key.load(std::memory_order_acquire);
            if (k == slot_key) return s.pipe;
            if (k == 0) break;  // slots are claimed in order: no later one is in use
        }
    }
    // Caches `pipe`, the value g_cs_variants holds for `key`, in a free slot (first claim wins; full = map only).
    // A background compile leaves the slots alone, so the first dispatch takes the map path and is counted.
    auto remember = [pso, slot_key, use_slots](VkPipeline pipe) {
        if (!use_slots || t_bg_worker) return;
        for (auto& s : pso->variant_slots) {
            uint64_t expected = 0;
            if (s.key.compare_exchange_strong(expected, CypMTLComputePipelineState::kVariantClaiming,
                                              std::memory_order_acq_rel)) {
                s.pipe = pipe;
                s.key.store(slot_key, std::memory_order_release);
                return;
            }
            if (expected == slot_key) return;  // another thread cached it already
        }
    };
    {
        std::unique_lock lock(g_cs_variant_mtx);
        // A background thread compiling this very variant: wait for it rather than compile it twice (0.1.270).
        if (g_cs_inflight.count(key)) {
            g_cs_compiled_cv.wait(lock, [&key] { return g_cs_inflight.count(key) == 0; });
        }
        auto it = g_cs_variants.find(key);
        if (it != g_cs_variants.end()) {
            const VkPipeline found = it->second;
            if (!t_bg_worker && g_cs_pre_unused.erase(key)) {
                g_cs_precompiled_used.fetch_add(1, std::memory_order_relaxed);
            }
            remember(found);
            return found;
        }
        g_cs_compiling.insert(pso);
        g_cs_inflight.insert(key);
        if (!t_bg_worker) {
            ++g_cs_tg_hist[slot_key];
            ++g_cs_tg_hist_total;
        }
    }
    // Compiled outside the lock (until 0.1.187 a compile, tens of ms on a pipeline cache miss, held every other
    // thread's variant lookup; docs/optimization-audit-5.md, Ch4). Two dispatch threads building the same new variant
    // at once both compile; the second result is dropped (it was never recorded into a command buffer).
    const int64_t t0 = steady_now_ns();
    VkPipeline pipe = create_compute_pipeline(pso->fn, x, y, z);
    if (!t_bg_worker) {
        g_cs_dispatch_compiles.fetch_add(1, std::memory_order_relaxed);
        g_cs_dispatch_compile_ns.fetch_add(static_cast<uint64_t>(steady_now_ns() - t0), std::memory_order_relaxed);
    }
    std::lock_guard lock(g_cs_variant_mtx);
    g_cs_compiling.erase(g_cs_compiling.find(pso));
    g_cs_inflight.erase(key);
    g_cs_compiled_cv.notify_all();
    auto [it, inserted] = g_cs_variants.emplace(key, pipe);  // failures are cached as VK_NULL_HANDLE (logged once)
    if (inserted && t_bg_worker && pipe != VK_NULL_HANDLE) {
        g_cs_pre_unused.insert(key);
        g_cs_precompiled.fetch_add(1, std::memory_order_relaxed);
    }
    if (!inserted) {
        if (pipe != VK_NULL_HANDLE && pipe != it->second) vkDestroyPipeline(g_vk->device(), pipe, nullptr);
        remember(it->second);
        return it->second;
    }
    remember(pipe);
    return pipe;
}

void* dev_new_compute_pso(CypMTLDevice* dev, objc::SEL, CypMTLFunction* fn, void** error) {
    // A kernel that traces rays, asked for without a descriptor: no linked functions.
    if (fn && fn->rt_kernel) return rt::new_pipeline_state(dev, fn, nullptr, error);
    if (!fn_has_module(fn) || !g_vk || g_vk->device() == VK_NULL_HANDLE || !ensure_bindless_infra()) {
        static std::atomic<uint32_t> s_warn{0};
        if (s_warn.fetch_add(1, std::memory_order_relaxed) < 32) {
            CYP_LOGE(kTag, "newComputePipelineState -> nil: fn=%p %s (%s); the game's dispatches with it are dropped",
                     static_cast<void*>(fn), fn ? trace_fn_tag(fn).c_str() : "-",
                     !fn ? "no function" : !fn_has_module(fn) ? "no VkShaderModule" : "Vulkan not ready");
        }
        return nullptr;
    }
    auto* pso = static_cast<CypMTLComputePipelineState*>(objc::alloc_object(g_cls_compute_pso, sizeof(CypMTLComputePipelineState)));
    pso->pipeline_layout = g_shared_pipeline_layout;
    hold_function(pso->fn, fn);  // variants are built from it at dispatch time, long after the game released it
    objc::set_object_dtor(pso, &compute_pso_dtor);

    static std::atomic<uint64_t> cs_pso_log{0};
    if (cs_pso_log.fetch_add(1, std::memory_order_relaxed) < 20 || fn->is_fallback) {
        CYP_LOGI(kTag, "Creating compute PSO (pipelines are built per threadgroup size at dispatch): fn=%s(%zu)%s",
                 !fn->meta.name.empty() ? fn->meta.name.c_str() : "cs", fn_words(fn), fn_tag(fn));
    }
    // Pipelines are compiled lazily at the first dispatch, specialised for the threadgroup size actually
    // used (compiling every PSO eagerly at 8x8x1 took ~2 minutes at startup and was mostly wasted).
    pso->pipeline = VK_NULL_HANDLE;
    // 0.1.270: ...but the sizes the PSO library recorded for this function (earlier runs, earlier PSOs of this run), or
    // failing that the size dispatches asked for most in this run, are compiled ahead by a background thread, so the
    // first dispatch finds its pipeline (it waits for one still compiling) instead of compiling on the render thread.
    if (g_debug_opts.compute_precompile && !fn->rt_linked) {
        std::vector<std::array<uint32_t, 3>> sizes;
        if (fn->lib_key) {
            std::lock_guard lock(g_psolib_mtx);
            if (auto it = g_psolib_cs_sizes.find(fn->lib_key); it != g_psolib_cs_sizes.end()) sizes = it->second;
        }
        bool guessed = false;
        if (sizes.empty()) {
            std::lock_guard lock(g_cs_variant_mtx);
            // A guess only once the run has seen enough dispatches, and only when one size clearly leads.
            uint64_t best = 0;
            uint32_t best_n = 0;
            for (const auto& [k, n] : g_cs_tg_hist) {
                if (n > best_n) best = k, best_n = n;
            }
            if (g_cs_tg_hist_total >= 32 && best_n * 3 >= g_cs_tg_hist_total) {
                sizes.push_back({static_cast<uint32_t>(best & 0x1FFFFF), static_cast<uint32_t>((best >> 21) & 0x1FFFFF),
                                 static_cast<uint32_t>(best >> 42)});
                guessed = true;
            }
        }
        if (sizes.size() > 4) sizes.resize(4);
        for (const auto& tg : sizes) {
            bg_submit(pso, true, [pso, tg] { compute_variant(pso, MTLSize{tg[0], tg[1], tg[2]}); });
        }
        static std::atomic<uint32_t> s_log{0};
        if (!sizes.empty() && s_log.fetch_add(1, std::memory_order_relaxed) < 5) {
            CYP_LOGI(kTag, "Compute PSO %s: %zu threadgroup size(s) queued for a background compile (%s, first %ux%ux%u)",
                     fn_tag(fn), sizes.size(), guessed ? "guessed from this run's dispatches" : "from the PSO library",
                     sizes[0][0], sizes[0][1], sizes[0][2]);
        }
    }
    return pso;
}

// --- PSO library warm-up -----------------------------------------------------------------------------------
struct WarmState {
    bool compute = false;
    uint64_t fn0 = 0;  // compute function / vertex function (0 = stub)
    uint64_t fn1 = 0;  // fragment function (0 = stub)
    uint32_t x = 1, y = 1, z = 1;
    bool raster = true;
    RtSignature sig;
    BlendStates blend{};
    const VertexInputState* vin = nullptr;  // G/R lines since 0.1.15; nullptr = no vertex buffers
    bool legacy_vin = false;                // G line from before 0.1.15 (vertex input unknown)
    bool legacy_sig = false;                // G line (before 0.1.23): attachment signature not recorded
    bool clamp = false;                     // R line with "DC": static depth-clamp variant (0.1.234+)
    const std::string* line = nullptr;
};

// Reads " <blendEnable> <srcC> <dstC> <opC> <srcA> <dstA> <opA> <mask>" into `c`; returns chars consumed or -1.
int parse_blend_fields(const char* p, VkPipelineColorBlendAttachmentState& c) {
    int sc = 0, dc = 0, oc = 0, sa = 0, da = 0, oa = 0, consumed = 0;
    unsigned be = 0, mask = 0;
    if (std::sscanf(p, " %u %d %d %d %d %d %d %u%n", &be, &sc, &dc, &oc, &sa, &da, &oa, &mask, &consumed) != 8) return -1;
    c.blendEnable = be ? VK_TRUE : VK_FALSE;
    c.srcColorBlendFactor = static_cast<VkBlendFactor>(sc);
    c.dstColorBlendFactor = static_cast<VkBlendFactor>(dc);
    c.colorBlendOp = static_cast<VkBlendOp>(oc);
    c.srcAlphaBlendFactor = static_cast<VkBlendFactor>(sa);
    c.dstAlphaBlendFactor = static_cast<VkBlendFactor>(da);
    c.alphaBlendOp = static_cast<VkBlendOp>(oa);
    c.colorWriteMask = mask;
    return consumed;
}

// Optional trailing vertex input token of R/G lines ("V2:..."); empty = no vertex buffers.
bool parse_warm_vin(const char* rest, WarmState& s) {
    while (*rest == ' ') ++rest;
    if (!*rest) return true;
    if (std::strncmp(rest, "V2:", 3) != 0) return false;
    VertexInputState vi;
    if (!decode_vertex_input(rest, vi)) return false;
    s.vin = intern_vertex_input(std::move(vi));
    return true;
}

bool parse_warm_state(const std::string& line, WarmState& s) {
    unsigned long long a = 0, b = 0;
    if (line[0] == 'C') {
        unsigned x = 0, y = 0, z = 0;
        if (std::sscanf(line.c_str(), "C %llx %u %u %u", &a, &x, &y, &z) != 4 || !a || !x || !y || !z) return false;
        s.compute = true;
        s.fn0 = a;
        s.x = x;
        s.y = y;
        s.z = z;
        return true;
    }
    if (line[0] == 'R') {  // 0.1.23+: MRT + depth/stencil
        int raster = 0, ds = 0, consumed = 0;
        unsigned n = 0;
        if (std::sscanf(line.c_str(), "R %llx %llx %d %d %u%n", &a, &b, &raster, &ds, &n, &consumed) != 5 ||
            n > kMaxColorAttachments) {
            return false;
        }
        const char* p = line.c_str() + consumed;
        for (unsigned i = 0; i < n; ++i) {
            int fmt = 0, c1 = 0;
            if (std::sscanf(p, " %d%n", &fmt, &c1) != 1 || fmt < 0) return false;
            p += c1;
            const int c2 = parse_blend_fields(p, s.blend[i]);
            if (c2 < 0) return false;
            p += c2;
            s.sig.color[i] = static_cast<VkFormat>(fmt);
        }
        s.sig.ds = static_cast<VkFormat>(ds);
        while (*p == ' ') ++p;
        if (p[0] == 'D' && p[1] == 'C' && (p[2] == ' ' || p[2] == '\0')) {
            s.clamp = true;
            p += 2;
        }
        if (!parse_warm_vin(p, s)) return false;
        s.fn0 = a;
        s.fn1 = b;
        s.raster = raster != 0;
        return true;
    }
    if (line[0] == 'G') {  // before 0.1.23: one color attachment, no depth
        int raster = 0, fmt = 0, consumed = 0;
        if (std::sscanf(line.c_str(), "G %llx %llx %d %d%n", &a, &b, &raster, &fmt, &consumed) != 4 || fmt <= 0) {
            return false;
        }
        const char* p = line.c_str() + consumed;
        const int c2 = parse_blend_fields(p, s.blend[0]);
        if (c2 < 0) return false;
        p += c2;
        while (*p == ' ') ++p;
        if (std::strncmp(p, "V2:", 3) == 0) {
            if (!parse_warm_vin(p, s)) return false;
        } else {
            s.legacy_vin = true;
        }
        s.sig.color[0] = static_cast<VkFormat>(fmt);
        s.legacy_sig = true;
        s.fn0 = a;
        s.fn1 = b;
        s.raster = raster != 0;
        return true;
    }
    return false;
}

// Runs fn(i) for i in [0, n) on a few worker threads; fn must be thread-safe.
template <typename Fn>
void parallel_for(size_t n, Fn&& fn) {
    // The cores the process may use (its cpuset and the launcher's CPU mask), one left for the rest of the app.
    const unsigned hc = static_cast<unsigned>(device::usable_cpu_count());
    const size_t workers = std::min<size_t>(n, std::clamp<unsigned>(hc > 1 ? hc - 1 : 1, 2u, 6u));
    std::atomic<size_t> next{0};
    auto body = [&] {
        for (size_t i = next.fetch_add(1); i < n; i = next.fetch_add(1)) fn(i);
    };
    std::vector<std::thread> pool;
    for (size_t w = 1; w < workers; ++w) pool.emplace_back(body);
    body();
    for (auto& t : pool) t.join();
}

PipelineWarmupResult warm_up_pipelines_impl() {
    PipelineWarmupResult res;
    const std::string dir = g_debug_opts.pso_library_dir;
    if (dir.empty() || !g_vk || g_vk->device() == VK_NULL_HANDLE || !ensure_bindless_infra()) return res;
    const auto t_start = std::chrono::steady_clock::now();
    auto elapsed_s = [&] {
        return std::chrono::duration<double>(std::chrono::steady_clock::now() - t_start).count();
    };

    std::vector<std::string> lines;
    {
        std::lock_guard lock(g_psolib_mtx);
        if (!psolib_load_locked()) return res;
        lines.assign(g_psolib_states.begin(), g_psolib_states.end());
    }
    res.recorded = static_cast<uint32_t>(lines.size());

    // States already compiled into the current VkPipelineCache (stale when the cache was not loaded: a new
    // cache version, a driver update or a first run).
    const std::string& cache_path = g_debug_opts.pipeline_cache_path;
    // Next to the per-driver cache file (key_pipeline_cache_by_driver): vk_pipeline_cache.<uuid>.warmed.txt.
    const std::string warmed_path =
        cache_path.empty() ? std::string() : std::filesystem::path(cache_path).replace_extension(".warmed.txt").string();
    std::unordered_set<std::string> warmed;
    if (!warmed_path.empty()) {
        if (!g_pipeline_cache_loaded.load()) {
            std::remove(warmed_path.c_str());
        } else if (FILE* f = std::fopen(warmed_path.c_str(), "r")) {
            char buf[2048];
            while (std::fgets(buf, sizeof(buf), f)) warmed.emplace(buf, std::strcspn(buf, "\r\n"));
            std::fclose(f);
        }
    }
    std::vector<WarmState> todo;
    std::unordered_set<uint64_t> fn_keys;
    uint32_t legacy_lines = 0;
    for (const auto& l : lines) {
        if (warmed.count(l)) continue;
        WarmState s;
        if (!parse_warm_state(l, s)) {
            CYP_LOGW(kTag, "PSO library: unreadable state line '%s' ignored", l.c_str());
            continue;
        }
        s.line = &l;
        if (s.legacy_sig) {  // pre-0.1.23 state: no shaders to translate, nothing to build
            ++legacy_lines;
            continue;
        }
        if (s.fn0) fn_keys.insert(s.fn0);
        if (s.fn1) fn_keys.insert(s.fn1);
        todo.push_back(s);
    }
    res.pending = static_cast<uint32_t>(todo.size());
    if (legacy_lines) {
        CYP_LOGI(kTag, "PSO warm-up: %u pre-0.1.23 graphics states (no depth/MRT signature) skipped; the game "
                 "records them again", legacy_lines);
    }
    if (todo.empty()) {
        CYP_LOGI(kTag, "PSO warm-up: all %u recorded pipelines are already in the pipeline cache", res.recorded);
        return res;
    }
    CYP_LOGI(kTag, "PSO warm-up: %zu of %u recorded pipelines to build (%zu shaders)...", todo.size(), res.recorded,
             fn_keys.size());

    // 1) Shaders: AIR -> SPIR-V (mostly SPIR-V disk-cache hits) + VkShaderModule.
    std::vector<uint64_t> keys(fn_keys.begin(), fn_keys.end());
    std::vector<std::unique_ptr<CypMTLFunction>> fns(keys.size());
    std::atomic<uint32_t> fn_done{0};
    std::atomic<int64_t> last_log_ns{steady_now_ns()};
    auto progress = [&](const char* what, uint32_t done, size_t total) {
        // For the launcher's on-screen note: 's'haders or 'p'ipelines.
        set_startup_stage(what[0] == 's' ? StartupStage::WarmupShaders : StartupStage::WarmupPipelines, done,
                          static_cast<uint32_t>(total));
        const int64_t now = steady_now_ns();
        int64_t prev = last_log_ns.load(std::memory_order_relaxed);
        if (now - prev < 1'500'000'000LL || !last_log_ns.compare_exchange_strong(prev, now)) return;
        CYP_LOGI(kTag, "PSO warm-up: %s %u/%zu (%.0f%%), %.0f s", what, done, total,
                 total ? 100.0 * done / static_cast<double>(total) : 100.0, elapsed_s());
    };
    parallel_for(keys.size(), [&](size_t i) {
        auto fn = std::make_unique<CypMTLFunction>();
        fn->isa = g_cls_function;
        std::string err;
        ShaderTranslateInfo info;
        if (psolib_load_fn(dir, keys[i], fn->meta) && translate_air_to_spirv(fn->meta, fn->spirv, err, &info)) {
            fn->is_fallback = info.fallback;
            fn->is_passthrough = info.passthrough;
            set_fn_trace_tag(fn.get());
            fn->lib_key = keys[i];
            scan_spirv_vertex_inputs(fn->spirv, fn.get());
            VkShaderModuleCreateInfo smci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
            smci.codeSize = fn->spirv.size() * sizeof(uint32_t);
            smci.pCode = fn->spirv.data();
            if (vkCreateShaderModule(g_vk->device(), &smci, nullptr, &fn->module) == VK_SUCCESS) {
                std::vector<uint8_t>().swap(fn->meta.bitcode);  // only the module is needed from here on
                // The SPIR-V stays until the warm-up ends (fns.clear() below): if the driver's compiler faults on
                // a pipeline, the crash report dumps exactly what it was compiling. Without it the report of
                // Qualcomm's compiler crash (0.1.116) named the shaders but had nothing to save.
                fns[i] = std::move(fn);
            }
        } else {
            CYP_LOGW(kTag, "PSO warm-up: shader %016llx unavailable (%s)", static_cast<unsigned long long>(keys[i]),
                     err.empty() ? "missing or corrupt library file" : err.c_str());
        }
        progress("shaders", fn_done.fetch_add(1) + 1, keys.size());
    });
    std::unordered_map<uint64_t, CypMTLFunction*> by_key;
    for (size_t i = 0; i < keys.size(); ++i) {
        if (fns[i]) by_key.emplace(keys[i], fns[i].get());
    }

    // 2) Pipelines (against the shared per-signature compatibility render passes).
    const ComputeLimits& lim = compute_limits();
    std::mutex done_mtx;
    std::vector<const std::string*> done_lines;
    std::atomic<uint32_t> built{0}, failed{0}, skipped{0}, n_done{0};
    parallel_for(todo.size(), [&](size_t i) {
        t_psolib_warmup = true;
        const WarmState& s = todo[i];
        CypMTLFunction* f0 = nullptr;
        CypMTLFunction* f1 = nullptr;
        bool have = true;
        if (s.fn0) {
            auto it = by_key.find(s.fn0);
            have = it != by_key.end();
            if (have) f0 = it->second;
        }
        if (have && s.fn1) {
            auto it = by_key.find(s.fn1);
            have = it != by_key.end();
            if (have) f1 = it->second;
        }
        VkPipeline pipe = VK_NULL_HANDLE;
        if (!have) {
            skipped.fetch_add(1);
        } else if (s.compute) {
            if (s.x <= lim.max_size[0] && s.y <= lim.max_size[1] && s.z <= lim.max_size[2] &&
                static_cast<uint64_t>(s.x) * s.y * s.z <= lim.max_invocations) {
                pipe = create_compute_pipeline(f0, s.x, s.y, s.z);
            }
            (pipe != VK_NULL_HANDLE ? built : failed).fetch_add(1);
        } else if (s.legacy_vin && f0 && f0->vertex_input_mask) {
            // Recorded before 0.1.15 without its MTLVertexDescriptor: the game will record it again.
            skipped.fetch_add(1);
        } else {
            const VkRenderPass rp = compat_render_pass(s.sig);
            if (rp != VK_NULL_HANDLE) {
                // A DC line recorded on a driver with static depth clamp builds the plain pipeline elsewhere (a cache
                // hit when the plain line was built too).
                pipe = compile_graphics_pipeline_for_rp(f0, f1, s.raster, s.sig, s.blend, g_shared_pipeline_layout, rp,
                                                        s.vin, false, s.clamp && g_static_depth_clamp);
            }
            (pipe != VK_NULL_HANDLE ? built : failed).fetch_add(1);
        }
        if (pipe != VK_NULL_HANDLE) {
            vkDestroyPipeline(g_vk->device(), pipe, nullptr);  // only the VkPipelineCache entry is wanted
            std::lock_guard lock(done_mtx);
            done_lines.push_back(s.line);
        }
        t_psolib_warmup = false;
        progress("pipelines", n_done.fetch_add(1) + 1, todo.size());
    });
    fns.clear();  // ~CypMTLFunction destroys the shader modules

    // 3) Persist the cache now (the game must not lose it to a crash), then remember what it contains.
    if (!cache_path.empty() && !done_lines.empty()) {
        bool idle = false;
        while (!g_cache_save_busy.compare_exchange_weak(idle, true)) {
            idle = false;
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        const bool saved = g_vk->save_pipeline_cache(cache_path);
        g_pipelines_at_last_save.store(g_pipelines_created.load());
        g_last_cache_save_ns.store(steady_now_ns());
        g_cache_save_busy.store(false, std::memory_order_release);
        if (saved) {
            if (FILE* f = std::fopen(warmed_path.c_str(), "a")) {
                for (const std::string* l : done_lines) std::fprintf(f, "%s\n", l->c_str());
                std::fclose(f);
            }
        }
    }
    res.built = built.load();
    res.failed = failed.load();
    res.skipped = skipped.load();
    res.seconds = elapsed_s();
    CYP_LOGI(kTag, "PSO warm-up done: %u built, %u failed, %u skipped (shader missing) of %u in %.1f s", res.built,
             res.failed, res.skipped, res.pending, res.seconds);
    return res;
}
