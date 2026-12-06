// metal_runtime.cpp, part: presentDrawable:, commit and present pacing.
// presentDrawable:, low_latency, commit (R1 step 2.4), game_fg_pacing, fg_pacer, in_flight,
// present_after_commit and the per-present log.
// Included by metal_runtime.cpp inside its anonymous namespace, at this point of the file: one translation unit,
// so everything above in metal_runtime.cpp and its earlier parts is visible here (docs/runtime-audit.md,
// phase 5: split without changing the compiled code).

void cb_present_drawable(CypMTLCommandBuffer* cb, objc::SEL, CypCAMetalDrawable* drw) {
    if (!cb || !drw) return;
    ExclusiveRec lock(g_vk_cmd_mtx, kExPresentDrawable);  // the drawable's acquire semaphore and swapchain image state
    if (cb->pending_present && cb->pending_present != drw) g_stat_present_replaced.fetch_add(1, std::memory_order_relaxed);
    cb->pending_present = drw;
    cb_queue_present(cb, drw);
    CypMTLTexture* tex = drw->texture;
    if (drw->composite) {
        // The composite copy (recorded at commit) is this drawable's only swapchain write.
        if (!drw->acquire_taken && drw->acquire_sem != VK_NULL_HANDLE) {
            if (cb->acquire_sem == VK_NULL_HANDLE) {
                cb->acquire_sem = drw->acquire_sem;
                drw->acquire_taken = true;
            } else {
                CYP_LOGW(kTag, "presentDrawable: cmdbuf %p already waits on another acquire semaphore (image %u)",
                         static_cast<void*>(cb), drw->image_index);
            }
        }
        return;
    }
    // Only take the acquire semaphore if no earlier command buffer already waited on it.
    if (tex && tex->pending_acquire_sem != VK_NULL_HANDLE) {
        if (cb->acquire_sem == VK_NULL_HANDLE) {
            cb->acquire_sem = tex->pending_acquire_sem;
            tex->pending_acquire_sem = VK_NULL_HANDLE;
        } else if (cb->acquire_sem != tex->pending_acquire_sem) {
            CYP_LOGW(kTag, "presentDrawable: cmdbuf %p already waits on another acquire semaphore (image %u)",
                     static_cast<void*>(cb), drw->image_index);
        }
    }
}
// Present of a committed command buffer, run after g_vk_cmd_mtx is released (vkQueuePresentKHR can block in the
// Android BufferQueue, and the frame pacing / statistics logging that follows reads /proc).
// The drawable's fields are copied under the lock: the completion thread may release the drawable meanwhile.
struct PendingPresent {
    bool active = false;
    uint32_t image_index = 0;
    uint64_t swap_gen = 0;
    VkSemaphore wait_sem = VK_NULL_HANDLE;  // render_done_sem: destroyed only after the present call (see below)
    uint64_t submit_seq = 0;
    // Frame generation: swapchain images with the generated frames, presented before the frame itself.
    uint32_t gen_count = 0;
    uint32_t gen_image[fg_present::kMaxGen]{};
    VkSemaphore gen_sem[fg_present::kMaxGen]{};
    // Event values the present must wait for (present gate, 0.1.242); its events are retained here and released by
    // present_after_commit or by the present thread after the hold.
    PresentGate gate;
};
void present_after_commit(const PendingPresent& pp);

