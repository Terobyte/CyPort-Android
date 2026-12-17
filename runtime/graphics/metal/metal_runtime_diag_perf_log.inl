// metal_runtime.cpp, part: Vulkan call accounting and the frame pacing log.
// Thunks counting Vulkan calls and driver time, CPU thread statistics, alloc_log, log_frame_pacing.
// Included by metal_runtime.cpp inside its anonymous namespace, at this point of the file: one translation unit,
// so everything above in metal_runtime.cpp and its earlier parts is visible here (docs/runtime-audit.md,
// phase 5: split without changing the compiled code).

// --- Vulkan call accounting (performance diagnostics) ----------------------------------------------------------
// Every vk* entry point below is replaced by a thunk that counts calls (per window, per frame in the log) and, for
// the calls that can block or allocate, the CPU time spent inside the driver. State-setting commands also count
// redundant calls: the same pipeline / viewport / scissor / descriptor set / index buffer as the previous call on the
// same command buffer (tracked per recording thread), i.e. work the runtime could skip.
#define CYP_VK_COUNTED(X)                                                                                         \
    X(vkCmdBeginRenderPass, 0) X(vkCmdEndRenderPass, 0) X(vkCmdExecuteCommands, 0) X(vkCmdBindVertexBuffers, 0)  \
    X(vkCmdBlitImage, 0) X(vkCmdClearColorImage, 0) X(vkCmdClearDepthStencilImage, 0) X(vkCmdCopyBuffer, 0)      \
    X(vkCmdCopyBufferToImage, 0) X(vkCmdCopyImage, 0) X(vkCmdCopyImageToBuffer, 0) X(vkCmdDispatch, 0)           \
    X(vkCmdDispatchIndirect, 0) X(vkCmdDraw, 0) X(vkCmdDrawIndexed, 0) X(vkCmdDrawIndexedIndirect, 0)            \
    X(vkCmdDrawIndirect, 0) X(vkCmdFillBuffer, 0) X(vkCmdPipelineBarrier, 0) X(vkCmdSetBlendConstants, 0)        \
    X(vkCmdSetDepthBias, 0) X(vkCmdSetStencilCompareMask, 0) X(vkCmdSetStencilReference, 0)                      \
    X(vkCmdSetStencilWriteMask, 0) X(vkCmdWriteTimestamp, 0) X(vkCmdResetQueryPool, 0) X(vkQueueSubmit, 1)       \
    X(vkQueuePresentKHR, 1) X(vkAcquireNextImageKHR, 1) X(vkWaitForFences, 1) X(vkGetFenceStatus, 1)             \
    X(vkResetFences, 1) X(vkDeviceWaitIdle, 1) X(vkQueueWaitIdle, 1) X(vkAllocateMemory, 1) X(vkFreeMemory, 1)   \
    X(vkMapMemory, 1) X(vkCreateBuffer, 1) X(vkDestroyBuffer, 1) X(vkCreateImage, 1) X(vkDestroyImage, 1)        \
    X(vkCreateImageView, 1) X(vkDestroyImageView, 1) X(vkCreateFramebuffer, 1) X(vkCreateRenderPass, 1)          \
    X(vkCreateGraphicsPipelines, 1) X(vkCreateComputePipelines, 1) X(vkUpdateDescriptorSets, 1)                  \
    X(vkAllocateDescriptorSets, 1) X(vkAllocateCommandBuffers, 1) X(vkFreeCommandBuffers, 1)                    \
    X(vkBeginCommandBuffer, 1) X(vkEndCommandBuffer, 1) X(vkCreateFence, 1) X(vkDestroyFence, 1)                 \
    X(vkCreateSemaphore, 1) X(vkDestroySemaphore, 1) X(vkGetQueryPoolResults, 1) X(vkCreateSampler, 1)
// Hand-written thunks (redundancy checks); index after the generic ones.
#define CYP_VK_STATEFUL(X) \
    X(vkCmdBindPipeline) X(vkCmdSetViewport) X(vkCmdSetScissor) X(vkCmdBindDescriptorSets) X(vkCmdBindIndexBuffer) X(vkCmdPushConstants)

enum VkCallId : size_t {
#define CYP_VK_ENUM(name, timed) kVc_##name,
    CYP_VK_COUNTED(CYP_VK_ENUM)
#undef CYP_VK_ENUM
#define CYP_VK_ENUM2(name) kVc_##name,
    CYP_VK_STATEFUL(CYP_VK_ENUM2)
#undef CYP_VK_ENUM2
    kVcCount
};
constexpr const char* kVkCallNames[kVcCount] = {
#define CYP_VK_NAME(name, timed) #name,
    CYP_VK_COUNTED(CYP_VK_NAME)
#undef CYP_VK_NAME
#define CYP_VK_NAME2(name) #name,
    CYP_VK_STATEFUL(CYP_VK_NAME2)
#undef CYP_VK_NAME2
};
// Counters are per thread: until 0.1.95 every Vulkan call of every recording thread did an atomic add on one shared
// array (neighbouring counters on the same cache lines), so seven threads recording ~17k calls per frame kept those
// lines bouncing between cores -- the diagnostics slowed down exactly what they measured. Each thread now writes
// its own block (single writer: plain load + store); the log line sums the blocks.
struct VkCallCounters {
    std::array<std::atomic<uint64_t>, kVcCount> n{}, ns{}, redundant{}, max_ns{};
    // vkCmdPushConstants only: calls whose redundancy was checked (thunk_push_constants checks a sample);
    // redundant[kVc_vkCmdPushConstants] counts the redundant ones among these, n[] stays every call.
    std::atomic<uint64_t> pc_sampled{0};
};
std::mutex g_vk_counters_mtx;
std::vector<VkCallCounters*> g_vk_counters;  // one per thread that ever recorded; never freed
bool g_vk_thunks_installed = false;

