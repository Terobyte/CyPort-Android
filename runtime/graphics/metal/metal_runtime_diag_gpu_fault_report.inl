// GPU address of the indirect arguments of a dispatchIndirect breadcrumb (0 = none), guarded by g_trace_mtx.
// Every MTLBuffer is host-mapped, so a hang dump can show the group counts the GPU actually read.
std::array<uint64_t, kBcSlots> g_bc_indirect_addr{};
std::string describe_indirect_args(uint64_t addr);  // defined with the buffer-range registry
void log_53f4_slot_at_fault();                       // defined with the bindless slot diagnostics

// True when `cb` records breadcrumbs (callers skip building the description and the pre-breadcrumb barrier otherwise).
bool bc_wanted(const CypMTLCommandBuffer* cb) {
    return g_breadcrumb_buf.buffer != VK_NULL_HANDLE && cb && cb->profiled &&
           (g_bc_forensic || g_ts_pool != VK_NULL_HANDLE);
}

// Caller holds g_vk_cmd_mtx. In forensic mode it has recorded a barrier ordering the previous work before TRANSFER
// (bc_barrier_needed()). `owner` is the CypMTLCommandBuffer that `cmd` belongs to (the key trace_submit uses).
// `draws`: a render pass's per-draw breadcrumbs (taken; null for other units).
uint32_t breadcrumb(const void* owner, VkCommandBuffer cmd, std::string desc, uint64_t indirect_addr = 0,
                    std::vector<uint32_t>* draws = nullptr) {
    if (cmd == VK_NULL_HANDLE || !bc_wanted(static_cast<const CypMTLCommandBuffer*>(owner))) return 0;
    uint32_t seq = g_bc_seq.fetch_add(1, std::memory_order_relaxed) + 1;
    if (seq == 0) seq = g_bc_seq.fetch_add(1, std::memory_order_relaxed) + 1;  // 0 means "never written"
    {
        std::lock_guard lock(g_trace_mtx);
        g_bc_desc[seq % kBcSlots] = std::move(desc);
        g_bc_indirect_addr[seq % kBcSlots] = indirect_addr;
        g_cb_bc[owner].push_back(seq);
        if (draws) {
            g_bc_pass_draws[seq % kBcSlots] = std::move(*draws);
        } else if (g_draw_bc_on) {
            g_bc_pass_draws[seq % kBcSlots].clear();  // the slot's previous owner was another unit
        }
    }
    if (g_bc_forensic) {
        vkCmdFillBuffer(cmd, g_breadcrumb_buf.buffer, static_cast<VkDeviceSize>(seq % kBcSlots) * 4, 4, seq);
    }
    if (g_ts_pool != VK_NULL_HANDLE) {
        vkCmdResetQueryPool(cmd, g_ts_pool, seq % kBcSlots, 1);
        vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, g_ts_pool, seq % kBcSlots);
    }
    return seq;
}

// Splits a breadcrumb description into its pipeline tags: "cs:<hash12>[(stub)]" or
// "vs:<hash12>[(stub)]+fs:<hash12>[(stub)]" (trace_fn_tag format; "-" for a missing stage).
std::vector<std::string> breadcrumb_shader_tokens(const std::string& d) {
    std::vector<std::string> out;
    size_t pos = 0;
    while (pos < d.size()) {
        size_t end = d.find(' ', pos);
        if (end == std::string::npos) end = d.size();
        const std::string tok = d.substr(pos, end - pos);
        if (tok.rfind("cs:", 0) == 0 || tok.rfind("vs:", 0) == 0) out.push_back(tok);
        pos = end + 1;
    }
    return out;
}

// One stage tag "<st>:<hash12>" if the token names a real (non-stub) shader of that stage, else "".
std::string breadcrumb_stage_tag(const std::string& tok, const char* stage) {
    const size_t p = tok.find(stage);
    if (p == std::string::npos || tok.size() < p + 15) return {};
    if (tok.compare(p + 15, 6, "(stub)") == 0) return {};
    return tok.substr(p, 15);
}