// Low latency without frame generation (0.1.169; since 0.1.198 a launcher / in-game setting, set_low_latency, off by
// default - up to 0.1.197 on unless the marker file cyport_no_low_latency existed). in_flight keeps the game at most one frame ahead of the GPU, yet log 125839
// (no frame generation, GPU-bound, 45 ms per frame) had every frame committed 50 ms before it was on screen while the
// committing thread waited only 7-10 ms for the frame before: the work of frame N queued behind frame N-1 while N was
// still being recorded, so each frame started - and read its input - about a GPU frame before the GPU could begin it.
// Now the committing thread, after that wait, sleeps so that the first command buffer of the next frame reaches the
// GPU about kMarginNs before the GPU runs out of work. The delay is learned frame by frame:
// queue = (GPU finished frame N-1) - (first command buffer of frame N submitted); positive: that work waited, the next
// frame may start later; negative: the GPU sat idle, start sooner.
// 0.1.173: the queue of the FIRST command buffer is not enough. Log 154338 (0.1.172, no frame generation, CPU-bound
// under the perf trace): GPU busy 57 %, yet the delay grew to 21 ms on average (max 38) and fps fell from ~20 to
// 15-17: the game committed a small command buffer at the start of each frame, which did wait behind the frame
// before, but the bulk of the frame came much later and the GPU then idled. Now the GPU idle time between the ends
// of two frames (wall time minus GPU busy time, smoothed) is measured as well; once it exceeds kStarveNs per frame
// the delay is cut by that much instead of being raised: the delay can only stay where the GPU never runs dry.
namespace low_latency {
constexpr int64_t kStarveNs = 2'000'000;
constexpr int64_t kMarginNs = 3'000'000;
constexpr int64_t kMaxDelayNs = 50'000'000;
constexpr int64_t kGapNs = 250'000'000;
std::atomic<bool> g_on{false};

// The first command buffer committed after a present, keyed by that present's submission (written under g_submit_mtx
// in submission order -- under the exclusive recording lock until 2026-11-30 --, read by the committing thread of the
// next present).
std::atomic<uint64_t> g_await_after{0};
struct FirstSubmit {
    std::atomic<uint64_t> after{0};
    std::atomic<int64_t> ns{0};
};
FirstSubmit g_first[4];

// Called by every commit with its submission number (cb_number_locked), in submission order.
void note_commit(uint64_t seq, int64_t submit_ns, bool presents) CYP_REQUIRES(g_submit_mtx) {
    if (presents) {
        g_await_after.store(seq, std::memory_order_relaxed);
        return;
    }
    uint64_t after = g_await_after.load(std::memory_order_relaxed);
    if (after == 0 || !g_await_after.compare_exchange_strong(after, 0, std::memory_order_relaxed)) return;
    FirstSubmit& f = g_first[after % 4];
    f.ns.store(submit_ns, std::memory_order_relaxed);
    f.after.store(after, std::memory_order_release);
}

std::mutex g_mtx;
int64_t g_delay_ns CYP_GUARDED_BY(g_mtx) = 0;
int64_t g_last_ns CYP_GUARDED_BY(g_mtx) = 0;
// GPU idle per frame: the previous frame's GPU end and the busy counter at that call, and the smoothed idle time.
int64_t g_done_last CYP_GUARDED_BY(g_mtx) = 0, g_busy_last CYP_GUARDED_BY(g_mtx) = 0;
int64_t g_starve_ema CYP_GUARDED_BY(g_mtx) = 0;
// Statistics for the "Present" log line.
uint64_t g_frames CYP_GUARDED_BY(g_mtx) = 0, g_measured CYP_GUARDED_BY(g_mtx) = 0, g_idle CYP_GUARDED_BY(g_mtx) = 0;
uint64_t g_starved CYP_GUARDED_BY(g_mtx) = 0;
double g_sleep_sum_ms CYP_GUARDED_BY(g_mtx) = 0.0, g_sleep_max_ms CYP_GUARDED_BY(g_mtx) = 0.0;
double g_queue_sum_ms CYP_GUARDED_BY(g_mtx) = 0.0, g_idle_sum_ms CYP_GUARDED_BY(g_mtx) = 0.0;
double g_starve_sum_ms CYP_GUARDED_BY(g_mtx) = 0.0;

// How long the committing thread of an ordinary present should sleep before the game starts its next frame.
// `prev_present_seq`: the submission of the frame before (already finished on the GPU when this is called).
int64_t frame_start_delay(uint64_t prev_present_seq) {
    if (!g_on.load(std::memory_order_relaxed)) return 0;
    const int64_t now = mono_now_ns();
    int64_t first = 0;
    if (prev_present_seq != 0) {
        const FirstSubmit& f = g_first[prev_present_seq % 4];
        if (f.after.load(std::memory_order_acquire) == prev_present_seq) first = f.ns.load(std::memory_order_relaxed);
    }
    const int64_t done_prev = prev_present_seq ? gpu_done_ns(prev_present_seq) : 0;
    const int64_t busy = static_cast<int64_t>(g_stat_gpu_busy_ns.load(std::memory_order_relaxed));
    std::lock_guard lk(g_mtx);
    if (g_last_ns == 0 || now - g_last_ns > kGapNs) {  // first frame, loading, background: start from no delay
        g_last_ns = now;
        g_delay_ns = 0;
        g_done_last = done_prev;
        g_busy_last = busy;
        g_starve_ema = 0;
        return 0;
    }
    g_last_ns = now;
    ++g_frames;
    if (done_prev != 0 && g_done_last != 0 && done_prev > g_done_last) {
        // Between the GPU ends of two frames: whatever of that span the GPU was not busy, it waited for us.
        const int64_t idle = std::max<int64_t>(0, (done_prev - g_done_last) - (busy - g_busy_last));
        g_starve_ema = (3 * g_starve_ema + idle) / 4;
        g_starve_sum_ms += static_cast<double>(idle) / 1e6;
    }
    if (done_prev != 0) {
        g_done_last = done_prev;
        g_busy_last = busy;
    }
    if (g_starve_ema > kStarveNs) {
        // The GPU runs dry: the frame is limited by the CPU (or by this delay). Start sooner.
        g_delay_ns = std::max<int64_t>(0, g_delay_ns - g_starve_ema);
        ++g_starved;
    } else if (first != 0 && done_prev != 0) {
        const int64_t queue = done_prev - first;
        g_delay_ns = std::clamp<int64_t>(g_delay_ns + (queue - kMarginNs) / 2, 0, kMaxDelayNs);
        ++g_measured;
        g_queue_sum_ms += static_cast<double>(std::max<int64_t>(queue, 0)) / 1e6;
        if (queue < 0) {
            ++g_idle;
            g_idle_sum_ms += static_cast<double>(-queue) / 1e6;
        }
    }
    const double ms = static_cast<double>(g_delay_ns) / 1e6;
    g_sleep_sum_ms += ms;
    g_sleep_max_ms = std::max(g_sleep_max_ms, ms);
    return g_delay_ns;
}

// Appends this window's numbers to the "Present" log line and starts a new window.
std::string take_stats() {
    std::lock_guard lk(g_mtx);
    char buf[448];
    if (!g_on.load(std::memory_order_relaxed)) {
        std::snprintf(buf, sizeof(buf), " | low latency off");
    } else {
        const double n = g_frames ? static_cast<double>(g_frames) : 1.0;
        const double m = g_measured ? static_cast<double>(g_measured) : 1.0;
        std::snprintf(buf, sizeof(buf),
                      " | low latency: next frame started later by avg %.1f max %.1f ms, its first GPU work queued "
                      "behind the frame before avg %.1f ms, GPU idle waiting for it in %llu of %llu frames (avg %.1f ms); "
                      "GPU idle between frame ends avg %.1f ms, %llu of %llu frames with the GPU running dry (delay cut)",
                      g_sleep_sum_ms / n, g_sleep_max_ms, g_queue_sum_ms / m, static_cast<unsigned long long>(g_idle),
                      static_cast<unsigned long long>(g_measured), g_idle ? g_idle_sum_ms / static_cast<double>(g_idle) : 0.0,
                      g_starve_sum_ms / n, static_cast<unsigned long long>(g_starved),
                      static_cast<unsigned long long>(g_frames));
    }
    g_frames = g_measured = g_idle = g_starved = 0;
    g_sleep_sum_ms = g_sleep_max_ms = g_queue_sum_ms = g_idle_sum_ms = g_starve_sum_ms = 0.0;
    return buf;
}
}  // namespace low_latency