VkCallCounters& vk_counters() {
    thread_local VkCallCounters* t = nullptr;
    if (!t) {
        t = new VkCallCounters();
        std::lock_guard lock(g_vk_counters_mtx);
        g_vk_counters.push_back(t);
    }
    return *t;
}
inline void bump(std::atomic<uint64_t>& c, uint64_t d = 1) {
    c.store(c.load(std::memory_order_relaxed) + d, std::memory_order_relaxed);
}

template <size_t I, bool Timed, typename R, typename... A>
struct VkThunk {
    static inline R(VKAPI_PTR* orig)(A...) = nullptr;
    struct Timer {
        int64_t t0;
        VkCallCounters* c;
        ~Timer() {
            const uint64_t d = static_cast<uint64_t>(mono_now_ns() - t0);
            bump(c->ns[I], d);
            if (d > c->max_ns[I].load(std::memory_order_relaxed)) c->max_ns[I].store(d, std::memory_order_relaxed);
        }
    };
    static R VKAPI_PTR call(A... a) {
        VkCallCounters& c = vk_counters();
        bump(c.n[I]);
        if constexpr (Timed) {
            Timer t{mono_now_ns(), &c};
            return orig(a...);
        } else {
            return orig(a...);
        }
    }
};
template <size_t I, bool Timed, typename R, typename... A>
void install_vk_thunk(R(VKAPI_PTR*& p)(A...)) {
    if (!p) return;
    VkThunk<I, Timed, R, A...>::orig = p;
    p = &VkThunk<I, Timed, R, A...>::call;
}

// Last state sent to the command buffer this thread recorded into last.
struct VkRecState {
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    VkPipeline pipe[2]{};  // graphics, compute
    VkViewport vp{};
    VkRect2D sc{};
    bool vp_valid = false, sc_valid = false;
    uint64_t ds_hash[2]{};
    VkBuffer ib = VK_NULL_HANDLE;
    VkDeviceSize ib_off = 0;
    VkIndexType ib_type = VK_INDEX_TYPE_MAX_ENUM;
    uint64_t pc_hash = 0;
    bool pc_hash_fresh = false;  // pc_hash is the previous vkCmdPushConstants of this command buffer (sampled)
};
VkRecState& rec_state(VkCommandBuffer cmd) {
    thread_local VkRecState s;
    if (s.cmd != cmd) s = VkRecState{cmd};
    return s;
}
PFN_vkCmdBindPipeline g_orig_bind_pipeline = nullptr;
PFN_vkCmdSetViewport g_orig_set_viewport = nullptr;
PFN_vkCmdSetScissor g_orig_set_scissor = nullptr;
PFN_vkCmdBindDescriptorSets g_orig_bind_ds = nullptr;
PFN_vkCmdBindIndexBuffer g_orig_bind_ib = nullptr;
PFN_vkCmdPushConstants g_orig_push_constants = nullptr;
void count_call(size_t i, bool redundant) {
    VkCallCounters& c = vk_counters();
    bump(c.n[i]);
    if (redundant) bump(c.redundant[i]);
}
// Eight bytes per step (the push-constant block is hashed on every draw; byte-wise FNV took 168 multiplies).
uint64_t fnv_bytes(uint64_t h, const void* p, size_t n) {
    const auto* b = static_cast<const uint8_t*>(p);
    while (n >= 8) {
        uint64_t w;
        std::memcpy(&w, b, 8);
        h = (h ^ w) * 0x9E3779B97F4A7C15ULL;
        h ^= h >> 29;
        b += 8;
        n -= 8;
    }
    for (size_t i = 0; i < n; ++i) h = (h ^ b[i]) * 1099511628211ULL;
    return h;
}
void VKAPI_PTR thunk_bind_pipeline(VkCommandBuffer cmd, VkPipelineBindPoint bp, VkPipeline p) {
    VkRecState& s = rec_state(cmd);
    const int k = bp == VK_PIPELINE_BIND_POINT_COMPUTE ? 1 : 0;
    count_call(kVc_vkCmdBindPipeline, s.pipe[k] == p);
    s.pipe[k] = p;
    g_orig_bind_pipeline(cmd, bp, p);
}
void VKAPI_PTR thunk_set_viewport(VkCommandBuffer cmd, uint32_t first, uint32_t n, const VkViewport* v) {
    VkRecState& s = rec_state(cmd);
    const bool same = first == 0 && n == 1 && s.vp_valid && std::memcmp(&s.vp, v, sizeof(VkViewport)) == 0;
    count_call(kVc_vkCmdSetViewport, same);
    if (first == 0 && n >= 1) {
        s.vp = v[0];
        s.vp_valid = true;
    }
    g_orig_set_viewport(cmd, first, n, v);
}
void VKAPI_PTR thunk_set_scissor(VkCommandBuffer cmd, uint32_t first, uint32_t n, const VkRect2D* r) {
    VkRecState& s = rec_state(cmd);
    const bool same = first == 0 && n == 1 && s.sc_valid && std::memcmp(&s.sc, r, sizeof(VkRect2D)) == 0;
    count_call(kVc_vkCmdSetScissor, same);
    if (first == 0 && n >= 1) {
        s.sc = r[0];
        s.sc_valid = true;
    }
    g_orig_set_scissor(cmd, first, n, r);
}
void VKAPI_PTR thunk_bind_ds(VkCommandBuffer cmd, VkPipelineBindPoint bp, VkPipelineLayout layout, uint32_t first,
                             uint32_t n, const VkDescriptorSet* sets, uint32_t ndyn, const uint32_t* dyn) {
    VkRecState& s = rec_state(cmd);
    const int k = bp == VK_PIPELINE_BIND_POINT_COMPUTE ? 1 : 0;
    uint64_t h = 1469598103934665603ULL;
    h = fnv_bytes(h, &layout, sizeof(layout));
    h = fnv_bytes(h, &first, sizeof(first));
    h = fnv_bytes(h, sets, sizeof(VkDescriptorSet) * n);
    if (ndyn) h = fnv_bytes(h, dyn, sizeof(uint32_t) * ndyn);
    count_call(kVc_vkCmdBindDescriptorSets, s.ds_hash[k] == h);
    s.ds_hash[k] = h;
    g_orig_bind_ds(cmd, bp, layout, first, n, sets, ndyn, dyn);
}
void VKAPI_PTR thunk_bind_ib(VkCommandBuffer cmd, VkBuffer b, VkDeviceSize off, VkIndexType t) {
    VkRecState& s = rec_state(cmd);
    count_call(kVc_vkCmdBindIndexBuffer, s.ib == b && s.ib_off == off && s.ib_type == t);
    s.ib = b;
    s.ib_off = off;
    s.ib_type = t;
    g_orig_bind_ib(cmd, b, off, t);
}
void VKAPI_PTR thunk_push_constants(VkCommandBuffer cmd, VkPipelineLayout layout, VkShaderStageFlags st, uint32_t off,
                                    uint32_t size, const void* data) {
    // Every call is counted; the redundancy check is sampled (hashing the 256-byte block on every draw cost more than
    // the figure is worth). A call is picked with probability 1/16 (per-thread LCG: a fixed stride could follow a
    // repeating draw sequence): its hash is kept and the thread's next call is the one checked against it. A checked
    // call that is the first on its command buffer has nothing to equal, as before. log_vk_call_window scales the
    // redundant share of the checked calls to all calls.
    thread_local uint32_t t_rng = 0;
    thread_local bool t_check = false;  // the previous call of this thread was picked
    VkRecState& s = rec_state(cmd);
    VkCallCounters& c = vk_counters();
    bump(c.n[kVc_vkCmdPushConstants]);
    t_rng = t_rng * 1664525u + 1013904223u;
    const bool pick = (t_rng >> 28) == 0;
    const bool compare = t_check && s.pc_hash_fresh;
    if (compare || pick) {
        uint64_t h = fnv_bytes(1469598103934665603ULL, &layout, sizeof(layout));
        h = fnv_bytes(h, &st, sizeof(st));
        h = fnv_bytes(h, &off, sizeof(off));
        h = fnv_bytes(h, data, size);
        if (compare && s.pc_hash == h) bump(c.redundant[kVc_vkCmdPushConstants]);
        s.pc_hash = h;
    }
    if (t_check) bump(c.pc_sampled);
    s.pc_hash_fresh = pick;
    t_check = pick;
    g_orig_push_constants(cmd, layout, st, off, size, data);
}

