// M9 (docs/optimization-audit-5.md): which frames the device memory allocations of the game's resources delay. The
// presenting thread (under s_present_stats_mtx) records every present with the run's vkAllocateMemory + vkFreeMemory
// time so far; the "Memory allocations" line then gives the long frames of the window with the allocation time inside
// them, and the slowest calls with the frame each one ended in.
namespace alloc_log {
constexpr size_t kRing = 2048;  // ~1 min of frames at 30 fps
struct Present {
    uint64_t frame = 0;
    int64_t ns = 0;          // CLOCK_MONOTONIC (VkContext::now_ns)
    uint64_t alloc_ns = 0;   // VkContext::alloc_busy_ns() at that present
    uint64_t gpu_ns = 0;     // g_stat_gpu_busy_ns at that present (GPU busy time so far)
    uint64_t draws = 0;      // g_total_draw_count at that present (draws recorded so far)
    int64_t cpu_ns = -1;     // busiest hinted thread's CPU time in this frame (perf_hint), -1 = not sampled
    int32_t cpu_tid = 0;
};
Present g_ring[kRing];
uint64_t g_last_frame = 0;
// Long frames of the window: present-to-present >= 50 ms.
constexpr int64_t kLongNs = 50'000'000;
uint64_t g_long = 0, g_long_100 = 0, g_long_with_alloc = 0;  // ... with >= 2 ms of allocation time inside
int64_t g_longest_ns = 0;
uint64_t g_longest_alloc_ns = 0;
std::string g_long_list;  // "120 ms (alloc 45.1)" for the first ones of the window

void on_present(uint64_t frame, int64_t now) {
    if (!g_vk) return;
    const uint64_t busy = g_vk->alloc_busy_ns();
    const Present& prev = g_ring[(frame - 1) % kRing];
    if (frame > 1 && prev.frame == frame - 1) {
        const int64_t iv = now - prev.ns;
        const uint64_t a = busy - prev.alloc_ns;
        if (iv >= kLongNs) {
            ++g_long;
            if (iv >= 2 * kLongNs) ++g_long_100;
            if (a >= 2'000'000) ++g_long_with_alloc;
            if (iv > g_longest_ns) {
                g_longest_ns = iv;
                g_longest_alloc_ns = a;
            }
            if (g_long_list.size() < 360) {
                char b[64];
                std::snprintf(b, sizeof(b), "%s%.0f ms (alloc %.1f)", g_long_list.empty() ? "" : ", ",
                              static_cast<double>(iv) * 1e-6, static_cast<double>(a) * 1e-6);
                g_long_list += b;
            }
        }
    }
    g_ring[frame % kRing] = Present{frame, now, busy, g_stat_gpu_busy_ns.load(std::memory_order_relaxed),
                                    g_total_draw_count.load(std::memory_order_relaxed), -1, 0};
    g_last_frame = frame;
}

// After perf_hint::on_present of the same present: the busiest thread's CPU time of frame `frame`, when sampled.
void note_cpu(uint64_t frame) {
    static uint64_t s_gen = 0;
    int64_t ns = 0;
    int32_t tid = 0;
    uint64_t gen = 0;
    if (!vk::perf_hint::last_cpu_sample(&ns, &tid, &gen) || gen == s_gen) return;
    s_gen = gen;
    Present& p = g_ring[frame % kRing];
    if (p.frame != frame) return;
    p.cpu_ns = ns;
    p.cpu_tid = tid;
}

// The frame a call that returned at `t` delayed: the first present after it (0 = not in the ring).
uint64_t frame_after(int64_t t, int64_t* interval_ns) {
    *interval_ns = 0;
    for (uint64_t f = g_last_frame, n = 0; f > 0 && n < kRing; --f, ++n) {
        const Present& p = g_ring[f % kRing];
        if (p.frame != f) return 0;
        if (p.ns < t) {
            const uint64_t next = f + 1;
            const Present& q = g_ring[next % kRing];
            if (q.frame != next) return 0;
            *interval_ns = q.ns - p.ns;
            return next;
        }
    }
    return 0;
}

// "Frame times" line: present-to-present intervals of frames (from, to] from the ring: median, 1% low (99th
// percentile interval), the longest frame and the worst 1 s of the window, so a bench sees dips, not only the mean.
void log_frame_times(uint64_t from, uint64_t to) {
    std::vector<int64_t> iv;
    iv.reserve(static_cast<size_t>(std::min<uint64_t>(to - from, kRing)));
    for (uint64_t f = (to > from + kRing - 1 ? to - kRing + 1 : from + 1); f <= to; ++f) {
        const Present& p = g_ring[f % kRing];
        const Present& q = g_ring[(f - 1) % kRing];
        if (f < 2 || p.frame != f || q.frame != f - 1) continue;
        iv.push_back(p.ns - q.ns);
    }
    if (iv.size() < 8) return;
    // Worst 1 s: fewest frames presented in any 1 s span that starts at a present.
    double worst_1s = 1e9;
    {
        // Window [i, j): whole frames that fit in 1 s, plus the fraction of the next one.
        size_t j = 0;
        int64_t acc = 0;
        for (size_t i = 0; i < iv.size(); ++i) {
            if (j < i) j = i, acc = 0;
            while (j < iv.size() && acc + iv[j] <= 1'000'000'000) acc += iv[j++];
            if (j == iv.size()) break;
            const double frames =
                static_cast<double>(j - i) + static_cast<double>(1'000'000'000 - acc) / static_cast<double>(iv[j]);
            worst_1s = std::min(worst_1s, frames);
            if (j > i) acc -= iv[i];
        }
    }
    std::vector<int64_t> s = iv;
    std::sort(s.begin(), s.end());
    auto at = [&](double q) { return s[std::min(s.size() - 1, static_cast<size_t>(q * static_cast<double>(s.size())))]; };
    auto fps = [](int64_t ns) { return ns > 0 ? 1e9 / static_cast<double>(ns) : 0.0; };
    // Long frames (>= 50 ms) of the window: GPU busy time between the two presents (~ the GPU work of that frame,
    // since presents follow the GPU), draws recorded meanwhile, and the frames on each side. GPU ~ the interval:
    // a heavy GPU frame; GPU well below it: the GPU waited (game/CPU); a short next frame: presents bunched up.
    {
        std::string lf;
        int n_lf = 0;
        const uint64_t f0 = to > from + kRing - 1 ? to - kRing + 1 : from + 1;
        for (uint64_t f = std::max<uint64_t>(f0, 3); f <= to && n_lf < 10; ++f) {
            const Present& p = g_ring[f % kRing];
            const Present& q = g_ring[(f - 1) % kRing];
            const Present& r = g_ring[(f - 2) % kRing];
            if (p.frame != f || q.frame != f - 1 || r.frame != f - 2 || p.ns - q.ns < kLongNs) continue;
            const Present& nx = g_ring[(f + 1) % kRing];
            const double next_ms = (f < to && nx.frame == f + 1) ? static_cast<double>(nx.ns - p.ns) * 1e-6 : -1.0;
            char b[200];
            std::snprintf(b, sizeof(b), "%s%.0f ms (gpu %.1f, cpu %.1f tid %d, draws %llu, prev %.0f, next %.0f)",
                          n_lf ? ", " : "", static_cast<double>(p.ns - q.ns) * 1e-6,
                          static_cast<double>(p.gpu_ns - q.gpu_ns) * 1e-6,
                          p.cpu_ns < 0 ? -1.0 : static_cast<double>(p.cpu_ns) * 1e-6, static_cast<int>(p.cpu_tid),
                          static_cast<unsigned long long>(p.draws - q.draws), static_cast<double>(q.ns - r.ns) * 1e-6,
                          next_ms);
            lf += b;
            ++n_lf;
        }
        if (n_lf) CYP_LOGI(kTag, "Long frames: %s", lf.c_str());
    }
    // Frames over 33.3 / 40 / 50 / 80 ms: a bench sums them over the whole run (the per-window 1% low is only local).
    size_t over[4] = {0, 0, 0, 0};
    for (int64_t v : iv) {
        over[0] += v > 33'333'333;
        over[1] += v > 40'000'000;
        over[2] += v > 50'000'000;
        over[3] += v > 80'000'000;
    }
    CYP_LOGI(kTag, "Frame times: %zu frames | median %.1f ms (%.1f fps) | 1%% low %.1f fps (p99 %.1f ms) | 0.1%% low %.1f fps "
             "| longest %.1f ms (%.1f fps) | worst 1s %.1f fps | over 33/40/50/80 ms: %zu/%zu/%zu/%zu",
             s.size(), static_cast<double>(at(0.5)) * 1e-6, fps(at(0.5)), fps(at(0.99)), static_cast<double>(at(0.99)) * 1e-6,
             fps(at(0.999)), static_cast<double>(s.back()) * 1e-6, fps(s.back()), worst_1s > 1e8 ? 0.0 : worst_1s,
             over[0], over[1], over[2], over[3]);
}

// "GPU allocator" line (docs/runtime-audit.md phase 3, M1/M3), with the M9 window: blocks held, ranges handed out, and
// where blocks came from (ahead on the reserve thread, or on a game thread because a pool ran dry).
void log_gpu_allocator(double secs) {
    vk::GpuAllocator* a = g_vk ? g_vk->allocator() : nullptr;
    if (!a) return;
    const vk::GpuAllocator::Stats s = a->take_window();
    const uint64_t pref = g_vk->take_dedicated_preferred();
    static uint64_t s_prev_tex = 0, s_prev_tex_bytes = 0;
    const uint64_t tex = g_stat_tex_gpu_zeroed.load(std::memory_order_relaxed);
    const uint64_t tex_bytes = g_stat_tex_gpu_zeroed_bytes.load(std::memory_order_relaxed);
    auto mib = [](uint64_t b) { return static_cast<double>(b) / (1024.0 * 1024.0); };
    CYP_LOGI(kTag,
             "GPU allocator %.1fs (M1): %u pools, %llu blocks %.0f MiB (%.0f MiB mapped) | used %.1f MiB in %llu ranges, "
             "free %.1f MiB (largest %.1f MiB) | window: %llu allocs, %llu frees, blocks made ahead %llu, on a game "
             "thread %llu (%.1f ms; %llu waited for another thread's block), freed %llu | dedicated instead: %llu too "
             "large, %llu no fit, %llu unpooled type, "
             "%llu images the driver wants alone | dedicated memory freed on the allocator's thread: %llu (%.1f MiB, "
             "%.1f ms) | textures zeroed at creation %llu (%.1f MiB) | pools: %s",
             secs, s.pools, static_cast<unsigned long long>(s.blocks), mib(s.block_bytes), mib(s.mapped_block_bytes),
             mib(s.used_bytes), static_cast<unsigned long long>(s.live), mib(s.free_bytes), mib(s.largest_free),
             static_cast<unsigned long long>(s.allocs), static_cast<unsigned long long>(s.frees),
             static_cast<unsigned long long>(s.reserve_blocks), static_cast<unsigned long long>(s.game_blocks),
             static_cast<double>(s.game_block_ns) * 1e-6, static_cast<unsigned long long>(s.waited_grow),
             static_cast<unsigned long long>(s.freed_blocks),
             static_cast<unsigned long long>(s.oversize), static_cast<unsigned long long>(s.no_fit),
             static_cast<unsigned long long>(s.unpooled), static_cast<unsigned long long>(pref),
             static_cast<unsigned long long>(s.queued_frees), mib(s.queued_free_bytes),
             static_cast<double>(s.queued_free_ns) * 1e-6, static_cast<unsigned long long>(tex - s_prev_tex),
             mib(tex_bytes - s_prev_tex_bytes), s.per_pool.c_str());
    s_prev_tex = tex;
    s_prev_tex_bytes = tex_bytes;
}

void log_window(double secs, uint64_t frames) {
    if (!g_vk) return;
    vk::VkContext::AllocWindow w = g_vk->take_alloc_window();
    const double f = static_cast<double>(std::max<uint64_t>(1, frames));
    auto ms = [](uint64_t ns) { return static_cast<double>(ns) * 1e-6; };
    auto mib = [](uint64_t b) { return static_cast<double>(b) / (1024.0 * 1024.0); };
    static const char* kKind[vk::VkContext::kAllocKinds] = {"buffers", "images", "heap blocks", "allocator blocks"};
    log_gpu_allocator(secs);
    std::string kinds;
    uint64_t total_n = 0, all_ns = 0;
    for (int k = 0; k < vk::VkContext::kAllocKinds; ++k) {
        total_n += w.n[k] + w.free_n[k];
        all_ns += w.ns[k] + w.free_ns[k];
        char b[200];
        std::snprintf(b, sizeof(b), "%s %s %llu x %.1f MiB in %.1f ms, freed %llu in %.1f ms", k ? " |" : "", kKind[k],
                      static_cast<unsigned long long>(w.n[k]), mib(w.bytes[k]), ms(w.ns[k]),
                      static_cast<unsigned long long>(w.free_n[k]), ms(w.free_ns[k]));
        kinds += b;
    }
    const std::string long_list = g_long_list;
    const uint64_t n_long = g_long, n_long_100 = g_long_100, n_long_alloc = g_long_with_alloc;
    const int64_t longest = g_longest_ns;
    const uint64_t longest_alloc = g_longest_alloc_ns;
    g_long = g_long_100 = g_long_with_alloc = 0;
    g_longest_ns = 0;
    g_longest_alloc_ns = 0;
    g_long_list.clear();
    if (total_n == 0 && n_long == 0) return;
    static const char* kTime[vk::VkContext::kAllocTimeBuckets] = {"<0.1", "<0.5", "<2", "<8", "<32", ">=32"};
    static const char* kSize[vk::VkContext::kAllocSizeBuckets] = {"<64K", "<1M", "<4M", "<16M", "<64M", ">=64M"};
    std::string th, sz;
    for (int i = 0; i < vk::VkContext::kAllocTimeBuckets; ++i) {
        char b[40];
        std::snprintf(b, sizeof(b), "%s%s:%llu", i ? " " : "", kTime[i], static_cast<unsigned long long>(w.time_hist[i]));
        th += b;
    }
    for (int i = 0; i < vk::VkContext::kAllocSizeBuckets; ++i) {
        char b[64];
        std::snprintf(b, sizeof(b), "%s%s:%llu/%.1fms", i ? " " : "", kSize[i],
                      static_cast<unsigned long long>(w.size_hist[i]), ms(w.size_ns[i]));
        sz += b;
    }
    CYP_LOGI(kTag,
             "Memory allocations %.1fs (M9): %s | per frame %.2f ms on game threads (+ %.2f ms in %llu calls on the "
             "allocator's thread) | longest alloc %.1f ms, free %.1f ms | time (ms) %s "
             "| size: count/time %s | frames >= 50 ms: %llu (>= 100 ms: %llu), %llu with >= 2 ms of allocation inside, "
             "longest %.0f ms (alloc %.1f ms inside)%s%s",
             secs, kinds.c_str(), ms(all_ns > w.bg_ns ? all_ns - w.bg_ns : 0) / f, ms(w.bg_ns) / f,
             static_cast<unsigned long long>(w.bg_n), ms(w.max_ns), ms(w.free_max_ns), th.c_str(), sz.c_str(), static_cast<unsigned long long>(n_long),
             static_cast<unsigned long long>(n_long_100), static_cast<unsigned long long>(n_long_alloc),
             ms(static_cast<uint64_t>(std::max<int64_t>(0, longest))), ms(longest_alloc),
             long_list.empty() ? "" : ": ", long_list.c_str());
    if (w.slow.empty()) return;
    std::sort(w.slow.begin(), w.slow.end(), [](const auto& a, const auto& b) { return a.us > b.us; });
    std::string line;
    const int64_t now = vk::VkContext::now_ns();
    for (const auto& s : w.slow) {
        int64_t iv = 0;
        const uint64_t fr = frame_after(s.end_ns, &iv);
        char b[200];
        std::snprintf(b, sizeof(b), "%s%.1f ms %s %s %.2f MiB type %u tid %d %.1fs ago, frame %llu (%.0f ms)",
                      line.empty() ? " " : "; ", static_cast<double>(s.us) * 1e-3, s.is_free ? "free" : "alloc",
                      kKind[s.kind < vk::VkContext::kAllocKinds ? s.kind : 2], mib(s.bytes),
                      static_cast<unsigned>(s.mem_type), s.tid, static_cast<double>(now - s.end_ns) * 1e-9,
                      static_cast<unsigned long long>(fr), static_cast<double>(iv) * 1e-6);
        line += b;
    }
    CYP_LOGI(kTag, "Memory allocations %.1fs (M9) calls >= 2 ms:%s", secs, line.c_str());
}
}  // namespace alloc_log

// Every ~10 s of presenting: where the frame time goes (called after a present, outside g_vk_cmd_mtx, serialised by
// present_after_commit).
void log_frame_pacing(uint64_t frames_now, uint64_t draws_now) {
    struct Snap {
        int64_t ns = 0;
        uint64_t frames = 0, draws = 0, busy = 0, cbs = 0, wc = 0, wc_ns = 0, h = 0, sh = 0, ph = 0, l = 0, sig = 0;
        uint64_t pipe_ns = 0, tr_ns = 0, pipes = 0;
    };
    static Snap prev;
    Snap cur;
    cur.ns = mono_now_ns();
    cur.frames = frames_now;
    cur.draws = draws_now;
    cur.busy = g_stat_gpu_busy_ns.load(std::memory_order_relaxed);
    cur.cbs = g_stat_cmdbufs_done.load(std::memory_order_relaxed);
    cur.wc = g_stat_wait_completed.load(std::memory_order_relaxed);
    cur.wc_ns = g_stat_wait_completed_ns.load(std::memory_order_relaxed);
    cur.h = g_stat_handlers.load(std::memory_order_relaxed);
    cur.sh = g_stat_sched_handlers.load(std::memory_order_relaxed);
    cur.ph = g_stat_presented_handlers.load(std::memory_order_relaxed);
    cur.l = g_stat_listeners.load(std::memory_order_relaxed);
    cur.sig = g_stat_signals.load(std::memory_order_relaxed);
    cur.pipe_ns = g_pipeline_compile_ns.load(std::memory_order_relaxed);
    cur.tr_ns = g_shader_translate_ns.load(std::memory_order_relaxed);
    cur.pipes = g_pipelines_created.load(std::memory_order_relaxed);
    if (prev.ns == 0) {
        prev = cur;
        return;
    }
    const int64_t dt = cur.ns - prev.ns;
    if (dt < 10000000000LL) return;
    const double secs = static_cast<double>(dt) * 1e-9;
    const uint64_t df = std::max<uint64_t>(1, cur.frames - prev.frames);
    auto ms = [](uint64_t ns) { return static_cast<double>(ns) * 1e-6; };
    CYP_LOGI(kTag,
             "Frame pacing %.1fs: frames=%llu (%.2f fps, %.0f ms/frame) draws/frame=%.1f | GPU busy %.0f%% (%.1f ms/frame, "
             "%llu cmdbufs, max submit->done %.1f ms) | CPU stalls: waitUntilCompleted %llu x %.1f ms, pipeline compile "
             "%.0f ms (%llu new), AIR->SPIR-V %.0f ms | handlers: completed=%llu scheduled=%llu presented=%llu "
             "listeners=%llu event signals=%llu",
             secs, static_cast<unsigned long long>(cur.frames - prev.frames), static_cast<double>(cur.frames - prev.frames) / secs,
             secs * 1000.0 / static_cast<double>(df), static_cast<double>(cur.draws - prev.draws) / static_cast<double>(df),
             100.0 * static_cast<double>(cur.busy - prev.busy) / static_cast<double>(dt), ms(cur.busy - prev.busy) / static_cast<double>(df),
             static_cast<unsigned long long>(cur.cbs - prev.cbs), ms(g_stat_max_latency_ns.exchange(0, std::memory_order_relaxed)),
             static_cast<unsigned long long>(cur.wc - prev.wc),
             (cur.wc > prev.wc) ? ms(cur.wc_ns - prev.wc_ns) / static_cast<double>(cur.wc - prev.wc) : 0.0,
             ms(cur.pipe_ns - prev.pipe_ns), static_cast<unsigned long long>(cur.pipes - prev.pipes), ms(cur.tr_ns - prev.tr_ns),
             static_cast<unsigned long long>(cur.h - prev.h), static_cast<unsigned long long>(cur.sh - prev.sh),
             static_cast<unsigned long long>(cur.ph - prev.ph), static_cast<unsigned long long>(cur.l - prev.l),
             static_cast<unsigned long long>(cur.sig - prev.sig));
    alloc_log::log_frame_times(prev.frames, cur.frames);
    frame_ts::log_window();
    log_device_thermal_state();
    log_cpu_threads_window(secs, df);
    stage0::log_window(secs, df);
    heapmem::log_stats(secs);
    texmem::log_stats(secs);
    alloc_log::log_window(secs, df);
    log_vk_call_window(secs, df);
    {
        static uint64_t s_prev_t = 0, s_prev_s = 0;
        const uint64_t t = g_stat_mtlfx_temporal.load(std::memory_order_relaxed);
        const uint64_t s = g_stat_mtlfx_spatial.load(std::memory_order_relaxed);
        const uint64_t fi = g_stat_mtlfx_interp.load(std::memory_order_relaxed);
        const uint64_t fic = g_stat_mtlfx_interp_copied.load(std::memory_order_relaxed);
        const uint64_t fin = g_stat_mtlfx_interp_created.load(std::memory_order_relaxed);
        const uint64_t fiw = g_stat_mtlfx_interp_warped.load(std::memory_order_relaxed);
        static uint64_t s_prev_fi = 0, s_prev_fic = 0, s_prev_fin = 0, s_prev_fiw = 0;
        CYP_LOGI(kTag, "Upscaler %.1fs: MetalFX temporal encodes=%llu spatial encodes=%llu (0 = MetalFX not used: FSR or none) "
                 "| frame interpolation encodes=%llu (reprojected %llu, copied %llu), interpolators created %llu",
                 secs, static_cast<unsigned long long>(t - s_prev_t), static_cast<unsigned long long>(s - s_prev_s),
                 static_cast<unsigned long long>(fi - s_prev_fi), static_cast<unsigned long long>(fiw - s_prev_fiw),
                 static_cast<unsigned long long>(fic - s_prev_fic), static_cast<unsigned long long>(fin - s_prev_fin));
        if (fi != s_prev_fi) {
            // 0.1.201: what made the game's generated frames, and the depth / motion copies they were made from.
            static uint64_t s_prev_l[2] = {};
            const uint64_t l[2] = {game_fg::g_prev_own.load(std::memory_order_relaxed),
                                   game_fg::g_prev_game.load(std::memory_order_relaxed)};
            const uint64_t dl[2] = {l[0] - s_prev_l[0], l[1] - s_prev_l[1]};
            s_prev_l[0] = l[0];
            s_prev_l[1] = l[1];
            if (dl[0] + dl[1] > 0) {
                // 0.1.205: which snapshot goes with the interpolator's frame, and where its previous colour came from.
                // (The sampled check of the game's motion vectors against the camera, the extrapolation mode's, went
                // with that mode in 0.1.235.)
                CYP_LOGI(kTag, "Game frame generation %.1fs checks | pairing: interpolator encode n <-> scaler encode n+%d "
                         "| previous colour: our copy %llu, the game's texture %llu",
                         secs, game_fg::g_pair_offset.load(std::memory_order_relaxed),
                         static_cast<unsigned long long>(dl[0]), static_cast<unsigned long long>(dl[1]));
            }
            static uint64_t s_prev_g[12] = {};
            const uint64_t g[12] = {game_fg::g_made[0].load(std::memory_order_relaxed),
                                    game_fg::g_made[1].load(std::memory_order_relaxed),
                                    game_fg::g_made[2].load(std::memory_order_relaxed),
                                    game_fg::g_made[3].load(std::memory_order_relaxed),
                                    game_fg::g_snap_taken.load(std::memory_order_relaxed),
                                    game_fg::g_snap_taken_mv.load(std::memory_order_relaxed),
                                    game_fg::g_snap_hit.load(std::memory_order_relaxed),
                                    game_fg::g_snap_miss.load(std::memory_order_relaxed),
                                    game_fg::g_snap_failed.load(std::memory_order_relaxed),
                                    game_fg::g_lsfg_fallbacks.load(std::memory_order_relaxed), 0, 0};
            uint64_t dg[12];
            for (int i = 0; i < 12; ++i) dg[i] = g[i] - s_prev_g[i];
            CYP_LOGI(kTag, "Game frame generation %.1fs: generator setting %u, interpolation | made by camera %llu, "
                     "motion vectors %llu, LSFG %llu (LSFG fell back %llu), copies %llu | depth/motion copies taken %llu "
                     "(with motion %llu), of the frame itself %llu, not found (newest used) %llu, failed %llu",
                     secs, game_fg::g_engine.load(std::memory_order_relaxed), static_cast<unsigned long long>(dg[1]),
                     static_cast<unsigned long long>(dg[2]), static_cast<unsigned long long>(dg[3]),
                     static_cast<unsigned long long>(dg[9]), static_cast<unsigned long long>(dg[0]),
                     static_cast<unsigned long long>(dg[4]), static_cast<unsigned long long>(dg[5]),
                     static_cast<unsigned long long>(dg[6]), static_cast<unsigned long long>(dg[7]),
                     static_cast<unsigned long long>(dg[8]));
            for (int i = 0; i < 12; ++i) s_prev_g[i] = g[i];
        }
        s_prev_t = t;
        s_prev_s = s;
        s_prev_fi = fi;
        s_prev_fic = fic;
        s_prev_fin = fin;
        s_prev_fiw = fiw;
    }
    {
        // Two drawables per rendered frame = the game's own frame generation is presenting generated frames.
        static uint64_t s_prev[6] = {};
        const uint64_t now[6] = {g_stat_next_drawable.load(std::memory_order_relaxed),
                                 g_stat_next_drawable_failed.load(std::memory_order_relaxed),
                                 g_stat_present_plain.load(std::memory_order_relaxed),
                                 g_stat_present_min_duration.load(std::memory_order_relaxed),
                                 g_stat_present_at_time.load(std::memory_order_relaxed),
                                 g_stat_present_replaced.load(std::memory_order_relaxed)};
        CYP_LOGI(kTag, "Drawables %.1fs: nextDrawable %llu (%llu failed) | presentDrawable: %llu, "
                 "afterMinimumDuration: %llu (longest %.1f ms), atTime: %llu | replaced on the same command buffer %llu "
                 "| shown %llu",
                 secs, static_cast<unsigned long long>(now[0] - s_prev[0]), static_cast<unsigned long long>(now[1] - s_prev[1]),
                 static_cast<unsigned long long>(now[2] - s_prev[2]), static_cast<unsigned long long>(now[3] - s_prev[3]),
                 static_cast<double>(g_stat_present_duration_max_us.exchange(0, std::memory_order_relaxed)) * 1e-3,
                 static_cast<unsigned long long>(now[4] - s_prev[4]), static_cast<unsigned long long>(now[5] - s_prev[5]),
                 static_cast<unsigned long long>(cur.frames - prev.frames));
        for (int i = 0; i < 6; ++i) s_prev[i] = now[i];
    }
    {
        // objc_msgSend method cache: slow lookups are cache misses (first call of a class + selector, or after a
        // method registration invalidated the cache).
        static uint64_t s_prev_slow = 0;
        const objc::ImpCacheStats st = objc::imp_cache_stats();
        CYP_LOGI(kTag, "ObjC msgSend cache %.1fs: %llu misses (%.1f/frame), %llu entries / %llu slots, %llu invalidations",
                 secs, static_cast<unsigned long long>(st.slow_lookups - s_prev_slow),
                 static_cast<double>(st.slow_lookups - s_prev_slow) / static_cast<double>(df),
                 static_cast<unsigned long long>(st.entries), static_cast<unsigned long long>(st.capacity),
                 static_cast<unsigned long long>(st.invalidations));
        s_prev_slow = st.slow_lookups;
    }
    log_gpu_timing_window(secs, df);
    // Memory / object churn since the last line (live = created - freed over the whole run).
    {
        size_t pending = 0, free_ids = 0, images_live = 0;
        {
            std::lock_guard lock(g_release_mtx);
            pending = g_releases.size();
            free_ids = g_free_tex_ids.size();
            images_live = g_image_owners.size();
        }
        const uint64_t nb = g_stat_new_buffers.load(std::memory_order_relaxed);
        const uint64_t nbb = g_stat_new_buffer_bytes.load(std::memory_order_relaxed);
        const uint64_t fb = g_stat_freed_buffers.load(std::memory_order_relaxed);
        const uint64_t fbb = g_stat_freed_buffer_bytes.load(std::memory_order_relaxed);
        CYP_LOGI(kTag,
                 "Resources: MTLBuffers live=%llu (%.1f MiB; created %llu, freed %llu) | images live=%llu (freed %llu) | "
                 "texture ids next=0x%llx free=%zu recycled=%llu | releases pending=%zu | init batches=%llu (%llu ops) | "
                 "staging new=%llu reused=%llu | render passes created=%llu, framebuffers created=%llu, cache hits=%llu | "
                 "samplers unique=%llu reused=%llu",
                 static_cast<unsigned long long>(nb - fb), static_cast<double>(nbb - fbb) / (1024.0 * 1024.0),
                 static_cast<unsigned long long>(nb), static_cast<unsigned long long>(fb),
                 static_cast<unsigned long long>(images_live),
                 static_cast<unsigned long long>(g_stat_freed_images.load(std::memory_order_relaxed)),
                 static_cast<unsigned long long>(g_next_tex_id.load(std::memory_order_relaxed)), free_ids,
                 static_cast<unsigned long long>(g_stat_recycled_slots.load(std::memory_order_relaxed)), pending,
                 static_cast<unsigned long long>(g_stat_init_batches.load(std::memory_order_relaxed)),
                 static_cast<unsigned long long>(g_stat_init_ops.load(std::memory_order_relaxed)),
                 static_cast<unsigned long long>(g_stat_staging_new.load(std::memory_order_relaxed)),
                 static_cast<unsigned long long>(g_stat_staging_reuse.load(std::memory_order_relaxed)),
                 static_cast<unsigned long long>(g_stat_rp_created.load(std::memory_order_relaxed)),
                 static_cast<unsigned long long>(g_stat_fb_created.load(std::memory_order_relaxed)),
                 static_cast<unsigned long long>(g_stat_rp_cache_hits.load(std::memory_order_relaxed)),
                 static_cast<unsigned long long>(g_stat_samplers_unique.load(std::memory_order_relaxed)),
                 static_cast<unsigned long long>(g_stat_samplers_reused.load(std::memory_order_relaxed)));
        // Run totals of newBuffer* by storage / CPU cache mode: which buffers the CPU could read through a cached
        // mapping (Shared + DefaultCache) and how much is Private (never CPU-accessed by the game).
        auto opt = [](uint32_t s, uint32_t c, char* out, size_t n) {
            std::snprintf(out, n, "%llu (%.0f MiB)",
                          static_cast<unsigned long long>(g_stat_buf_opt_n[s][c].load(std::memory_order_relaxed)),
                          static_cast<double>(g_stat_buf_opt_bytes[s][c].load(std::memory_order_relaxed)) /
                              (1024.0 * 1024.0));
        };
        char sd[48], sw[48], md[48], pd[48], pw[48];
        opt(0, 0, sd, sizeof(sd));
        opt(0, 1, sw, sizeof(sw));
        opt(1, 0, md, sizeof(md));
        opt(2, 0, pd, sizeof(pd));
        opt(2, 1, pw, sizeof(pw));
        CYP_LOGI(kTag, "MTLBuffer options (run): Shared default-cache %s, Shared write-combined %s, Managed %s, "
                 "Private %s (+%s write-combined), Private zeroed on the GPU %llu", sd, sw, md, pd, pw,
                 static_cast<unsigned long long>(g_stat_buf_gpu_zeroed.load(std::memory_order_relaxed)));
        // Run totals of the game's memory queries (docs/runtime-audit.md, M2 / M5 / M8).
        auto pst = [](uint32_t k, char* out, size_t n) {
            auto q = [k](uint32_t s) {
                return static_cast<unsigned long long>(g_stat_q_purgeable[k][s].load(std::memory_order_relaxed));
            };
            std::snprintf(out, n, "%llu/%llu/%llu/%llu/%llu", q(1), q(2), q(3), q(4), q(0));
        };
        char pb[80], pt[80], ph[80];
        pst(0, pb, sizeof(pb));
        pst(1, pt, sizeof(pt));
        pst(2, ph, sizeof(ph));
        CYP_LOGI(kTag, "Memory queries (run): currentAllocatedSize %llu, recommendedMaxWorkingSetSize %llu, contents of "
                 "Private buffers %llu | setPurgeableState KeepCurrent/NonVolatile/Volatile/Empty/other: buffers %s, "
                 "textures %s, heaps %s",
                 static_cast<unsigned long long>(g_stat_q_cur_alloc.load(std::memory_order_relaxed)),
                 static_cast<unsigned long long>(g_stat_q_working_set.load(std::memory_order_relaxed)),
                 static_cast<unsigned long long>(g_stat_q_private_contents.load(std::memory_order_relaxed)), pb, pt, ph);
    }
    // Host objects by class and autorelease pool activity (audit 3, A1): a class whose live count grows by its
    // creation rate is leaking.
    objc::log_object_stats(secs, df);
    {
        // What the GPU memory is made of (log_memory_census): once a minute (every 6th window), every window when the
        // game's heaps are placed (the low-memory mode: a world load can end the run within a minute).
        static uint32_t s_census_tick = 0;
        if (s_census_tick++ % 6 == 0 || heapmem::g_on.load(std::memory_order_relaxed)) log_memory_census();
    }
    {
        // Process memory from /proc/self/status (kB) next to what the runtime dropped or avoided: shader sources
        // released after module creation (A2) and the TLV thunk's slow-path entries (A3; the fast path is uncounted).
        long rss = -1, anon = -1, file = -1, swap = -1;
        if (FILE* f = std::fopen("/proc/self/status", "re")) {
            char line[160];
            while (std::fgets(line, sizeof(line), f)) {
                long v = 0;
                if (std::sscanf(line, "VmRSS: %ld", &v) == 1) rss = v;
                else if (std::sscanf(line, "RssAnon: %ld", &v) == 1) anon = v;
                else if (std::sscanf(line, "RssFile: %ld", &v) == 1) file = v;
                else if (std::sscanf(line, "VmSwap: %ld", &v) == 1) swap = v;
            }
            std::fclose(f);
        }
        // What the system has left and what the runtime holds on the GPU (not all of it is in RSS): the vendor's
        // memory manager kills by the sum.
        long mem_avail = -1;
        if (FILE* f = std::fopen("/proc/meminfo", "re")) {
            char line[160];
            while (std::fgets(line, sizeof(line), f)) {
                long v = 0;
                if (std::sscanf(line, "MemAvailable: %ld", &v) == 1) {
                    mem_avail = v;
                    break;
                }
            }
            std::fclose(f);
        }
        if (g_vk) {
            const vk::VkContext::MemoryStats ms = g_vk->memory_stats();
            size_t args_chunks = 0;
            {
                std::lock_guard block(g_bindless_mtx);
                args_chunks = g_args_chunks.empty() ? 1 : g_args_chunks.size();
            }
            // Images by what the game made them for (g_img_bytes_by_kind): render targets vs the streamed textures that
            // the launcher's "Memory for the game" mip floor shrinks. The rest of "images" is the runtime's own
            // (MetalFX / SGSR 2 / frame generation targets, the present path).
            const auto kind_mib = [](int k) {
                return static_cast<unsigned long long>(g_img_bytes_by_kind[k].load(std::memory_order_relaxed) >> 20);
            };
            const auto kind_n = [](int k) {
                return static_cast<unsigned long long>(g_img_count_by_kind[k].load(std::memory_order_relaxed));
            };
            CYP_LOGI(kTag, "GPU memory: buffers %llu MiB (%llu MiB of them mapped; args ring %zu MiB) + images %llu MiB "
                     "(game render targets %llu MiB in %llu, game textures %llu MiB in %llu) + "
                     "MTLHeap + texture pool blocks %llu MiB (%llu MiB mapped) + free space in GPU allocator blocks "
                     "%llu MiB (blocks %llu MiB, used %llu MiB) = %llu MiB allocated by the runtime | system "
                     "MemAvailable %ld MiB",
                     static_cast<unsigned long long>(ms.buffers >> 20),
                     static_cast<unsigned long long>(ms.buffers_mapped >> 20),
                     args_chunks * static_cast<size_t>(kArgsRingBytes >> 20),
                     static_cast<unsigned long long>(ms.images >> 20), kind_mib(1), kind_n(1), kind_mib(2), kind_n(2),
                     static_cast<unsigned long long>(ms.heaps >> 20),
                     static_cast<unsigned long long>(ms.heaps_mapped >> 20),
                     static_cast<unsigned long long>((ms.device_total() - ms.buffers - ms.images - ms.heaps) >> 20),
                     static_cast<unsigned long long>(ms.pool_blocks >> 20),
                     static_cast<unsigned long long>(ms.pool_used >> 20),
                     static_cast<unsigned long long>(ms.device_total() >> 20), mem_avail / 1024);
        }
        static uint64_t s_prev_tlv = 0;
        static uint64_t s_prev_big_n = 0, s_prev_big_bytes = 0;
        const loader::TlvStats tlv = loader::tlv_stats();
        uint64_t big_n = 0, big_bytes = 0;
        darwin_large_malloc_stats(&big_n, &big_bytes);
        {
            const uint64_t dv = g_stat_draws_vin.load(std::memory_order_relaxed);
            const uint64_t dp = g_stat_draws_pulled.load(std::memory_order_relaxed);
            const uint64_t vv = g_stat_verts_vin.load(std::memory_order_relaxed);
            const uint64_t vp = g_stat_verts_pulled.load(std::memory_order_relaxed);
            CYP_LOGI(kTag, "Vertex sources (whole run): vertex descriptor %llu draws / %llu M vertices, shader-read (no "
                     "descriptor) %llu draws / %llu M vertices (%.0f %% of vertices)",
                     static_cast<unsigned long long>(dv), static_cast<unsigned long long>(vv / 1000000),
                     static_cast<unsigned long long>(dp), static_cast<unsigned long long>(vp / 1000000),
                     vv + vp ? 100.0 * static_cast<double>(vp) / static_cast<double>(vv + vp) : 0.0);
        }
        CYP_LOGI(kTag, "Process memory: RSS %ld MiB (anonymous %ld, file %ld), swapped %ld MiB | shader sources "
                 "dropped: %llu SPIR-V + %llu AIR = %.1f MiB; shader modules dropped %llu = %.1f MiB of SPIR-V in the "
                 "driver, made again for a compile %llu x (%llu translated again, %llu failed), compiles by identifier %llu hit / "
                 "%llu missed, UBO pushes %llu (%llu bindings, %llu unknown) | TLV slow path "
                 "%.1f/frame (%llu blocks) | zero-filled large malloc %.2f/frame (%.2f MiB/frame; %llu in the run)",
                 rss / 1024, anon / 1024, file / 1024, swap / 1024,
                 static_cast<unsigned long long>(g_stat_fn_spv_dropped.load(std::memory_order_relaxed)),
                 static_cast<unsigned long long>(g_stat_fn_air_dropped.load(std::memory_order_relaxed)),
                 static_cast<double>(g_stat_fn_src_bytes_dropped.load(std::memory_order_relaxed)) / (1024.0 * 1024.0),
                 static_cast<unsigned long long>(g_stat_fn_modules_dropped.load(std::memory_order_relaxed)),
                 static_cast<double>(g_stat_fn_module_bytes_dropped.load(std::memory_order_relaxed)) /
                     (1024.0 * 1024.0),
                 static_cast<unsigned long long>(g_stat_fn_module_rebuilds.load(std::memory_order_relaxed)),
                 static_cast<unsigned long long>(g_stat_fn_module_retranslated.load(std::memory_order_relaxed)),
                 static_cast<unsigned long long>(g_stat_fn_module_failed.load(std::memory_order_relaxed)),
                 static_cast<unsigned long long>(g_stat_fn_id_hits.load(std::memory_order_relaxed)),
                 static_cast<unsigned long long>(g_stat_fn_id_misses.load(std::memory_order_relaxed)),
                 static_cast<unsigned long long>(hot_sum(kHotUboPushes)),
                 static_cast<unsigned long long>(hot_sum(kHotUboBindings)),
                 static_cast<unsigned long long>(g_stat_ubo_unknown.load(std::memory_order_relaxed)),
                 static_cast<double>(tlv.slow_calls - s_prev_tlv) / static_cast<double>(df),
                 static_cast<unsigned long long>(tlv.blocks),
                 static_cast<double>(big_n - s_prev_big_n) / static_cast<double>(df),
                 static_cast<double>(big_bytes - s_prev_big_bytes) / (1024.0 * 1024.0) / static_cast<double>(df),
                 static_cast<unsigned long long>(big_n));
        // Render PSO compile pool (pso_compile_pool.inl), only for windows in which the game asked for PSOs.
        {
            static uint64_t s_jobs = 0, s_pool = 0, s_caller = 0, s_waits = 0, s_wait_ns = 0, s_queue_ns = 0;
            const uint64_t jobs = g_pso_pool_jobs.load(std::memory_order_relaxed);
            const uint64_t pool = g_pso_pool_by_pool.load(std::memory_order_relaxed);
            const uint64_t caller = g_pso_pool_by_caller.load(std::memory_order_relaxed);
            const uint64_t waits = g_pso_pool_waits.load(std::memory_order_relaxed);
            const uint64_t wait_ns = g_pso_pool_wait_ns.load(std::memory_order_relaxed);
            const uint64_t queue_ns = g_pso_pool_queue_ns.load(std::memory_order_relaxed);
            if (jobs != s_jobs) {
                size_t queued = 0;
                {
                    std::lock_guard plock(g_pso_pool_mtx);
                    queued = g_pso_pool_queue.size();
                }
                const uint64_t dp = pool - s_pool;
                CYP_LOGI(kTag, "PSO compile pool %.1fs: %llu new render PSOs, %llu compiled by %u pool threads (queued "
                         "avg %.0f ms), %llu by the draw that needed them first, %llu draws waited %.0f ms in all | "
                         "%zu queued now, deepest queue %llu",
                         secs, static_cast<unsigned long long>(jobs - s_jobs), static_cast<unsigned long long>(dp),
                         g_pso_pool_threads, dp ? static_cast<double>(queue_ns - s_queue_ns) * 1e-6 / dp : 0.0,
                         static_cast<unsigned long long>(caller - s_caller),
                         static_cast<unsigned long long>(waits - s_waits), static_cast<double>(wait_ns - s_wait_ns) * 1e-6,
                         queued, static_cast<unsigned long long>(g_pso_pool_max_queue.load(std::memory_order_relaxed)));
            }
            s_jobs = jobs, s_pool = pool, s_caller = caller, s_waits = waits, s_wait_ns = wait_ns, s_queue_ns = queue_ns;
        }
        // Pipeline libraries and background compiles (pso_gpl.inl), only for windows with new pipelines.
        log_gpl_window(secs);
        // Compute pipelines built at a dispatch on the game's thread vs ahead of it in the background.
        {
            static uint64_t s_disp = 0, s_disp_ns = 0, s_pre = 0, s_pre_used = 0;
            const uint64_t disp = g_cs_dispatch_compiles.load(std::memory_order_relaxed);
            const uint64_t disp_ns = g_cs_dispatch_compile_ns.load(std::memory_order_relaxed);
            const uint64_t pre = g_cs_precompiled.load(std::memory_order_relaxed);
            const uint64_t pre_used = g_cs_precompiled_used.load(std::memory_order_relaxed);
            if (disp != s_disp || pre != s_pre || pre_used != s_pre_used) {
                CYP_LOGI(kTag, "Compute pipelines %.1fs: %llu built at their first dispatch (%.0f ms on the game's "
                         "threads), %llu built ahead in the background, %llu of those found by a dispatch",
                         secs, static_cast<unsigned long long>(disp - s_disp), static_cast<double>(disp_ns - s_disp_ns) * 1e-6,
                         static_cast<unsigned long long>(pre - s_pre), static_cast<unsigned long long>(pre_used - s_pre_used));
            }
            s_disp = disp, s_disp_ns = disp_ns, s_pre = pre, s_pre_used = pre_used;
        }
        // Who holds that memory, once a minute and off this thread (the present path): reading /proc/self/smaps
        // takes tens of milliseconds here.
        static uint32_t s_owner_tick = 0;
        if (s_owner_tick++ % 6 == 0) std::thread(darwin_log_memory_owners).detach();
        s_prev_tlv = tlv.slow_calls;
        s_prev_big_n = big_n;
        s_prev_big_bytes = big_bytes;
        // Mach semaphores (the lookup is lock-free since 0.1.96) and the QoS classes the game set (B4).
        static uint64_t s_prev_ts[6]{};
        uint64_t ts[6]{};
        darwin_thread_stats(ts);
        CYP_LOGI(kTag, "Darwin threads %.1fs: Mach semaphore_signal %.1f/frame, semaphore_wait %.1f/frame (%llu "
                 "created) | QoS requests %llu (run): %llu mapped to nice, %llu refused",
                 secs, static_cast<double>(ts[0] - s_prev_ts[0]) / static_cast<double>(df),
                 static_cast<double>(ts[1] - s_prev_ts[1]) / static_cast<double>(df),
                 static_cast<unsigned long long>(ts[2]), static_cast<unsigned long long>(ts[3]),
                 static_cast<unsigned long long>(ts[4]), static_cast<unsigned long long>(ts[5]));
        std::memcpy(s_prev_ts, ts, sizeof(ts));
        // Commits that found the queue mutex taken (by another submit or by the present) (B1). An exclusive commit
        // holds every recording thread back meanwhile; a commit in recording mode (2026-11-30) only the other commits
        // (g_submit_mtx).
        static uint64_t s_prev_qn = 0, s_prev_qns = 0;
        const uint64_t qn = g_stat_qlock_waits.load(std::memory_order_relaxed);
        const uint64_t qns = g_stat_qlock_wait_ns.load(std::memory_order_relaxed);
        CYP_LOGI(kTag, "Queue lock %.1fs: commits waited for it %llu x, %.2f ms/frame in total, longest %.1f ms",
                 secs, static_cast<unsigned long long>(qn - s_prev_qn),
                 static_cast<double>(qns - s_prev_qns) * 1e-6 / static_cast<double>(df),
                 static_cast<double>(g_stat_qlock_wait_max_ns.exchange(0, std::memory_order_relaxed)) * 1e-6);
        s_prev_qn = qn;
        s_prev_qns = qns;
    }
    prev = cur;
}