// --- Commit (R1 step 2.4, 2026-11-30; docs/runtime-audit.md) ----------------------------------------------------
// Until then every commit held g_vk_cmd_mtx exclusively (47.6 of the 58-132 exclusive acquisitions per frame in
// 0.1.223). Now:
//   * a commit that presents, touched the swapchain (a render pass into a swapchain image, an acquire semaphore to
//     wait on), carries generated frames, runs while the frame probe records its frame, or runs in legacy lock mode
//     still holds g_vk_cmd_mtx exclusively: it records the present's swapchain work (composite, frame generation,
//     layout barrier, flash probe), which reads and sets state that only exclusive sections touch;
//   * every other commit holds only its own command buffer in recording mode (RecGuard: g_vk_cmd_mtx shared + the
//     buffer's rec_mtx) and ends its recording there, in parallel with other threads' recording and commits.
// Both then take g_submit_mtx (SubmitLock) for everything whose order matters: the submission number, the event-order
// check, the low-latency and frame-probe bookkeeping, the init batch flush, trace / GPU timing, the vkQueueSubmit calls
// (prior chunks, then the buffer) and the hand-over to the completion thread, so submission number order == queue
// order == completion order. The exclusive path takes g_submit_mtx right away (as before, the number is assigned
// first); the recording-mode path ends its recording before it, so other commits wait only for submissions.
// The reaping of finished command buffers and released resources runs after every lock is dropped (M4; inside the
// exclusive section in legacy lock mode, as up to then).
bool commit_needs_exclusive(const CypMTLCommandBuffer* cb, const fg_present::Frame& fg_frame) {
    return legacy_recording_lock() || cb->pending_present != nullptr || cb->swap_passes > 0 ||
           cb->swapchain_transitioned || cb->acquire_sem != VK_NULL_HANDLE || fg_frame.count > 0 ||
           frame_probe::active();
}
void cb_commit_locked(CypMTLCommandBuffer* cb, PendingPresent& pp, fg_present::Frame& fg_frame,
                      const RecOrExclusive& lock) CYP_REQUIRES_SHARED(g_vk_cmd_mtx);