// Once, after the device exists (performance diagnostics only). The pointers are swapped while no other thread
// records yet; a racing call would still reach the driver through either pointer.
void install_vk_call_accounting() {
    if (g_vk_thunks_installed) return;
    g_vk_thunks_installed = true;
#define CYP_VK_INSTALL(name, timed) install_vk_thunk<kVc_##name, (timed) != 0>(name);
    CYP_VK_COUNTED(CYP_VK_INSTALL)
#undef CYP_VK_INSTALL
    if (vkCmdBindPipeline) { g_orig_bind_pipeline = vkCmdBindPipeline; vkCmdBindPipeline = &thunk_bind_pipeline; }
    if (vkCmdSetViewport) { g_orig_set_viewport = vkCmdSetViewport; vkCmdSetViewport = &thunk_set_viewport; }
    if (vkCmdSetScissor) { g_orig_set_scissor = vkCmdSetScissor; vkCmdSetScissor = &thunk_set_scissor; }
    if (vkCmdBindDescriptorSets) { g_orig_bind_ds = vkCmdBindDescriptorSets; vkCmdBindDescriptorSets = &thunk_bind_ds; }
    if (vkCmdBindIndexBuffer) { g_orig_bind_ib = vkCmdBindIndexBuffer; vkCmdBindIndexBuffer = &thunk_bind_ib; }
    if (vkCmdPushConstants) { g_orig_push_constants = vkCmdPushConstants; vkCmdPushConstants = &thunk_push_constants; }
    CYP_LOGI(kTag, "Vulkan call accounting installed (%zu entry points): per-frame counts in the \"Vulkan calls\" lines",
             static_cast<size_t>(kVcCount));
}

