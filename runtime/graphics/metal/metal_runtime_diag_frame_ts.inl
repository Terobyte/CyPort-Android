// Part of metal_runtime.cpp: GPU frame-end timestamps (CYP_FRAME_TS, marker cyport_frame_ts).
// Included there, inside namespace cyport::gfx::metal and its anonymous namespace, before submit_completion.
//
// Question (P24): is a long frame (50-100 ms between presents) a frame the GPU took that long on, or one it got late?
// The runtime's "GPU busy" is measured with the completion thread's CPU clock and the frame ring compares CPU-side
// presents; neither tells. Here every presenting command buffer ends with one BOTTOM_OF_PIPE timestamp, written after
// the present's swapchain work. The interval between two of them is the GPU-side frame interval (work plus any gap in
// which the GPU waited for the next command buffer). One query per frame: no measurable cost.
//   GPU interval long as well -> the GPU finished late (heavy frame, or work handed over late: see "GPU gaps").
//   GPU interval ~ normal while the present interval is long -> the delay is after the GPU (pacer, present, game).
namespace frame_ts {
constexpr uint32_t kSlots = 64;  // presenting command buffers in flight never come near this
std::mutex g_mtx;
VkQueryPool g_pool = VK_NULL_HANDLE;
double g_period_ns = 0.0;
uint64_t g_mask = 0;
bool g_tried = false;
uint32_t g_next = 0;  // written under the exclusive commit section
uint64_t g_prev_ts = 0;
std::vector<int64_t> g_iv;  // GPU frame intervals of the window, ns

bool enabled() {
    static const bool on = [] {
        const char* e = std::getenv("CYP_FRAME_TS");
        return e && *e && *e != '0';
    }();
    return on;
}

bool init_locked() {
    if (g_tried) return g_pool != VK_NULL_HANDLE;
    g_tried = true;
    VkPhysicalDeviceProperties props{};
    vkGetPhysicalDeviceProperties(g_vk->physical_device(), &props);
    uint32_t nq = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(g_vk->physical_device(), &nq, nullptr);
    std::vector<VkQueueFamilyProperties> qf(nq);
    vkGetPhysicalDeviceQueueFamilyProperties(g_vk->physical_device(), &nq, qf.data());
    const uint32_t fam = g_vk->graphics_queue_family();
    const uint32_t bits = fam < nq ? qf[fam].timestampValidBits : 0;
    if (bits == 0 || props.limits.timestampPeriod <= 0.0f) {
        CYP_LOGW(kTag, "Frame timestamps (cyport_frame_ts): unsupported on the graphics queue");
        return false;
    }
    VkQueryPoolCreateInfo qci{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
    qci.queryType = VK_QUERY_TYPE_TIMESTAMP;
    qci.queryCount = kSlots;
    if (vkCreateQueryPool(g_vk->device(), &qci, nullptr, &g_pool) != VK_SUCCESS) {
        g_pool = VK_NULL_HANDLE;
        CYP_LOGW(kTag, "Frame timestamps (cyport_frame_ts): vkCreateQueryPool failed");
        return false;
    }
    g_period_ns = props.limits.timestampPeriod;
    g_mask = bits >= 64 ? ~0ULL : ((1ULL << bits) - 1);
    CYP_LOGI(kTag, "Frame timestamps (cyport_frame_ts) on: one per presenting command buffer, period %.3f ns, %u bits",
             g_period_ns, bits);
    return true;
}

// End of a presenting command buffer, after its swapchain work, before vkEndCommandBuffer (exclusive commit).
void write_locked(CypMTLCommandBuffer* cb) {
    if (!enabled() || !g_vk || !cb || cb->cmd == VK_NULL_HANDLE || !cb->pending_present) return;
    std::lock_guard lock(g_mtx);
    if (!init_locked()) return;
    const uint32_t slot = g_next++ % kSlots;
    vkCmdResetQueryPool(cb->cmd, g_pool, slot, 1);
    vkCmdWriteTimestamp(cb->cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, g_pool, slot);
    cb->frame_ts_slot1 = slot + 1;
}

// Completion thread, after the command buffer's fence signalled.
void collect(CypMTLCommandBuffer* cb) {
    if (!cb || cb->frame_ts_slot1 == 0 || g_pool == VK_NULL_HANDLE || !g_vk) return;
    const uint32_t slot = cb->frame_ts_slot1 - 1;
    cb->frame_ts_slot1 = 0;
    uint64_t raw[2] = {0, 0};
    if (vkGetQueryPoolResults(g_vk->device(), g_pool, slot, 1, sizeof(raw), raw, sizeof(raw),
                              VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT) != VK_SUCCESS ||
        raw[1] == 0) {
        return;
    }
    const uint64_t ts = raw[0] & g_mask;
    std::lock_guard lock(g_mtx);
    if (g_prev_ts != 0 && ts > g_prev_ts) {
        const int64_t iv = static_cast<int64_t>(static_cast<double>(ts - g_prev_ts) * g_period_ns);
        if (iv < 5'000'000'000LL && g_iv.size() < 8192) g_iv.push_back(iv);
    }
    g_prev_ts = ts;
}

// With the "Frame pacing" line: the window's GPU frame intervals.
void log_window() {
    if (!enabled()) return;
    std::vector<int64_t> iv;
    {
        std::lock_guard lock(g_mtx);
        iv.swap(g_iv);
    }
    if (iv.size() < 8) return;
    std::string longs;
    int n_long = 0;
    size_t over40 = 0, over50 = 0;
    for (int64_t v : iv) {
        over40 += v > 40'000'000;
        over50 += v > 50'000'000;
        if (v > 50'000'000 && n_long < 12) {
            char b[24];
            std::snprintf(b, sizeof(b), "%s%.0f", n_long ? ", " : "", static_cast<double>(v) * 1e-6);
            longs += b;
            ++n_long;
        }
    }
    std::vector<int64_t> s = iv;
    std::sort(s.begin(), s.end());
    auto at = [&](double q) {
        return static_cast<double>(s[std::min(s.size() - 1, static_cast<size_t>(q * static_cast<double>(s.size())))]) * 1e-6;
    };
    CYP_LOGI(kTag, "GPU frame ends: %zu frames | median %.1f ms | p99 %.1f ms | longest %.1f ms | over 40/50 ms: %zu/%zu "
             "| over 50 ms (GPU side): %s",
             s.size(), at(0.5), at(0.99), static_cast<double>(s.back()) * 1e-6, over40, over50,
             longs.empty() ? "none" : longs.c_str());
}
}  // namespace frame_ts