void cb_commit(CypMTLCommandBuffer* cb, objc::SEL) {
    if (!cb || !g_vk || cb->committed) return;
    cb->committed = true;
    cb->commit_call_ns = mono_now_ns();
    cb->commit_tid = static_cast<int32_t>(gettid());
    cb->lock_wait_at_commit_ns = stage0::rec_lock_wait_ns();
    cb->presents = cb->pending_present != nullptr;
    PendingPresent pp;
    // Frame generation: what the engine plans for this frame and a swapchain image per generated frame. Before the
    // recording lock, because the wait for an image can take a display refresh.
    fg_present::Frame fg_frame;
    fg_present::plan(cb, fg_frame);
    cb->commit_unlocked_ns = mono_now_ns();
    const bool legacy = legacy_recording_lock();
    const bool exclusive = legacy || commit_needs_exclusive(cb, fg_frame);
    hot_add(exclusive ? kHotCommitExclusive : kHotCommitShared);
    {
        RecOrExclusive lock(cb, exclusive, kExCommit);
        cb_commit_locked(cb, pp, fg_frame, lock);
        if (legacy) {  // MetalDebugOptions::legacy_recording_lock: inside the exclusive section, as up to 2026-11-30
            reap_completed_cmds();
            reap_released_resources();
        }
    }
    // The command buffer has its submission number (g_last_submitted_seq >= it): its args ring chunks may now get
    // their retire tickets fixed (R3).
    args_release_refs(cb);
    if (!legacy) {
        reap_completed_cmds();
        reap_released_resources();
    }
    if (pp.active) present_after_commit(pp);
}

// Submission number and the bookkeeping that must follow submission order (first part of the g_submit_mtx section).
void cb_number_locked(CypMTLCommandBuffer* cb) CYP_REQUIRES(g_submit_mtx) {
    cb->submit_seq = ++g_next_submit_seq;
    g_last_submitted_seq.store(cb->submit_seq, std::memory_order_relaxed);
    ev_order::on_commit(cb, cb->submit_seq);
    cb->submit_ns = mono_now_ns();
    low_latency::note_commit(cb->submit_seq, cb->submit_ns, cb->pending_present != nullptr);
    frame_probe::on_commit(cb);
    cb->status.store(2, std::memory_order_release);  // MTLCommandBufferStatusCommitted
}

void cb_submit_locked(CypMTLCommandBuffer* cb, PendingPresent& pp, fg_present::Frame& fg_frame)
    CYP_REQUIRES(g_submit_mtx);
void cb_record_present_locked(CypMTLCommandBuffer* cb, fg_present::Frame& fg_frame) CYP_REQUIRES(g_vk_cmd_mtx);

void cb_commit_locked(CypMTLCommandBuffer* cb, PendingPresent& pp, fg_present::Frame& fg_frame,
                      const RecOrExclusive& lock) CYP_REQUIRES_SHARED(g_vk_cmd_mtx) {
    if (!lock.exclusive()) {
        // Recording mode: only this command buffer (commit_needs_exclusive said it has no swapchain work).
        if (cb->cmd != VK_NULL_HANDLE) {
            flush_compute_writes_locked(cb);  // host reads / later command buffers see the last dispatches
            vkEndCommandBuffer(cb->cmd);
        }
        SubmitLock order;
        cb_number_locked(cb);
        if (cb->cmd == VK_NULL_HANDLE) {
            enqueue_completion(cb, VK_NULL_HANDLE);
            return;
        }
        cb_submit_locked(cb, pp, fg_frame);
        return;
    }
    HeldExclusively ex(lock);
    SubmitLock order;
    cb_number_locked(cb);
    if (cb->cmd == VK_NULL_HANDLE) {
        enqueue_completion(cb, VK_NULL_HANDLE);
        return;
    }
    flush_compute_writes_locked(cb);  // host reads / later command buffers see the last dispatches
    cb_record_present_locked(cb, fg_frame);
    vkEndCommandBuffer(cb->cmd);
    cb_submit_locked(cb, pp, fg_frame);
}