// Set once a suspect was picked while the GPU was still stuck (5 s watchdog). The DEVICE_LOST dump that usually
// follows seconds later sees a window of newer submissions that never started and must not blame those.
std::atomic<bool> g_bc_hang_dumped{false};

// DEVICE_LOST, after the fault-pointer scan (scan_buffers_for_fault_pointers): `hit` is the GPU address of a qword in
// game memory that holds the faulting pointer. Names the newest recorded draws (per-draw records: g_draw_bc_record_only
// on Mali) whose bound vertex / fragment buffer covered `hit` within kWindow bytes from the address the shader got: the
// shader of such a draw read that buffer, and `+offset` is the field it read the pointer from (an argument buffer
// slot). Argument-buffer rings are reused, so only the newest users can have read the value that is there now. Caller
// holds no lock (takes g_draw_bc_mtx).
void name_draws_holding(uint64_t hit) {
    if (!g_draw_bc_info) return;
    constexpr uint64_t kWindow = 0x1000;
    struct Match {
        uint32_t seq;
        uint8_t stage, slot;
        uint64_t off;
    };
    std::vector<Match> m;
    std::lock_guard dlock(g_draw_bc_mtx);
    const uint32_t issued = g_draw_bc_seq.load(std::memory_order_relaxed);
    for (uint32_t k = 0; k < kDrawBcSlots && k < issued; ++k) {
        const uint32_t s = issued - k;  // newest first
        const DrawBcInfo& in = (*g_draw_bc_info)[s % kDrawBcSlots];
        for (const DrawBcBuf& b : in.bufs) {
            if (b.addr && hit >= b.addr && hit - b.addr < kWindow) m.push_back({s, b.stage, b.slot, hit - b.addr});
        }
        if (m.size() >= 4) break;
    }
    if (m.empty()) {
        CYP_LOGE("CYP_MTL", "    0x%llx: no recorded draw (last %u) was given a buffer covering it",
                 static_cast<unsigned long long>(hit), std::min(issued, kDrawBcSlots));
        return;
    }
    for (const Match& x : m) {
        const DrawBcInfo& in = (*g_draw_bc_info)[x.seq % kDrawBcSlots];
        CYP_LOGE("CYP_MTL", "    0x%llx = %s buffer(%u) +0x%llx of draw #%u (frame %llu, %u draws before the newest): %s",
                 static_cast<unsigned long long>(hit), x.stage ? "fragment" : "vertex", x.slot,
                 static_cast<unsigned long long>(x.off), x.seq, static_cast<unsigned long long>(in.frame),
                 issued - x.seq, in.desc.c_str());
    }
}