// Per-frame Vulkan call counts of the window: commands sorted by count (with the redundant share), then the calls
// that cost the most CPU time inside the driver.
void log_vk_call_window(double secs, uint64_t frames) {
    if (!g_vk_thunks_installed) return;
    static std::array<uint64_t, kVcCount> s_prev_n{}, s_prev_ns{}, s_prev_red{};
    struct Row {
        size_t i;
        uint64_t n, ns, red, max_ns;
    };
    std::vector<Row> rows;
    uint64_t total = 0;
    std::vector<VkCallCounters*> blocks;
    {
        std::lock_guard lock(g_vk_counters_mtx);
        blocks = g_vk_counters;
    }
    for (size_t i = 0; i < kVcCount; ++i) {
        uint64_t n = 0, ns = 0, red = 0, mx = 0;
        for (VkCallCounters* c : blocks) {
            n += c->n[i].load(std::memory_order_relaxed);
            ns += c->ns[i].load(std::memory_order_relaxed);
            red += c->redundant[i].load(std::memory_order_relaxed);
            // The owner may store a new maximum between the read and the reset: that one sample is lost.
            mx = std::max(mx, c->max_ns[i].exchange(0, std::memory_order_relaxed));
        }
        Row r{i, n - s_prev_n[i], ns - s_prev_ns[i], red - s_prev_red[i], mx};
        s_prev_n[i] = n;
        s_prev_ns[i] = ns;
        s_prev_red[i] = red;
        if (i == kVc_vkCmdPushConstants) {
            // Redundancy is checked on a sample of these calls (thunk_push_constants): the redundant share of the
            // checked ones, applied to all calls of the window.
            static uint64_t s_prev_sampled = 0;
            uint64_t sampled = 0;
            for (VkCallCounters* c : blocks) sampled += c->pc_sampled.load(std::memory_order_relaxed);
            const uint64_t ds = sampled - s_prev_sampled;
            s_prev_sampled = sampled;
            r.red = ds ? static_cast<uint64_t>(static_cast<double>(r.n) * static_cast<double>(std::min(r.red, ds)) /
                                               static_cast<double>(ds) + 0.5)
                       : 0;
        }
        total += r.n;
        if (r.n) rows.push_back(r);
    }
    const double f = static_cast<double>(std::max<uint64_t>(1, frames));
    std::sort(rows.begin(), rows.end(), [](const Row& a, const Row& b) { return a.n > b.n; });
    std::string line;
    char buf[160];
    for (const Row& r : rows) {
        if (r.red) {
            std::snprintf(buf, sizeof(buf), " %s=%.1f(redundant %.0f%%)", kVkCallNames[r.i] + 2,
                          static_cast<double>(r.n) / f, 100.0 * static_cast<double>(r.red) / static_cast<double>(r.n));
        } else {
            std::snprintf(buf, sizeof(buf), " %s=%.1f", kVkCallNames[r.i] + 2, static_cast<double>(r.n) / f);
        }
        line += buf;
    }
    CYP_LOGI(kTag, "Vulkan calls %.1fs per frame (%.0f total):%s", secs, static_cast<double>(total) / f, line.c_str());
    std::sort(rows.begin(), rows.end(), [](const Row& a, const Row& b) { return a.ns > b.ns; });
    line.clear();
    for (size_t k = 0; k < rows.size() && k < 12 && rows[k].ns; ++k) {
        const Row& r = rows[k];
        std::snprintf(buf, sizeof(buf), " %s=%.2f ms/frame (%.1f/frame, avg %.0f us, max %.1f ms)",
                      kVkCallNames[r.i] + 2, static_cast<double>(r.ns) * 1e-6 / f, static_cast<double>(r.n) / f,
                      static_cast<double>(r.ns) * 1e-3 / static_cast<double>(r.n), static_cast<double>(r.max_ns) * 1e-6);
        line += buf;
    }
    if (!line.empty()) CYP_LOGI(kTag, "Vulkan CPU time in driver %.1fs:%s", secs, line.c_str());
}