// The present's swapchain work at the end of a presenting command buffer (exclusive commits only).
void cb_record_present_locked(CypMTLCommandBuffer* cb, fg_present::Frame& fg_frame) CYP_REQUIRES(g_vk_cmd_mtx) {
    const char* present_sync = "none";
    if (cb->pending_present && cb->pending_present->composite) {
        // Generated frames first (they lie before this frame in time), then the frame itself.
        fg_present::record(cb, cb->pending_present, fg_frame);
        record_drawable_composite(cb, cb->pending_present);
        cb->swapchain_transitioned = true;
        present_sync = fg_frame.count ? "composite copy + generated frames" : "composite copy";
    } else if (cb->pending_present && cb->pending_present->texture &&
        !cb->swapchain_transitioned &&
        cb->pending_present->texture->vk_img.image != VK_NULL_HANDLE) {
        CypMTLTexture* ptex = cb->pending_present->texture;
        VkImageMemoryBarrier bar{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        bar.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        bar.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        bar.image = ptex->vk_img.image;
        bar.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        bar.dstAccessMask = 0;
        VkPipelineStageFlags src_stage = VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT;
        if (ptex->vk_img.current_layout == VK_IMAGE_LAYOUT_PRESENT_SRC_KHR) {
            // Rendered by an earlier command buffer: keep the contents (no UNDEFINED transition) and
            // make this submission's semaphore signal wait for those color writes.
            bar.oldLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
            bar.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
            bar.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
            src_stage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
            present_sync = "cross-cmdbuf";
        } else {
            // Nothing ever rendered into this drawable: only a layout transition is needed.
            bar.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            bar.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
            bar.srcAccessMask = 0;
            present_sync = "undefined->present (drawable never rendered)";
            ptex->vk_img.current_layout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
        }
        vkCmdPipelineBarrier(cb->cmd, src_stage, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
                             0, 0, nullptr, 0, nullptr, 1, &bar);
        cb->swapchain_transitioned = true;
    } else if (cb->pending_present) {
        present_sync = "same-cmdbuf render pass";
    }
    if (cb->pending_present || cb->swap_passes > 0) {
        static std::atomic<uint32_t> s_commit_logs{0};
        if (s_commit_logs.fetch_add(1, std::memory_order_relaxed) < 12) {
            CYP_LOGI(kTag, "Commit cmdbuf=%p swap_passes=%u present=%d image=%d acquire_wait=%d sync=%s",
                     static_cast<void*>(cb), cb->swap_passes, cb->pending_present ? 1 : 0,
                     cb->pending_present ? static_cast<int>(cb->pending_present->image_index) : -1,
                     cb->acquire_sem != VK_NULL_HANDLE ? 1 : 0, present_sync);
        }
    }
    if (cb->pending_present) flash_probe::record_locked(cb, present_sync);
}

// The rest of the g_submit_mtx section of a commit whose recording has ended (vkEndCommandBuffer done).
void cb_submit_locked(CypMTLCommandBuffer* cb, PendingPresent& pp, fg_present::Frame& fg_frame)
    CYP_REQUIRES(g_submit_mtx) {
    {
        std::lock_guard init_lock(g_init_mtx);
        flush_init_locked(cb->submit_seq);  // texture init/uploads recorded since the last commit go first in queue order
    }
    // The buffer's earlier chunks, pool and parallel sub-encoders (recording of `cb` has ended: nothing adds to them).
    CmdOwnedHandles owned = take_cmd_handles(cb);
    VkPipelineStageFlags wait_stage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    bool acquire_pending = (cb->acquire_sem != VK_NULL_HANDLE);
    trace_submit(cb, g_present_count.load(std::memory_order_relaxed));
    gpu_timing_note_submit(cb->submit_seq);
    // The semaphores the main submission signals, taken before the queue lock (R6: from the free list when it has one).
    // Those a failed chunk submission leaves unused were never signalled and go back to the list below.
    VkSemaphore new_done = VK_NULL_HANDLE;
    VkSemaphore new_gen[fg_present::kMaxGen]{};
    if (cb->pending_present && cb->render_done_sem == VK_NULL_HANDLE) new_done = acquire_semaphore(g_vk->device());
    for (uint32_t g = 0; g < fg_frame.count; ++g) new_gen[g] = acquire_semaphore(g_vk->device());
    VkResult sub_res = VK_SUCCESS;
    const int64_t qlock_t0 = mono_now_ns();
    std::unique_lock qlock(g_vk->queue_mutex());  // the submits below; released before the failure handling
    if (const uint64_t qw = static_cast<uint64_t>(mono_now_ns() - qlock_t0); qw > 50'000) {
        g_stat_qlock_waits.fetch_add(1, std::memory_order_relaxed);
        g_stat_qlock_wait_ns.fetch_add(qw, std::memory_order_relaxed);
        uint64_t mx = g_stat_qlock_wait_max_ns.load(std::memory_order_relaxed);
        while (qw > mx && !g_stat_qlock_wait_max_ns.compare_exchange_weak(mx, qw, std::memory_order_relaxed)) {
        }
    }
    if (!owned.prior_cmds.empty()) {
        for (VkCommandBuffer pcmd : owned.prior_cmds) {
            VkSubmitInfo psi{VK_STRUCTURE_TYPE_SUBMIT_INFO};
            if (acquire_pending) {
                psi.waitSemaphoreCount = 1;
                psi.pWaitSemaphores = &cb->acquire_sem;
                psi.pWaitDstStageMask = &wait_stage;
                acquire_pending = false;
            }
            psi.commandBufferCount = 1;
            psi.pCommandBuffers = &pcmd;
            sub_res = vkQueueSubmit(g_vk->graphics_queue(), 1, &psi, VK_NULL_HANDLE);
            if (sub_res != VK_SUCCESS) break;
        }
    }
    if (sub_res == VK_SUCCESS) {
        // Waits: this frame's swapchain image (unless an earlier chunk already waited) and the images of the
        // generated frames; signals: one semaphore per present (a present consumes the one it waits on).
        VkSemaphore wait_sems[1 + fg_present::kMaxGen];
        VkPipelineStageFlags wait_stages[1 + fg_present::kMaxGen];
        uint32_t n_wait = 0;
        if (acquire_pending) {
            wait_sems[n_wait] = cb->acquire_sem;
            wait_stages[n_wait++] = wait_stage;
        }
        VkSemaphore signal_sems[1 + fg_present::kMaxGen];
        uint32_t n_signal = 0;
        VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        si.commandBufferCount = 1;
        si.pCommandBuffers = &cb->cmd;
        if (cb->pending_present) {
            if (cb->render_done_sem == VK_NULL_HANDLE) {
                cb->render_done_sem = new_done;
                new_done = VK_NULL_HANDLE;
            }
            signal_sems[n_signal++] = cb->render_done_sem;
        }
        for (uint32_t g = 0; g < fg_frame.count; ++g) {
            wait_sems[n_wait] = fg_frame.acquire_sem[g];
            wait_stages[n_wait++] = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
            fg_frame.done_sem[g] = new_gen[g];
            new_gen[g] = VK_NULL_HANDLE;
            signal_sems[n_signal++] = fg_frame.done_sem[g];
        }
        si.waitSemaphoreCount = n_wait;
        si.pWaitSemaphores = n_wait ? wait_sems : nullptr;
        si.pWaitDstStageMask = n_wait ? wait_stages : nullptr;
        si.signalSemaphoreCount = n_signal;
        si.pSignalSemaphores = n_signal ? signal_sems : nullptr;
        sub_res = vkQueueSubmit(g_vk->graphics_queue(), 1, &si, cb->fence);
    }
    qlock.unlock();
    cb->queued_ns = mono_now_ns();
    {
        std::vector<VkSemaphore> unused;  // never signalled: reusable
        if (new_done != VK_NULL_HANDLE) unused.push_back(new_done);
        for (uint32_t g = 0; g < fg_frame.count; ++g) {
            if (new_gen[g] != VK_NULL_HANDLE) unused.push_back(new_gen[g]);
        }
        if (!unused.empty()) recycle_semaphores(g_vk->device(), unused);
    }
    if (sub_res != VK_SUCCESS) {
        g_submit_failed.store(true, std::memory_order_release);  // before enqueue_completion below (R6)
        static std::atomic<uint64_t> s_submit_fail{0};
        const uint64_t nfail = s_submit_fail.fetch_add(1, std::memory_order_relaxed) + 1;
        // Some drivers report another error before their first DEVICE_LOST. Still shut down on that first loss.
        const bool first_device_loss = sub_res == VK_ERROR_DEVICE_LOST &&
                                       !g_gpu_device_lost.exchange(true, std::memory_order_relaxed);
        if (nfail == 1 || first_device_loss) {
            CYP_LOGE(kTag, "vkQueueSubmit failed: %d%s at frame %llu (pipelines created=%llu). A GPU fault in an "
                     "EARLIER submission is the usual cause; nothing will render from here on.",
                     static_cast<int>(sub_res), sub_res == VK_ERROR_DEVICE_LOST ? " (DEVICE_LOST)" : "",
                     static_cast<unsigned long long>(g_present_count.load(std::memory_order_relaxed)),
                     static_cast<unsigned long long>(g_pipelines_created.load(std::memory_order_relaxed)));
            dump_recent_submits();
            dump_breadcrumbs();
            if (first_device_loss && g_vk) {
                const std::vector<uint64_t> fault_addrs = g_vk->log_device_fault();
                std::vector<uint64_t> wild;
                for (uint64_t a : fault_addrs) {
                    if (!describe_fault_address(a) && a >= 0x100000) wild.push_back(a);
                }
                scan_buffers_for_fault_pointers(std::move(wild));
                // A lost device never recovers here, and the Adreno driver crashes (SIGSEGV inside
                // vulkan.adreno.so) a few seconds later when the game keeps using it. End the run cleanly
                // instead: the log is complete and the faulting shader is already disabled for the next launch.
                CYP_LOGE(kTag, "GPU device lost: ending the run now (exit code 75). Start the game again; the "
                         "shader blamed above runs as a stub from the next launch.");
                // Without breadcrumbs nothing above names the faulting unit: ask the next run to record them
                // (cp2077_runner.cpp reads and removes this file, which sits next to the logs).
                if (!g_bc_forensic) {
                    std::string dir;
                    {
                        std::lock_guard dlock(g_dump_mtx);
                        dir = g_debug_opts.dump_dir;
                    }
                    const size_t slash = dir.rfind('/');
                    if (slash != std::string::npos && slash > 0) {
                        const std::string once = dir.substr(0, slash) + "/cyport_breadcrumbs_next_run";
                        if (FILE* f = std::fopen(once.c_str(), "w")) {
                            std::fclose(f);
                            CYP_LOGW(kTag, "The next launch records forensic GPU breadcrumbs (one run): repeat the "
                                     "same steps and its log names the faulting pass or dispatch");
                        }
                    }
                }
                flush_log();
                const int log_fd = get_log_file_fd();
                if (log_fd >= 0) ::fsync(log_fd);
                // Keep the pipelines compiled in this run (vkGetPipelineCacheData is host-side and still valid on
                // a lost device). Done after the log fsync: a driver crash here must not cost the log.
                bool idle = false;
                if (!g_debug_opts.pipeline_cache_path.empty() && g_cache_save_busy.compare_exchange_strong(idle, true)) {
                    g_vk->save_pipeline_cache(g_debug_opts.pipeline_cache_path);
                    flush_log();
                    if (log_fd >= 0) ::fsync(log_fd);
                }
                _exit(75);
            }
        } else if ((nfail & (nfail - 1)) == 0) {
            CYP_LOGW(kTag, "vkQueueSubmit failed: %d (x%llu)", static_cast<int>(sub_res),
                     static_cast<unsigned long long>(nfail));
        }
    }
    if (cb->pending_present) {
        pp.active = true;
        pp.image_index = cb->pending_present->image_index;
        pp.swap_gen = cb->pending_present->swap_gen;
        pp.wait_sem = cb->render_done_sem;
        pp.submit_seq = cb->submit_seq;
        {
            // The command buffer still keeps its events alive here (CbSyncInfo::keep, until it completed); the gate
            // takes its own references, because the values may come after the completion.
            std::lock_guard lock(g_cbsync_mtx);
            auto it = g_cbsync.find(cb);
            if (it != g_cbsync.end()) pp.gate = it->second.gate;
        }
        present_gate::retain(pp.gate);
        // A failed submit signals nothing: its generated frames are not presented (the device is lost anyway).
        if (sub_res == VK_SUCCESS) {
            pp.gen_count = fg_frame.count;
            for (uint32_t g = 0; g < fg_frame.count; ++g) {
                pp.gen_image[g] = fg_frame.image_index[g];
                pp.gen_sem[g] = fg_frame.done_sem[g];
            }
        }
    }
    for (uint32_t g = 0; g < fg_frame.count; ++g) {
        // The acquire semaphores of the generated frames go with this submission; their render-done semaphores
        // are retired after their presents (present_after_commit), or here when nothing will present them.
        RetiredCmdBatch sems;
        sems.acquire_sem = fg_frame.acquire_sem[g];
        sems.acquire_reusable = sub_res == VK_SUCCESS;  // waited on by this submission (R6)
        if (pp.gen_count == 0) sems.render_done_sem = fg_frame.done_sem[g];
        sems.seq = cb->submit_seq;
        retire_cmd_batch(std::move(sems));
    }
    // A failed submit never signals the fence: complete the command buffer without waiting on it.
    enqueue_completion(cb, sub_res == VK_SUCCESS ? cb->fence : VK_NULL_HANDLE);
    RetiredCmdBatch retired;
    retired.cmd = cb->cmd;
    retired.acquire_sem = cb->acquire_sem;
    retired.acquire_reusable = sub_res == VK_SUCCESS;  // waited on by this submission or its first chunk (R6)
    // The present's wait semaphore is retired by present_after_commit once vkQueuePresentKHR was called: the fence
    // can signal (and reap_completed_cmds run on another thread) before that.
    retired.render_done_sem = pp.active ? VK_NULL_HANDLE : cb->render_done_sem;
    retired.fence = cb->fence;
    retired.seq = cb->submit_seq;
    retired.rps = std::move(owned.rps);
    retired.fbs = std::move(owned.fbs);
    retired.pool = owned.pool;
    retired.prior_cmds = std::move(owned.prior_cmds);
    retired.secondaries = std::move(owned.secondaries);
    cb->cmd = VK_NULL_HANDLE;
    cb->pool = VK_NULL_HANDLE;  // owned by the retired batch now
    cb->acquire_sem = VK_NULL_HANDLE;
    cb->render_done_sem = VK_NULL_HANDLE;
    cb->fence = VK_NULL_HANDLE;
    retire_cmd_batch(std::move(retired));
}

// One vkQueuePresentKHR: swapchain image `image_index` (acquired from swapchain generation `swap_gen`) after
// `wait_sem`, which is then retired with submission `submit_seq`. No lock held by the caller.
//
// `gpu_done`: submission `submit_seq` is known to have completed, so the present waits on no semaphore. On Turnip a
// present with wait semaphores makes the driver submit once more and export a sync fd for the compositor
// (vk_common_QueueSignalReleaseImageANDROID in Mesa's vk_android.c); without any it returns at once with fence -1.
// The pacer of the game's frame generation measured 8-11 ms on average inside that call (0.1.155, log 005644) with
// the GPU work of the frame already finished, all of it holding the queue lock. The semaphore, signalled and never
// waited, is still retired: it is destroyed (never reused) once the submission completed.
bool present_image_now(uint32_t image_index, uint64_t swap_gen, VkSemaphore wait_sem, uint64_t submit_seq,
                       bool gpu_done = false) {
    bool ok = false;
    {
        std::lock_guard slock(g_swapchain_op_mtx);  // against an acquire on another thread (frame generation)
        std::lock_guard qlock(g_vk->queue_mutex());
        if (swap_gen == g_swapchain_gen.load(std::memory_order_relaxed)) {
            ok = g_vk->present(image_index, gpu_done ? VK_NULL_HANDLE : wait_sem);
        } else {
            static std::atomic<uint32_t> s_stale{0};
            if (s_stale.fetch_add(1, std::memory_order_relaxed) < 8) {
                CYP_LOGW(kTag, "Present skipped: drawable image %u was acquired from a swapchain replaced since",
                         image_index);
            }
        }
    }
    if (wait_sem != VK_NULL_HANDLE) {
        RetiredCmdBatch sem_only;
        sem_only.render_done_sem = wait_sem;
        sem_only.seq = submit_seq;
        // Destroyed, never reused (R6 recycles acquire semaphores only): without VK_EXT_swapchain_maintenance1 nothing
        // in the API says when a present's wait on it has finished (a later submission's fence does not cover a
        // present), and the common present waits on none (gpu_done), so it stays signalled.
        LegacyExclusive legacy(kExPresentRetire);  // g_cmd_book_mtx is enough since 2026-11-30
        retire_cmd_batch(std::move(sem_only));
    }
    return ok;
}

#include "metal_runtime_submit_present_pacing.inl"