// Per-draw breadcrumbs of the suspect render pass `pass_seq` (caller holds g_trace_mtx): which draw did not finish,
// and the buffers that draw and the next one were given.
void dump_pass_draws(uint32_t pass_seq) {
    if (g_draw_bc_record_only && g_draw_bc_info) {
        // Mali: no GPU marker, so no "first unfinished draw"; list how many draws the pass had and its distinct draw
        // descriptions (pipelines), so name_draws_holding's results can be matched to this pass.
        const std::vector<uint32_t>& draws = g_bc_pass_draws[pass_seq % kBcSlots];
        CYP_LOGE("CYP_MTL", "  per-draw records of #%u (CPU only, no GPU marker on this driver): %zu draws", pass_seq,
                 draws.size());
        std::lock_guard dlock(g_draw_bc_mtx);
        std::vector<std::string> seen;
        for (size_t k = 0; k < draws.size() && seen.size() < 24; ++k) {
            const DrawBcInfo& in = (*g_draw_bc_info)[draws[k] % kDrawBcSlots];
            const std::string key = in.desc.substr(0, in.desc.find(" count="));
            if (std::find(seen.begin(), seen.end(), key) != seen.end()) continue;
            seen.push_back(key);
            CYP_LOGE("CYP_MTL", "    draw %zu (#%u): %s", k + 1, draws[k], in.desc.c_str());
        }
        return;
    }
    if (!g_draw_bc_on || !g_draw_bc_buf.mapped || !g_draw_bc_info) return;
    const std::vector<uint32_t>& draws = g_bc_pass_draws[pass_seq % kBcSlots];
    if (draws.empty()) {
        CYP_LOGE("CYP_MTL", "  per-draw breadcrumbs: none recorded for #%u", pass_seq);
        return;
    }
    const auto* slots = static_cast<const uint32_t*>(g_draw_bc_buf.mapped);
    const uint32_t issued = g_draw_bc_seq.load(std::memory_order_relaxed);
    auto landed = [&](uint32_t s) {
        return issued - s >= kDrawBcSlots || __atomic_load_n(&slots[s % kDrawBcSlots], __ATOMIC_ACQUIRE) == s;
    };
    size_t done = 0, first_open = draws.size();
    for (size_t k = 0; k < draws.size(); ++k) {
        if (landed(draws[k])) {
            ++done;
        } else if (first_open == draws.size()) {
            first_open = k;
        }
    }
    CYP_LOGE("CYP_MTL", "  per-draw breadcrumbs of #%u: %zu draws, %zu finished", pass_seq, draws.size(), done);
    if (first_open == draws.size()) {
        CYP_LOGE("CYP_MTL", "  every draw of the pass finished: the fault is in the end of the pass (attachment store, "
                 "layout change) or in work overlapping it");
        return;
    }
    std::lock_guard dlock(g_draw_bc_mtx);
    const size_t from = first_open > 3 ? first_open - 3 : 0;
    const size_t to = std::min(draws.size(), first_open + 4);
    for (size_t k = from; k < to; ++k) {
        const uint32_t s = draws[k];
        const DrawBcInfo& in = (*g_draw_bc_info)[s % kDrawBcSlots];
        CYP_LOGE("CYP_MTL", "  %s draw %zu of %zu (#%u, frame %llu): %s",
                 k == first_open ? "FIRST UNFINISHED" : (landed(s) ? "finished        " : "not finished    "), k + 1,
                 draws.size(), s, static_cast<unsigned long long>(in.frame), in.desc.c_str());
        if (k < first_open || k > first_open + 1) continue;  // buffers: the first unfinished draw and the one after it
        if (in.ib_type_bytes) {
            CYP_LOGE("CYP_MTL", "      index buffer: %s",
                     describe_index_range(in.ib_base, in.ib_off, in.ib_count, in.ib_type_bytes, in.base_vertex).c_str());
        }
        for (const DrawBcBuf& b : in.bufs) {
            CYP_LOGE("CYP_MTL", "      %s buffer(%u): %s", b.stage ? "fragment" : "vertex", b.slot,
                     describe_draw_buffer(b.base, b.addr).c_str());
        }
    }
}