// Per-thread CPU use of the process over the window (/proc/self/task/*/stat utime+stime), the busiest threads with
// their names, and the global recording lock (g_vk_cmd_mtx): who holds it, who waits on it.
void log_cpu_threads_window(double secs, uint64_t frames) {
    struct ThreadCpu {
        uint64_t ticks = 0;
        std::string name;
    };
    static std::unordered_map<int, uint64_t> s_prev;
    static const long hz = sysconf(_SC_CLK_TCK) > 0 ? sysconf(_SC_CLK_TCK) : 100;
    std::vector<std::pair<int, ThreadCpu>> cur;
    std::unordered_map<int, uint64_t> next;
    std::error_code ec;
    for (const auto& de : std::filesystem::directory_iterator("/proc/self/task", ec)) {
        const std::string tid_s = de.path().filename().string();
        const int tid = std::atoi(tid_s.c_str());
        if (tid <= 0) continue;
        FILE* fp = std::fopen((de.path() / "stat").c_str(), "r");
        if (!fp) continue;
        char sb[1024];
        const size_t n = std::fread(sb, 1, sizeof(sb) - 1, fp);
        std::fclose(fp);
        sb[n] = 0;
        const char* lp = std::strchr(sb, '(');
        const char* rp = std::strrchr(sb, ')');
        if (!lp || !rp || rp < lp) continue;
        ThreadCpu tc;
        tc.name.assign(lp + 1, rp);
        // Fields after ")": state(3) ppid pgrp session tty tpgid flags minflt cminflt majflt cmajflt utime(14) stime(15)
        unsigned long long ut = 0, st = 0;
        if (std::sscanf(rp + 2, "%*c %*d %*d %*d %*d %*d %*u %*u %*u %*u %*u %llu %llu", &ut, &st) != 2) continue;
        const uint64_t t = ut + st;
        next[tid] = t;
        auto it = s_prev.find(tid);
        tc.ticks = it != s_prev.end() ? t - std::min(t, it->second) : t;
        cur.emplace_back(tid, std::move(tc));
    }
    s_prev.swap(next);
    uint64_t total = 0;
    for (const auto& c : cur) total += c.second.ticks;
    std::sort(cur.begin(), cur.end(), [](const auto& a, const auto& b) { return a.second.ticks > b.second.ticks; });
    const double tick_pct = 100.0 / (static_cast<double>(hz) * secs);  // % of one core per tick
    std::string line;
    char buf[128];
    for (size_t i = 0; i < cur.size() && i < 10; ++i) {
        if (!cur[i].second.ticks) break;
        std::snprintf(buf, sizeof(buf), " %s(%d)=%.0f%%", cur[i].second.name.c_str(), cur[i].first,
                      static_cast<double>(cur[i].second.ticks) * tick_pct);
        line += buf;
    }
    CYP_LOGI(kTag, "CPU threads %.1fs: process %.2f cores over %zu threads | busiest (%% of one core):%s", secs,
             static_cast<double>(total) * tick_pct / 100.0, cur.size(), line.c_str());

    // g_vk_cmd_mtx: exclusive mode -- share of wall time held (1.00 = a single-threaded bottleneck) and waits; shared
    // (recording) mode -- acquisitions, recording time summed over threads, and waits (behind an exclusive holder).
    // Counters per thread slot (ThreadStatSlot), summed here; slot kThreadStatSlots is the shared overflow slot.
    struct LRow {
        int tid;
        uint64_t acq[kLockModes], cont[kLockModes], wait[kLockModes], hold[kLockModes];
        uint64_t site[kExSiteCount];
    };
    static std::array<LRow, kThreadStatSlots + 1> s_lprev{};
    const int nslots = thread_stat_slots_used();
    LRow tot{};
    std::vector<LRow> lrows;
    for (int i = 0; i <= kThreadStatSlots; ++i) {
        if (i < kThreadStatSlots && i >= nslots) continue;
        const ThreadStatSlot& ts = i < kThreadStatSlots ? g_thread_stats[static_cast<size_t>(i)] : g_thread_stat_overflow;
        LRow& prev = s_lprev[static_cast<size_t>(i)];
        LRow d{};
        d.tid = ts.tid.load(std::memory_order_relaxed);
        for (uint32_t m = 0; m < kLockModes; ++m) {
            const uint64_t a = ts.acq[m].load(std::memory_order_relaxed), c = ts.contended[m].load(std::memory_order_relaxed);
            const uint64_t w = ts.wait_ns[m].load(std::memory_order_relaxed), h = ts.hold_ns[m].load(std::memory_order_relaxed);
            d.acq[m] = a - prev.acq[m];
            d.cont[m] = c - prev.cont[m];
            d.wait[m] = w - prev.wait[m];
            d.hold[m] = h - prev.hold[m];
            prev.acq[m] = a;
            prev.cont[m] = c;
            prev.wait[m] = w;
            prev.hold[m] = h;
            tot.acq[m] += d.acq[m];
            tot.cont[m] += d.cont[m];
            tot.wait[m] += d.wait[m];
            tot.hold[m] += d.hold[m];
        }
        for (uint32_t s = 0; s < kExSiteCount; ++s) {
            const uint64_t v = ts.ex_site[s].load(std::memory_order_relaxed);
            d.site[s] = v - prev.site[s];
            prev.site[s] = v;
            tot.site[s] += d.site[s];
        }
        if (d.acq[kModeExclusive] + d.acq[kModeShared]) lrows.push_back(d);
    }
    const double wall_ns = secs * 1e9;
    const double f = static_cast<double>(std::max<uint64_t>(1, frames));
    std::unordered_map<int, std::string> names;
    for (const auto& c : cur) names[c.first] = c.second.name;
    auto both = [](const uint64_t (&v)[kLockModes]) { return v[kModeExclusive] + v[kModeShared]; };
    std::sort(lrows.begin(), lrows.end(),
              [&](const LRow& a, const LRow& b) { return both(a.hold) + both(a.wait) > both(b.hold) + both(b.wait); });
    line.clear();
    for (size_t i = 0; i < lrows.size() && i < 8; ++i) {
        const LRow& r = lrows[i];
        auto it = names.find(r.tid);
        std::snprintf(buf, sizeof(buf), " %s(%d): held %.1f ms/frame, waited %.1f ms/frame (%llu waits)",
                      r.tid == 0 ? "other threads" : it != names.end() ? it->second.c_str() : "?", r.tid,
                      static_cast<double>(both(r.hold)) * 1e-6 / f, static_cast<double>(both(r.wait)) * 1e-6 / f,
                      static_cast<unsigned long long>(both(r.cont)));
        line += buf;
    }
    // Exclusive acquisitions by site, busiest first (ExSite).
    std::array<uint32_t, kExSiteCount> order{};
    for (uint32_t s = 0; s < kExSiteCount; ++s) order[s] = s;
    std::sort(order.begin(), order.end(), [&](uint32_t a, uint32_t b) { return tot.site[a] > tot.site[b]; });
    std::string sites;
    for (size_t i = 0; i < order.size() && i < 6 && tot.site[order[i]] != 0; ++i) {
        std::snprintf(buf, sizeof(buf), "%s %s %.1f", sites.empty() ? "" : ",", kExSiteNames[order[i]],
                      static_cast<double>(tot.site[order[i]]) / f);
        sites += buf;
    }
    // Commits by path and the submission-order lock (g_submit_mtx; waits counted on the contended path only).
    static uint64_t s_commit_sh = 0, s_commit_ex = 0, s_subw = 0, s_subw_ns = 0;
    const uint64_t commit_sh = hot_sum(kHotCommitShared), commit_ex = hot_sum(kHotCommitExclusive);
    const uint64_t subw = hot_sum(kHotSubmitWaits), subw_ns = hot_sum(kHotSubmitWaitNs);
    char commits[192];
    std::snprintf(commits, sizeof(commits),
                  "commits %.1f/frame in recording mode, %.1f/frame exclusive; submit-order lock waited %llu x "
                  "(%.2f ms/frame total)",
                  static_cast<double>(commit_sh - s_commit_sh) / f, static_cast<double>(commit_ex - s_commit_ex) / f,
                  static_cast<unsigned long long>(subw - s_subw), static_cast<double>(subw_ns - s_subw_ns) * 1e-6 / f);
    s_commit_sh = commit_sh;
    s_commit_ex = commit_ex;
    s_subw = subw;
    s_subw_ns = subw_ns;
    CYP_LOGI(kTag, "Recording lock %.1fs (%s mode, %s): exclusive %.0f locks/frame, held %.0f%% of wall time (%.1f "
             "ms/frame), contended %llu x (waited %.1f ms/frame total); recording (shared) %.0f locks/frame, %.1f "
             "ms/frame recorded over all threads, waited %llu x (%.1f ms/frame total); %s; %llu command pools "
             "created | exclusive by site (locks/frame):%s | per thread (both modes):%s",
             secs, legacy_recording_lock() ? "legacy" : "shared commits",
             g_vk_cmd_mtx.legacy_rwlock() ? "rwlock" : "per-thread readers",
             static_cast<double>(tot.acq[kModeExclusive]) / f,
             100.0 * static_cast<double>(tot.hold[kModeExclusive]) / wall_ns,
             static_cast<double>(tot.hold[kModeExclusive]) * 1e-6 / f,
             static_cast<unsigned long long>(tot.cont[kModeExclusive]),
             static_cast<double>(tot.wait[kModeExclusive]) * 1e-6 / f, static_cast<double>(tot.acq[kModeShared]) / f,
             static_cast<double>(tot.hold[kModeShared]) * 1e-6 / f, static_cast<unsigned long long>(tot.cont[kModeShared]),
             static_cast<double>(tot.wait[kModeShared]) * 1e-6 / f, commits,
             static_cast<unsigned long long>(g_stat_cmd_pools_created.load(std::memory_order_relaxed)),
             sites.empty() ? " none" : sites.c_str(), line.c_str());

    // Frames-in-flight waits of the game (dispatch_semaphore_wait that blocked) and render pass shape.
    static uint64_t s_sw = 0, s_sns = 0;
    uint64_t sw = 0, sns = 0;
    darwin_dispatch_semaphore_stats(&sw, &sns);
    static uint64_t s_rp[7]{};
    const uint64_t rp[7] = {g_stat_rp_begun.load(std::memory_order_relaxed), g_stat_rp_atts.load(std::memory_order_relaxed),
                            g_stat_rp_att_load.load(std::memory_order_relaxed),
                            g_stat_rp_att_clear.load(std::memory_order_relaxed),
                            g_stat_rp_att_store.load(std::memory_order_relaxed),
                            g_stat_rp_b2b_same.load(std::memory_order_relaxed),
                            g_stat_rp_b2b_mergeable.load(std::memory_order_relaxed)};
    double d[7];
    for (int i = 0; i < 7; ++i) {
        d[i] = static_cast<double>(rp[i] - s_rp[i]) / f;
        s_rp[i] = rp[i];
    }
    CYP_LOGI(kTag, "Waits/passes %.1fs: dispatch_semaphore blocked %llu x %.1f ms/frame | render passes/frame %.1f: "
             "attachments %.1f (load %.1f, clear %.1f, store %.1f), back-to-back on the same attachments %.1f "
             "(mergeable, no clear: %.1f)",
             secs, static_cast<unsigned long long>(sw - s_sw), static_cast<double>(sns - s_sns) * 1e-6 / f, d[0], d[1],
             d[2], d[3], d[4], d[5], d[6]);
    s_sw = sw;
    s_sns = sns;

    // Runtime pipeline barriers by reason (the "Vulkan calls" line counts all CmdPipelineBarrier calls).
    static std::array<uint64_t, kBarSiteCount> s_bar{};
    static uint64_t s_skip = 0;
    double bar_total = 0.0;
    line.clear();
    for (size_t i = 0; i < kBarSiteCount; ++i) {
        const uint64_t v = hot_sum(kHotBarrier0 + static_cast<uint32_t>(i));
        const double per = static_cast<double>(v - s_bar[i]) / f;
        s_bar[i] = v;
        bar_total += per;
        std::snprintf(buf, sizeof(buf), "%s %s=%.1f", i ? "," : "", kBarrierSiteNames[i], per);
        line += buf;
    }
    const uint64_t skip = hot_sum(kHotXferBarriersSkipped);
    // Not vkCmdPipelineBarrier calls, but the same thing to the driver: the two external subpass dependencies of every
    // game render pass (begin_render_pass deps[0] / deps[1]). Turnip applies them as a barrier at vkCmdBeginRenderPass
    // and at vkCmdEndRenderPass (tu_subpass_barrier), and with their access masks that is a clean + invalidate of
    // every cache and a wait for idle. Barriers with no command between them share one flush (tu_emit_cache_flush).
    CYP_LOGI(kTag, "Barriers %.1fs per frame: %.1f counted:%s | blit copies without a barrier (disjoint ranges) %.1f | "
             "plus render pass begin + end dependencies %.1f (not in the count)",
             secs, bar_total, line.c_str(), static_cast<double>(skip - s_skip) / f, 2.0 * d[0]);
    if (sync_test::g_sites.load(std::memory_order_relaxed) != 0 || sync_test::g_serial.load(std::memory_order_relaxed)) {
        static uint64_t s_full = 0;
        const uint64_t full = sync_test::g_full_barriers.load(std::memory_order_relaxed);
        CYP_LOGI(kTag, "SYNC TEST %.1fs per frame: %.1f extra full barriers%s", secs,
                 static_cast<double>(full - s_full) / f,
                 sync_test::g_serial.load(std::memory_order_relaxed) ? ", recording serialized" : "");
        s_full = full;
    }
    if (g_rp_narrow) {
        static uint64_t s_n = 0, s_kc = 0, s_kw = 0;
        const uint64_t n = g_rpn_narrowed.load(std::memory_order_relaxed);
        const uint64_t kc = g_rpn_kept_cmds.load(std::memory_order_relaxed);
        const uint64_t kw = g_rpn_kept_writes.load(std::memory_order_relaxed);
        CYP_LOGI(kTag, "RP narrow deps %.1fs (cyport_rp_narrow_deps): %llu pass boundaries narrowed (%.1f/frame), kept "
                 "full: %llu with memory-writing commands in between, %llu after a pass that may write memory | run "
                 "total: %llu narrowed, %llu + %llu kept", secs, static_cast<unsigned long long>(n - s_n),
                 static_cast<double>(n - s_n) / f, static_cast<unsigned long long>(kc - s_kc),
                 static_cast<unsigned long long>(kw - s_kw), static_cast<unsigned long long>(n),
                 static_cast<unsigned long long>(kc), static_cast<unsigned long long>(kw));
        s_n = n;
        s_kc = kc;
        s_kw = kw;
    }
    {
        static uint64_t s_clamp = 0;
        const uint64_t clamp = hot_sum(kHotDepthClampStates);
        const bool allowed = g_depth_clamp_allowed.load(std::memory_order_relaxed);
        CYP_LOGI(kTag, "Depth clamp %.1fs per frame: %.1f raster states ask for setDepthClipMode:Clamp (%s; static "
                 "clamp pipeline variants built so far: %llu)", secs, static_cast<double>(clamp - s_clamp) / f,
                 !allowed                     ? "ignored by cyport_no_depth_clamp: clipped"
                 : g_dyn_ds.depth_clamp_enable ? "applied"
                 : g_static_depth_clamp        ? "applied through pipeline variants (no dynamic depth clamp)"
                                               : "driver has no depth clamp: clipped",
                 static_cast<unsigned long long>(g_clamp_variants_built.load(std::memory_order_relaxed)));
        s_clamp = clamp;
    }
    {
        // Mesa issue 17166 workaround (init_indexed_draw_split): only while it is on.
        static uint64_t s_sd = 0, s_sc = 0, s_sb = 0, s_sk = 0, s_si = 0;
        const uint64_t sd = hot_sum(kHotSplitDraws), sc = hot_sum(kHotSplitChunks), sb = hot_sum(kHotSplitBarriers);
        const uint64_t sk = hot_sum(kHotSplitKept), si = hot_sum(kHotSplitInstanced);
        if (g_split_threshold != 0) {
            CYP_LOGI(kTag, "Indexed draw split %.1fs: %llu draws above %u indices split into %llu chunks, %llu barriers "
                     "between chunks, %llu of them instanced | left whole: %llu | total since start: %llu split, %llu "
                     "whole", secs, static_cast<unsigned long long>(sd - s_sd), g_split_threshold,
                     static_cast<unsigned long long>(sc - s_sc), static_cast<unsigned long long>(sb - s_sb),
                     static_cast<unsigned long long>(si - s_si), static_cast<unsigned long long>(sk - s_sk),
                     static_cast<unsigned long long>(sd), static_cast<unsigned long long>(sk));
        }
        s_sd = sd;
        s_sc = sc;
        s_sb = sb;
        s_sk = sk;
        s_si = si;
    }
    {
        static uint64_t s_w = 0, s_we = 0, s_pw = 0, s_ps = 0;
        const uint64_t w = ev_order::g_waits.load(std::memory_order_relaxed);
        const uint64_t we = ev_order::g_waits_early.load(std::memory_order_relaxed);
        const uint64_t pw = ev_order::g_plain_waits.load(std::memory_order_relaxed);
        const uint64_t ps = ev_order::g_plain_signals.load(std::memory_order_relaxed);
        static uint64_t s_cl = 0;
        const uint64_t cl = ev_order::g_cpu_late.load(std::memory_order_relaxed);
        CYP_LOGI(kTag, "Event order %.1fs: %llu shared-event waits committed, %llu of them before their signal, %llu "
                 "set later by the CPU | plain MTLEvent (ignored): %llu waits, %llu signals", secs,
                 static_cast<unsigned long long>(w - s_w), static_cast<unsigned long long>(we - s_we),
                 static_cast<unsigned long long>(cl - s_cl), static_cast<unsigned long long>(pw - s_pw),
                 static_cast<unsigned long long>(ps - s_ps));
        s_cl = cl;
        s_w = w;
        s_we = we;
        s_pw = pw;
        s_ps = ps;
    }
    // Up to 0.1.127 every binding was its own call (see bind_vertex_buffers_locked).
    static uint64_t s_vbc = 0, s_vbb = 0;
    const uint64_t vbc = hot_sum(kHotVbCalls);
    const uint64_t vbb = hot_sum(kHotVbBindings);
    CYP_LOGI(kTag, "Vertex buffers %.1fs per frame: %.1f bind calls carrying %.1f changed bindings", secs,
             static_cast<double>(vbc - s_vbc) / f, static_cast<double>(vbb - s_vbb) / f);
    s_vbc = vbc;
    s_vbb = vbb;
    CYP_LOGI(kTag, "Fetch bounds (run totals): vertex offsets past buffer %llu (bound zeros), index offsets past buffer "
             "%llu (draw skipped), indices running past buffer %llu, draw fence markers %llu",
             static_cast<unsigned long long>(g_oob_vb.load(std::memory_order_relaxed)),
             static_cast<unsigned long long>(g_oob_ib.load(std::memory_order_relaxed)),
             static_cast<unsigned long long>(g_oob_ib_len.load(std::memory_order_relaxed)),
             static_cast<unsigned long long>(g_draw_fence_count.load(std::memory_order_relaxed)));
    // UBO cbuffers (set kUboSet as push descriptors): pushes made, bindings they carried, and pushes a render encoder
    // skipped because set kUboSet already held the same buffers in that command buffer.
    {
        static uint64_t s_up = 0, s_ub = 0, s_us = 0;
        const uint64_t up = hot_sum(kHotUboPushes), ub = hot_sum(kHotUboBindings), us = hot_sum(kHotUboSkipped);
        if (up != s_up || us != s_us) {
            CYP_LOGI(kTag, "UBO push descriptors %.1fs per frame: %.1f pushes carrying %.1f bindings, %.1f skipped (same "
                     "buffers)", secs, static_cast<double>(up - s_up) / f, static_cast<double>(ub - s_ub) / f,
                     static_cast<double>(us - s_us) / f);
        }
        s_up = up;
        s_ub = ub;
        s_us = us;
    }
    s_skip = skip;
    // "image layout" by source, and how many uploads continued on the image of the previous upload of their command
    // buffer (their transition pairs could be shared).
    static uint64_t s_lay[kLaySiteCount]{}, s_up = 0, s_up_same = 0;
    double lay[kLaySiteCount];
    for (size_t i = 0; i < kLaySiteCount; ++i) {
        const uint64_t v = g_stat_layout_site[i].load(std::memory_order_relaxed);
        lay[i] = static_cast<double>(v - s_lay[i]) / f;
        s_lay[i] = v;
    }
    const uint64_t up = g_stat_uploads.load(std::memory_order_relaxed);
    const uint64_t up_same = g_stat_uploads_same_image.load(std::memory_order_relaxed);
    CYP_LOGI(kTag, "Image layout barriers %.1fs per frame: buffer->texture uploads %.1f, readbacks %.1f, texture copies "
             "%.1f, mipmap runs %.1f | uploads %.1f/frame, %.1f of them onto the previous upload's image",
             secs, lay[kLaySiteUpload], lay[kLaySiteReadback], lay[kLaySiteTexCopy], lay[kLaySiteMipmap],
             static_cast<double>(up - s_up) / f, static_cast<double>(up_same - s_up_same) / f);
    s_up = up;
    s_up_same = up_same;
    // Texture -> texture copies over the period (counts, not per frame: the rare kinds are the interesting ones).
    static uint64_t s_tc[kTcCount]{};
    unsigned long long tc[kTcCount];
    for (size_t i = 0; i < kTcCount; ++i) {
        const uint64_t v = g_stat_tex_copy[i].load(std::memory_order_relaxed);
        tc[i] = static_cast<unsigned long long>(v - s_tc[i]);
        s_tc[i] = v;
    }
    CYP_LOGI(kTag, "Texture copies %.1fs: region %llu, surfaces %llu, whole %llu (%llu pairing level n with level n+k) | "
             "levels %llu | with views %llu | size mismatch %llu, blits %llu, skipped %llu | uploads into views %llu",
             secs, tc[kTcRegion], tc[kTcSurfaces], tc[kTcWhole], tc[kTcShifted], tc[kTcLevels], tc[kTcViews],
             tc[kTcSizeMismatch], tc[kTcBlit], tc[kTcSkipped], tc[kTcUploadViews]);

    // Copies of a StageArgs table written to the args ring: one per stage of a draw, or per dispatch, whose table
    // slots changed since the last one (stage_args_slot_in_table). Compare with draws/frame of "Frame pacing".
    static uint64_t s_sa = 0, s_disp = 0;
    const uint64_t sa = hot_sum(kHotStageArgsUploads);
    const uint64_t disp = hot_sum(kHotDispatches);
    const double sa_pf = static_cast<double>(sa - s_sa) / f;
    CYP_LOGI(kTag, "StageArgs tables %.1fs per frame: %.1f uploaded (%.0f KiB of the args ring) | dispatches %.1f",
             secs, sa_pf, sa_pf * static_cast<double>((sizeof(StageArgs) + 63) & ~size_t{63}) / 1024.0,
             static_cast<double>(disp - s_disp) / f);
    s_sa = sa;
    s_disp = disp;
    {
        // Args ring self-check (2026-12-05): run totals; races must stay 0.
        size_t chunks = 0;
        {
            std::lock_guard lock(g_bindless_mtx);
            chunks = g_args_chunks.size();
        }
        CYP_LOGI(kTag, "Args ring check (run): %llu chunk reuses checked, %llu RACES (reused before the GPU finished "
                 "a command buffer that wrote into it), %llu copies without a chunk reference | %zu chunks | reuse "
                 "delay %llu presents",
                 static_cast<unsigned long long>(g_args_reuses.load(std::memory_order_relaxed)),
                 static_cast<unsigned long long>(g_args_reuse_races.load(std::memory_order_relaxed)),
                 static_cast<unsigned long long>(g_args_unref_copies.load(std::memory_order_relaxed)), chunks,
                 static_cast<unsigned long long>(g_args_delay_frames.load(std::memory_order_relaxed)));
    }

    // Per-draw / per-dispatch CPU cost of recording (docs/runtime-audit.md R3-R6, R10; legacy_record_paths restores
    // the old paths). Shared recording locks per frame are in the "Recording lock" line.
    {
        enum { kRpDyn, kRpPipe, kRpArgsLocks, kRpArgsBlocks, kRpPoolResets, kRpCbAllocs, kRpCbReused, kRpSemNew,
               kRpSemReused, kRpFencePolls, kRpDraws, kRpPools, kRpCount };
        static uint64_t s_rpv[kRpCount]{};
        const uint64_t v[kRpCount] = {hot_sum(kHotDynCalls),      hot_sum(kHotPipeBinds),
                                      hot_sum(kHotArgsLocks),     hot_sum(kHotArgsBlocks),
                                      hot_sum(kHotCmdPoolResets), hot_sum(kHotCmdBufAllocs),
                                      hot_sum(kHotCmdBufReused),  hot_sum(kHotSemCreated),
                                      hot_sum(kHotSemReused),     hot_sum(kHotFencePolls),
                                      g_total_draw_count.load(std::memory_order_relaxed),
                                      g_stat_cmd_pools_created.load(std::memory_order_relaxed)};
        double pf[kRpCount];
        for (int i = 0; i < kRpCount; ++i) {
            pf[i] = static_cast<double>(v[i] - s_rpv[i]) / f;
            s_rpv[i] = v[i];
        }
        CYP_LOGI(kTag, "Record paths %.1fs (%s) per frame: dynamic state %.0f (%.2f per draw), pipeline binds %.0f | "
                 "args ring locks %.1f, blocks %.1f | command pools created %.2f, reset %.1f; command buffers "
                 "allocated %.2f, reused %.1f | semaphores created %.2f, reused %.2f | fence polls %.1f",
                 secs, legacy_record_paths() ? "legacy" : "new", pf[kRpDyn],
                 pf[kRpDraws] > 0.0 ? pf[kRpDyn] / pf[kRpDraws] : 0.0, pf[kRpPipe], pf[kRpArgsLocks],
                 pf[kRpArgsBlocks], pf[kRpPools], pf[kRpPoolResets], pf[kRpCbAllocs], pf[kRpCbReused], pf[kRpSemNew],
                 pf[kRpSemReused], pf[kRpFencePolls]);
    }
}

#include "metal_runtime_diag_frame_pacing.inl"