void dump_breadcrumbs(bool from_hang_watchdog = false) {
    if (!g_breadcrumb_buf.mapped) return;
    if (!g_bc_forensic) {
        CYP_LOGW(kTag, "GPU breadcrumbs are off: no faulting-unit report. Turn on the launcher's Debug -> \"GPU "
                       "breadcrumbs\" (or just start the game again: the next run records them once) and reproduce.");
        return;
    }
    const auto* slots = static_cast<const uint32_t*>(g_breadcrumb_buf.mapped);
    const uint32_t issued = g_bc_seq.load(std::memory_order_relaxed);
    // A slot is reused kBcSlots breadcrumbs later; anything that old is treated as completed.
    auto landed = [&](uint32_t s) {
        return issued - s >= kBcSlots || __atomic_load_n(&slots[s % kBcSlots], __ATOMIC_ACQUIRE) == s;
    };
    std::lock_guard lock(g_trace_mtx);
    const uint64_t total = g_recent_submit_seq;
    const uint64_t n = std::min<uint64_t>(total, g_submit_bc.size());
    const SubmittedBreadcrumbs* sus_sb = nullptr;
    size_t sus_idx = 0;
    uint64_t complete_cbs = 0, untouched_cbs = 0, partial_cbs = 0;
    for (uint64_t i = total - n; i < total; ++i) {
        const SubmittedBreadcrumbs& sb = g_submit_bc[i % g_submit_bc.size()];
        if (sb.seqs.empty()) continue;
        size_t done = 0, first_open = sb.seqs.size();
        for (size_t k = 0; k < sb.seqs.size(); ++k) {
            if (landed(sb.seqs[k])) {
                ++done;
            } else if (first_open == sb.seqs.size()) {
                first_open = k;
            }
        }
        if (done == sb.seqs.size()) {
            ++complete_cbs;
        } else if (done == 0) {
            ++untouched_cbs;
        } else {
            ++partial_cbs;
        }
        if (!sus_sb && first_open < sb.seqs.size()) {
            sus_sb = &sb;
            sus_idx = first_open;
        }
    }
    CYP_LOGE("CYP_MTL", "GPU breadcrumbs%s (%u recorded): of the last %llu submitted command buffers with breadcrumbs, "
             "%llu completed, %llu partially, %llu not started", from_hang_watchdog ? " [GPU stuck for 5 s]" : "", issued,
             static_cast<unsigned long long>(n), static_cast<unsigned long long>(complete_cbs),
             static_cast<unsigned long long>(partial_cbs), static_cast<unsigned long long>(untouched_cbs));
    // Nothing in the window started: the stuck work was submitted before it (the queue executes in order), so
    // the first unit of the window is not the culprit.
    const bool window_untouched = complete_cbs == 0 && partial_cbs == 0;
    if (!sus_sb) {
        CYP_LOGE("CYP_MTL", "  every breadcrumb of the last %llu submissions landed: the fault is in work without "
                 "breadcrumbs (blit/copy/present) or in an older submission", static_cast<unsigned long long>(n));
        return;
    }
    const auto& seqs = sus_sb->seqs;
    CYP_LOGE("CYP_MTL", "  first unfinished work is in command buffer #%llu (frame %llu), unit %zu of %zu:",
             static_cast<unsigned long long>(sus_sb->submit_no), static_cast<unsigned long long>(sus_sb->frame),
             sus_idx + 1, seqs.size());
    const size_t from = sus_idx > 2 ? sus_idx - 2 : 0;
    const size_t to = std::min(seqs.size(), sus_idx + 6);
    for (size_t k = from; k < to; ++k) {
        const uint32_t s = seqs[k];
        const uint64_t ia = g_bc_indirect_addr[s % kBcSlots];
        CYP_LOGE("CYP_MTL", "  %s #%u: %s%s", k == sus_idx ? "SUSPECT  " : (landed(s) ? "completed" : "pending  "), s,
                 g_bc_desc[s % kBcSlots].c_str(), ia ? (" " + describe_indirect_args(ia)).c_str() : "");
    }
    if (g_bc_desc[seqs[sus_idx] % kBcSlots].rfind("render pass", 0) == 0) {
        dump_pass_draws(seqs[sus_idx]);
    } else if (g_draw_bc_on && sus_idx + 1 < seqs.size() &&
               g_bc_desc[seqs[sus_idx + 1] % kBcSlots].rfind("render pass", 0) == 0) {
        dump_pass_draws(seqs[sus_idx + 1]);  // a pass right after an unfinished non-draw unit
    }
    if (window_untouched) {
        CYP_LOGE("CYP_MTL", "  none of these %llu command buffers started: the stuck work is older than the breadcrumb "
                 "window%s; nothing auto-disabled", static_cast<unsigned long long>(n),
                 g_bc_hang_dumped.load() ? " (see the [GPU stuck for 5 s] dump above)" : "");
        return;
    }
    if (!from_hang_watchdog && g_bc_hang_dumped.load()) {
        CYP_LOGE("CYP_MTL", "  a suspect was already picked while the GPU was stuck (dump above): nothing auto-disabled");
        return;
    }
    if (from_hang_watchdog) g_bc_hang_dumped.store(true);

    // Pick the culprit to disable on the next launch. Work that binds no shader (a clear-only render pass)
    // cannot fault by itself: the GPU overlaps consecutive passes, so blame the next unfinished unit of the
    // same command buffer that does run shaders.
    // Acceleration-structure work ("accel ...", rt::accel_unit_locked) is the exception: the driver builds, refits and
    // copies structures with compute shaders of its own, and that is where DD-Turnip v1.0.0 lost the device
    // (docs/workarounds.md, section 23). A stub of the game's next shader would not help and would break its picture.
    size_t pick = seqs.size();
    std::vector<std::string> toks;
    for (size_t k = sus_idx; k < seqs.size() && k < sus_idx + 8; ++k) {
        if (k != sus_idx && landed(seqs[k])) continue;
        if (g_bc_desc[seqs[k] % kBcSlots].rfind("accel ", 0) == 0) {
            CYP_LOGE("CYP_MTL", "  #%u is the driver's own acceleration-structure work: no game shader to blame, "
                     "nothing auto-disabled", seqs[k]);
            return;
        }
        toks = breadcrumb_shader_tokens(g_bc_desc[seqs[k] % kBcSlots]);
        if (!toks.empty()) {
            pick = k;
            break;
        }
    }
    if (pick == seqs.size()) {
        CYP_LOGE("CYP_MTL", "  no shader-running work near the suspect: nothing auto-disabled");
        return;
    }
    const std::string& d = g_bc_desc[seqs[pick] % kBcSlots];
    if (pick != sus_idx) {
        CYP_LOGE("CYP_MTL", "  suspect #%u runs no shaders; blaming the next unfinished unit #%u instead", seqs[sus_idx],
                 seqs[pick]);
    }
    // A dispatch names exactly one shader. A render pass is only auto-disabled when it binds one PSO:
    // its fragment shader first, its vertex shader if the fragment shader is already a stub.
    std::string tag;
    if (toks.size() != 1) {
        CYP_LOGE("CYP_MTL", "  #%u binds %zu pipelines: not auto-disabled (see the tags above)", seqs[pick], toks.size());
        return;
    }
    if (d.rfind("dispatch", 0) == 0) {
        tag = breadcrumb_stage_tag(toks[0], "cs:");
    } else {
        tag = breadcrumb_stage_tag(toks[0], "fs:");
        if (tag.empty()) tag = breadcrumb_stage_tag(toks[0], "vs:");
    }
    if (tag.empty()) {
        CYP_LOGE("CYP_MTL", "  #%u already runs only stubs: nothing left to disable", seqs[pick]);
        return;
    }
    if (tag == "cs:53f4e96f7f11") log_53f4_slot_at_fault();
    const uint32_t strikes = record_gpu_fault_shader(tag, "breadcrumb #" + std::to_string(seqs[pick]) + ": " + d);
    if (strikes >= kGpuFaultStrikes) {
        CYP_LOGE("CYP_MTL", "Shader %s blamed for GPU fault #%u with this driver: it runs as a STUB from the next "
                 "launch, the picture will be incomplete (list: shader_cache/v<N>/gpu_faults.txt, kept across "
                 "versions; the launcher resets it)", tag.c_str(), strikes);
    } else if (strikes != 0) {
        CYP_LOGE("CYP_MTL", "Shader %s blamed for GPU fault #%u with this driver: it still runs for real on the next "
                 "launch, a stub after %u (list: shader_cache/v<N>/gpu_faults.txt)", tag.c_str(), strikes,
                 kGpuFaultStrikes);
    }
}

void dump_recent_submits() {
    std::lock_guard lock(g_trace_mtx);
    const size_t n = std::min<uint64_t>(g_recent_submit_seq, g_recent_submits.size());
    CYP_LOGE("CYP_MTL", "Last %zu submitted command buffers before the failure (oldest first):", n);
    for (uint64_t i = g_recent_submit_seq - n; i < g_recent_submit_seq; ++i) {
        const std::string& s = g_recent_submits[i % g_recent_submits.size()];
        for (size_t off = 0; off < s.size(); off += 1800) {
            CYP_LOGE("CYP_MTL", "  %s%s", off ? "... " : "", s.substr(off, 1800).c_str());
        }
    }
}
