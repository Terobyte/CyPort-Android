// Pacing of the game's own frame generation (game_fg above). Every present goes through the pacer thread, which
// first waits (no lock held) until the GPU finished the presenting command buffer, then until half a game frame period
// has passed since the previous present went out, and only then calls vkQueuePresentKHR. The slot counts from the
// previous present's real time rather than from the commit: Turnip's vkQueuePresentKHR waits for the GPU (holding
// the queue lock meanwhile), so a frame the GPU finished late used to leave late and its pair partner on time, and
// the two then reached the display close together (0.1.154: pacer up to 33 ms behind, 3-6% of the intervals under a
// quarter of the frame period). A present does not wait when two more queued frames are finished on the GPU too:
// then the pacer is behind (the measured period is too long), and waiting would only add latency. Since the frame is finished by then, the present
// waits on no semaphore (present_image_now, gpu_done): with one, Turnip's present itself took 8-11 ms (0.1.155).
namespace game_fg_pacing {

constexpr int64_t kGpuWaitMaxNs = 100'000'000;  // a GPU that takes longer (device lost, loading) is not waited for

std::mutex g_mtx;
int64_t g_last_present_ns CYP_GUARDED_BY(g_mtx) = 0;  // when the previous game-fg present went out
// Statistics for the "Game frame generation pacing" line, filled by the pacer thread.
int64_t g_win_start_ns CYP_GUARDED_BY(g_mtx) = 0;
uint64_t g_presents CYP_GUARDED_BY(g_mtx) = 0, g_intervals CYP_GUARDED_BY(g_mtx) = 0;
uint64_t g_bunched CYP_GUARDED_BY(g_mtx) = 0, g_backlog CYP_GUARDED_BY(g_mtx) = 0, g_slot_waits CYP_GUARDED_BY(g_mtx) = 0;
uint64_t g_gpu_timeouts CYP_GUARDED_BY(g_mtx) = 0;
double g_interval_sum_ms CYP_GUARDED_BY(g_mtx) = 0.0, g_interval_min_ms CYP_GUARDED_BY(g_mtx) = 0.0;
double g_interval_max_ms CYP_GUARDED_BY(g_mtx) = 0.0;
double g_gpu_wait_sum_ms CYP_GUARDED_BY(g_mtx) = 0.0, g_gpu_wait_max_ms CYP_GUARDED_BY(g_mtx) = 0.0;
double g_slot_wait_sum_ms CYP_GUARDED_BY(g_mtx) = 0.0, g_slot_wait_max_ms CYP_GUARDED_BY(g_mtx) = 0.0;
double g_call_sum_ms CYP_GUARDED_BY(g_mtx) = 0.0, g_call_max_ms CYP_GUARDED_BY(g_mtx) = 0.0;
double g_latency_sum_ms CYP_GUARDED_BY(g_mtx) = 0.0, g_latency_max_ms CYP_GUARDED_BY(g_mtx) = 0.0;
int64_t g_step_ns CYP_GUARDED_BY(g_mtx) = 0;

// Blocks until submission `seq` completed on the GPU or `max_ns` passed. Returns false on the timeout.
bool wait_gpu(uint64_t seq, int64_t max_ns) {
    if (g_completed_seq.load(std::memory_order_acquire) >= seq) return true;
    std::unique_lock lock(g_cq_mtx);
    return g_done_cv.wait_for(lock, std::chrono::nanoseconds(max_ns),
                              [seq] { return g_completed_seq.load(std::memory_order_acquire) >= seq; });
}

uint64_t g_shortened CYP_GUARDED_BY(g_mtx) = 0;
// Intervals split by the present that ends them (generated / real frame of the pair), and how many of all intervals
// lie outside 0.6-1.4 steps: the evenness the eye sees while the camera turns.
double g_iv_sum_ms[2] CYP_GUARDED_BY(g_mtx) = {0.0, 0.0}, g_iv_min_ms[2] CYP_GUARDED_BY(g_mtx) = {0.0, 0.0};
double g_iv_max_ms[2] CYP_GUARDED_BY(g_mtx) = {0.0, 0.0};
uint64_t g_iv_n[2] CYP_GUARDED_BY(g_mtx) = {0, 0};
uint64_t g_uneven CYP_GUARDED_BY(g_mtx) = 0;

// When a present whose frame was ready at `ready` may go out: `step` after the previous one, or at once.
// `shortened`: the step was cut to catch up (counted for the log).
int64_t slot(int64_t ready, int64_t step, bool backlog, bool shortened, int64_t nominal) {
    std::lock_guard lk(g_mtx);
    g_step_ns = nominal;  // the frame's step (not the shortened or 3/4 hold): what the interval statistics compare with
    if (backlog) ++g_backlog;
    if (shortened) ++g_shortened;
    if (backlog || step <= 0 || g_last_present_ns == 0 || ready - g_last_present_ns > game_fg::kActiveWindowNs) {
        return ready;
    }
    return std::max(ready, g_last_present_ns + step);
}

// One game-fg present: committed at `commit`, GPU done after `gpu_ns` of waiting, slot waited `slot_ns`, the present
// call made at `at` took `call_ns`.
void note_present(int64_t commit, int64_t gpu_ns, bool gpu_timeout, int64_t slot_ns, int64_t at, int64_t call_ns,
                  bool gen) {
    std::lock_guard lk(g_mtx);
    if (g_win_start_ns == 0) g_win_start_ns = at;
    ++g_presents;
    if (gpu_timeout) ++g_gpu_timeouts;
    if (slot_ns > 0) ++g_slot_waits;
    auto acc = [](double& sum, double& mx, int64_t ns) {
        const double ms = static_cast<double>(ns) / 1e6;
        sum += ms;
        mx = std::max(mx, ms);
    };
    acc(g_gpu_wait_sum_ms, g_gpu_wait_max_ms, gpu_ns);
    acc(g_slot_wait_sum_ms, g_slot_wait_max_ms, slot_ns);
    acc(g_call_sum_ms, g_call_max_ms, call_ns);
    acc(g_latency_sum_ms, g_latency_max_ms, at + call_ns - commit);
    if (g_last_present_ns != 0 && at - g_last_present_ns < game_fg::kActiveWindowNs) {
        const double ms = static_cast<double>(at - g_last_present_ns) / 1e6;
        g_interval_sum_ms += ms;
        g_interval_min_ms = g_intervals ? std::min(g_interval_min_ms, ms) : ms;
        g_interval_max_ms = std::max(g_interval_max_ms, ms);
        ++g_intervals;
        // Two presents closer than half a step reach the display on consecutive refreshes: what pacing is against.
        if (g_step_ns > 0 && at - g_last_present_ns < g_step_ns / 2) ++g_bunched;
        const int k = gen ? 0 : 1;
        g_iv_sum_ms[k] += ms;
        g_iv_min_ms[k] = g_iv_n[k] ? std::min(g_iv_min_ms[k], ms) : ms;
        g_iv_max_ms[k] = std::max(g_iv_max_ms[k], ms);
        ++g_iv_n[k];
        const double step_ms = static_cast<double>(g_step_ns) / 1e6;
        if (step_ms > 0.0 && (ms < 0.6 * step_ms || ms > 1.4 * step_ms)) ++g_uneven;
    }
    g_last_present_ns = at;
    if (at - g_win_start_ns < 10'000'000'000LL) return;
    const double win_s = static_cast<double>(at - g_win_start_ns) / 1e9;
    const double n = static_cast<double>(std::max<uint64_t>(1, g_presents));
    const int64_t dt_n = game_fg::g_dt_count.exchange(0, std::memory_order_relaxed);
    const int64_t dt_sum = game_fg::g_dt_sum_ns.exchange(0, std::memory_order_relaxed);
    const double dt_avg_ms = dt_n > 0 ? static_cast<double>(dt_sum) / static_cast<double>(dt_n) / 1e6 : 0.0;
    CYP_LOGI(kTag, "Game frame generation pacing %.1fs: %llu presents (%.1f per s), game frame %.1f ms, step %.1f ms | "
             "interval avg %.1f min %.1f max %.1f ms, closer than half a step %llu | wait for the GPU avg %.1f max %.1f "
             "ms (%llu over %.0f ms), for the slot avg %.1f max %.1f ms (%llu waited) | present call avg %.2f max %.1f ms "
             "| commit to present avg %.1f max %.1f ms | step shortened to catch up %llu, sent at once (two game frames "
             "behind) %llu | before the generated frame avg %.1f min %.1f max %.1f ms, before the real one avg %.1f min "
             "%.1f max %.1f ms, outside 0.6-1.4 steps %llu of %llu | game time step avg %.1f ms | presents beyond the pair %llu, "
             "encodes without a present %llu",
             win_s, static_cast<unsigned long long>(g_presents), static_cast<double>(g_presents) / win_s,
             static_cast<double>(game_fg::period_ns()) / 1e6, static_cast<double>(g_step_ns) / 1e6,
             g_intervals ? g_interval_sum_ms / static_cast<double>(g_intervals) : 0.0, g_interval_min_ms,
             g_interval_max_ms, static_cast<unsigned long long>(g_bunched), g_gpu_wait_sum_ms / n, g_gpu_wait_max_ms,
             static_cast<unsigned long long>(g_gpu_timeouts), static_cast<double>(kGpuWaitMaxNs) / 1e6,
             g_slot_wait_sum_ms / n, g_slot_wait_max_ms, static_cast<unsigned long long>(g_slot_waits),
             g_call_sum_ms / n, g_call_max_ms, g_latency_sum_ms / n, g_latency_max_ms,
             static_cast<unsigned long long>(g_shortened), static_cast<unsigned long long>(g_backlog),
             g_iv_n[0] ? g_iv_sum_ms[0] / static_cast<double>(g_iv_n[0]) : 0.0, g_iv_min_ms[0], g_iv_max_ms[0],
             g_iv_n[1] ? g_iv_sum_ms[1] / static_cast<double>(g_iv_n[1]) : 0.0, g_iv_min_ms[1], g_iv_max_ms[1],
             static_cast<unsigned long long>(g_uneven), static_cast<unsigned long long>(g_intervals), dt_avg_ms,
             static_cast<unsigned long long>(game_fg::g_extra_presents.exchange(0, std::memory_order_relaxed)),
             static_cast<unsigned long long>(game_fg::g_unpresented.exchange(0, std::memory_order_relaxed)));
    g_win_start_ns = at;
    for (int k = 0; k < 2; ++k) {
        g_iv_sum_ms[k] = g_iv_min_ms[k] = g_iv_max_ms[k] = 0.0;
        g_iv_n[k] = 0;
    }
    g_uneven = 0;
    g_presents = g_intervals = g_bunched = g_backlog = g_slot_waits = g_gpu_timeouts = g_shortened = 0;
    g_interval_sum_ms = g_interval_min_ms = g_interval_max_ms = 0.0;
    g_gpu_wait_sum_ms = g_gpu_wait_max_ms = g_slot_wait_sum_ms = g_slot_wait_max_ms = 0.0;
    g_call_sum_ms = g_call_max_ms = g_latency_sum_ms = g_latency_max_ms = 0.0;
}

}  // namespace game_fg_pacing

// Every ordinary present (no frame generation) since 0.1.161: the pacer thread waits, holding no lock, until the GPU
// finished the frame, then presents it without a semaphore; the committing thread meanwhile waits only until the GPU
// finished the frame before (in_flight), so the game records frame N+1 while the GPU renders frame N.
// History: until 0.1.156 the commit called vkQueuePresentKHR right away with the render-done semaphore, and Turnip's
// present then submitted once more behind all the queued GPU work while holding the queue lock that every commit needs
// (audit 3, B1: commits waited 2-5 ms a frame for it, up to 50 ms at once). 0.1.158 handed the present to the pacer
// with no wait at all: the game ran 3-4 frames ahead (input lag). 0.1.159-0.1.160 waited for the frame's own GPU
// work: CPU and GPU took turns, the GPU was busy 56-86% instead of 97-100% and the world ran at 9-11 fps instead of
// 15-20 (log 012555). "Present 10s" log line.
namespace plain_present_stats {

std::mutex g_mtx;
int64_t g_win_start_ns CYP_GUARDED_BY(g_mtx) = 0;
uint64_t g_presents CYP_GUARDED_BY(g_mtx) = 0, g_gpu_timeouts CYP_GUARDED_BY(g_mtx) = 0;
double g_gpu_sum_ms CYP_GUARDED_BY(g_mtx) = 0.0, g_gpu_max_ms CYP_GUARDED_BY(g_mtx) = 0.0;
double g_call_sum_ms CYP_GUARDED_BY(g_mtx) = 0.0, g_call_max_ms CYP_GUARDED_BY(g_mtx) = 0.0;
double g_lat_sum_ms CYP_GUARDED_BY(g_mtx) = 0.0, g_lat_max_ms CYP_GUARDED_BY(g_mtx) = 0.0;
uint64_t g_waits CYP_GUARDED_BY(g_mtx) = 0;
double g_wait_sum_ms CYP_GUARDED_BY(g_mtx) = 0.0, g_wait_max_ms CYP_GUARDED_BY(g_mtx) = 0.0;
// Intervals between presents (0.1.242): two presents closer than kCloseNs reach the display on consecutive refreshes,
// which is what the game's frame generation pacing (present gate) is against.
constexpr int64_t kCloseNs = 6'000'000;
int64_t g_last_at CYP_GUARDED_BY(g_mtx) = 0;
uint64_t g_intervals CYP_GUARDED_BY(g_mtx) = 0, g_close CYP_GUARDED_BY(g_mtx) = 0;
double g_iv_min_ms CYP_GUARDED_BY(g_mtx) = 0.0, g_iv_max_ms CYP_GUARDED_BY(g_mtx) = 0.0;

// The committing thread waited `ns` for the previous frame's GPU work.
void note_wait(int64_t ns) {
    std::lock_guard lk(g_mtx);
    const double ms = static_cast<double>(ns) / 1e6;
    ++g_waits;
    g_wait_sum_ms += ms;
    g_wait_max_ms = std::max(g_wait_max_ms, ms);
}

void note(int64_t commit, int64_t gpu_ns, bool gpu_timeout, int64_t at, int64_t call_ns) {
    std::lock_guard lk(g_mtx);
    if (g_win_start_ns == 0) g_win_start_ns = at;
    ++g_presents;
    if (gpu_timeout) ++g_gpu_timeouts;
    auto acc = [](double& sum, double& mx, int64_t ns) {
        const double ms = static_cast<double>(ns) / 1e6;
        sum += ms;
        mx = std::max(mx, ms);
    };
    acc(g_gpu_sum_ms, g_gpu_max_ms, gpu_ns);
    acc(g_call_sum_ms, g_call_max_ms, call_ns);
    acc(g_lat_sum_ms, g_lat_max_ms, at + call_ns - commit);
    if (g_last_at != 0 && at - g_last_at < game_fg::kActiveWindowNs) {
        const double ms = static_cast<double>(at - g_last_at) / 1e6;
        g_iv_min_ms = g_intervals ? std::min(g_iv_min_ms, ms) : ms;
        g_iv_max_ms = std::max(g_iv_max_ms, ms);
        ++g_intervals;
        if (at - g_last_at < kCloseNs) ++g_close;
    }
    g_last_at = at;
    if (at - g_win_start_ns < 10'000'000'000LL) return;
    const double n = static_cast<double>(g_presents);
    CYP_LOGI(kTag, "Present %.1fs: %llu presents after the GPU finished, without a semaphore | wait for the GPU (from commit) avg %.1f "
             "max %.1f ms (%llu over %.0f ms, presented with the semaphore) | present call avg %.2f max %.1f ms | "
             "commit to present avg %.1f max %.1f ms | the game waited for the frame before avg %.1f max %.1f ms | "
             "interval min %.1f max %.1f ms, under %.0f ms %llu of %llu%s%s",
             static_cast<double>(at - g_win_start_ns) / 1e9, static_cast<unsigned long long>(g_presents),
             g_gpu_sum_ms / n, g_gpu_max_ms, static_cast<unsigned long long>(g_gpu_timeouts),
             static_cast<double>(game_fg_pacing::kGpuWaitMaxNs) / 1e6, g_call_sum_ms / n, g_call_max_ms,
             g_lat_sum_ms / n, g_lat_max_ms, g_waits ? g_wait_sum_ms / static_cast<double>(g_waits) : 0.0,
             g_wait_max_ms, g_iv_min_ms, g_iv_max_ms, static_cast<double>(kCloseNs) / 1e6,
             static_cast<unsigned long long>(g_close), static_cast<unsigned long long>(g_intervals),
             present_gate::take_stats().c_str(), low_latency::take_stats().c_str());
    g_win_start_ns = at;
    g_intervals = g_close = 0;
    g_iv_min_ms = g_iv_max_ms = 0.0;
    g_presents = g_gpu_timeouts = g_waits = 0;
    g_gpu_sum_ms = g_gpu_max_ms = g_call_sum_ms = g_call_max_ms = g_lat_sum_ms = g_lat_max_ms = 0.0;
    g_wait_sum_ms = g_wait_max_ms = 0.0;
}

}  // namespace plain_present_stats

// The present thread. Frame generation pacing: the generated frame lies between the previous game frame and this
// one, so it is shown first and the real frame a fraction of the frame period later; presenting both at once would put
// them on consecutive refreshes (8 ms apart on a 120 Hz panel) followed by a long hold, which looks worse than no
// generation. The swapchain is FIFO and the committing thread must not sleep, so the delayed presents are handed to
// one thread that sleeps until each is due. flush() (before the next frame's presents) keeps presents in order.
// The game's own frame generation goes through it too (game_fg_pacing).
namespace fg_pacer {

struct Item {
    uint32_t image_index = 0;
    uint64_t swap_gen = 0;
    VkSemaphore wait_sem = VK_NULL_HANDLE;
    uint64_t submit_seq = 0;
    int64_t due_ns = 0;  // mono_now_ns() time; for game_fg the commit time
    bool game_fg = false;   // a present of the game's own frame generation (game_fg_pacing)
    bool plain = false;     // an ordinary present: as soon as the GPU finished it, without a semaphore
    bool lsfg = false;      // P41 (cyport_lsfg_pace): an LSFG present, at due_ns and once the GPU finished it, no semaphore
    bool fg_gen = false;    // game_fg: the generated frame of the pair (the game presents it before the real one)
    int64_t step_ns = 0;    // game_fg: half the game's time step of the frame at commit
    uint64_t frame = 0;     // game_fg: the game frame (game_fg::current_frame) whose pair this present belongs to
    PresentGate gate;       // plain: event values to wait for after the GPU (present_gate::hold releases the events)
};
// Checked by -Wthread-safety (core/thread_annotations.hpp): every access below must hold g_mtx. The predicates of
// the condition-variable waits run with it held, which a lambda cannot declare.
std::mutex g_mtx;
std::condition_variable g_cv, g_idle_cv;
std::deque<Item> g_items CYP_GUARDED_BY(g_mtx);
bool g_started CYP_GUARDED_BY(g_mtx) = false;
bool g_flush CYP_GUARDED_BY(g_mtx) = false;
bool g_busy CYP_GUARDED_BY(g_mtx) = false;

CYP_NO_THREAD_SAFETY_ANALYSIS void present_paced(UniqueLock& lk, const Item& it, int64_t step_ns);

void thread_main() {
    pthread_setname_np(pthread_self(), "cyp-fg-pacer");
    cyport::darwin::apply_runtime_thread_policy("present");  // docs/runtime-audit.md D4
    UniqueLock lk(g_mtx);
    for (;;) {
        g_cv.wait(lk.std_lock(), []() CYP_NO_THREAD_SAFETY_ANALYSIS { return !g_items.empty(); });
        const int64_t due = g_items.front().due_ns;
        const int64_t now = mono_now_ns();
        if (!g_flush && due > now) {
            g_cv.wait_for(lk.std_lock(), std::chrono::nanoseconds(due - now),
                          []() CYP_NO_THREAD_SAFETY_ANALYSIS { return g_flush; });
        }
        const Item it = g_items.front();
        g_items.pop_front();
        g_busy = true;
        lk.unlock();
        if (it.plain) {
            const bool gpu_ok = game_fg_pacing::wait_gpu(it.submit_seq, game_fg_pacing::kGpuWaitMaxNs);
            const int64_t gpu_done = mono_now_ns();
            present_gate::hold(it.gate);  // the game's own pacing (FSR 3 frame generation): see PresentGate
            const int64_t at = mono_now_ns();
            present_image_now(it.image_index, it.swap_gen, it.wait_sem, it.submit_seq, /*gpu_done=*/gpu_ok);
            plain_present_stats::note(it.due_ns, gpu_done - it.due_ns, !gpu_ok, at, mono_now_ns() - at);
        } else if (it.lsfg) {
            // Like `plain`: a present that waits for its frame through a semaphore makes Turnip export a sync fd with
            // the queue lock held (2 x 9.7 ms a game frame in log 222818); wait here instead and present without one.
            const bool gpu_ok = game_fg_pacing::wait_gpu(it.submit_seq, game_fg_pacing::kGpuWaitMaxNs);
            present_image_now(it.image_index, it.swap_gen, it.wait_sem, it.submit_seq, /*gpu_done=*/gpu_ok);
        } else if (!it.game_fg) {
            present_image_now(it.image_index, it.swap_gen, it.wait_sem, it.submit_seq);
        } else {
            // The game presents the generated frame (between the previous and the current real frame) first and the
            // real one after it; both go out in that order. (0.1.162-0.1.234 the extrapolation mode reordered the pair
            // here and showed the real frame at the game's clock; removed in 0.1.235.)
            present_paced(lk, it, it.step_ns);
        }
        lk.lock();
        g_busy = false;
        if (g_items.empty()) {
            g_flush = false;
            g_idle_cv.notify_all();
        }
    }
}

// One game-fg present (called unlocked, returns unlocked): the frame must be finished on the GPU first (then
// vkQueuePresentKHR does not wait for it with the queue lock held), and then go out no sooner than `step_ns` after
// the previous present.
CYP_NO_THREAD_SAFETY_ANALYSIS void present_paced(UniqueLock& lk, const Item& it, int64_t step_ns) {
    const int64_t t0 = mono_now_ns();
    const bool gpu_ok = game_fg_pacing::wait_gpu(it.submit_seq, game_fg_pacing::kGpuWaitMaxNs);
    const int64_t ready = mono_now_ns();
    lk.lock();
    // Behind = more presents queued and already finished on the GPU. A queued frame still being rendered is the normal
    // state when the GPU is the bottleneck (the CPU commits a frame ahead), and the pair partner of this present
    // finishes right after it (its command buffer only composites): neither is a backlog. 0.1.156 counted any two
    // queued presents as one and sent 80% of them at once. A game frame behind (the next pair finished too) shortens
    // the step, so the pacer catches up over a few presents; until 0.1.160 that sent the present at once, and two
    // frames reached the display together (37 of 298 in log 012555, seen as the picture "tearing" while the camera
    // turned). Two game frames behind still sends at once.
    const uint64_t done_seq = g_completed_seq.load(std::memory_order_acquire);
    const bool backlog = g_flush || (g_items.size() >= 4 && done_seq >= g_items[3].submit_seq);
    const bool behind = !backlog && g_items.size() >= 2 && done_seq >= g_items[1].submit_seq;
    const int64_t step = behind ? step_ns * 3 / 5 : step_ns;
    const int64_t target = game_fg_pacing::slot(ready, step, backlog, behind, it.step_ns);
    if (target > ready) {
        g_cv.wait_for(lk.std_lock(), std::chrono::nanoseconds(target - ready),
                      []() CYP_NO_THREAD_SAFETY_ANALYSIS { return g_flush; });
    }
    lk.unlock();
    const int64_t at = mono_now_ns();
    present_image_now(it.image_index, it.swap_gen, it.wait_sem, it.submit_seq, /*gpu_done=*/gpu_ok);
    const int64_t done = mono_now_ns();
    game_fg_pacing::note_present(it.due_ns, ready - t0, !gpu_ok, at - ready, at, done - at, it.fg_gen);
    if (it.frame) game_fg::note_shown(it.frame, it.fg_gen, at);
}

void enqueue(const Item& it) {
    std::lock_guard lk(g_mtx);
    if (!g_started) {
        g_started = true;
        std::thread(thread_main).detach();
    }
    g_items.push_back(it);
    g_cv.notify_all();
}

// Presents everything still waiting, now, and returns when it is out.
void flush() {
    UniqueLock lk(g_mtx);
    if (!g_started || (g_items.empty() && !g_busy)) return;
    g_flush = true;
    g_cv.notify_all();
    g_idle_cv.wait(lk.std_lock(), []() CYP_NO_THREAD_SAFETY_ANALYSIS { return g_items.empty() && !g_busy; });
    g_flush = false;
}

}  // namespace fg_pacer

// How far the game may run ahead of the GPU: the committing thread of a present waits until the GPU finished the
// present `back` presents before it (one frame: the CPU records frame N+1 while the GPU renders frame N). Without a
// limit the game ran 3-4 frames ahead (0.1.158, input lag); waiting for the frame's own work made CPU and GPU take
// turns (0.1.159-0.1.160, 9-11 fps where 15-20 were usual).
namespace in_flight {

std::mutex g_mtx;
uint64_t g_recent[2] CYP_GUARDED_BY(g_mtx) = {0, 0};  // submissions of the last two presents, newest first

// Records the submission of this present; returns the one to wait for (0 = none yet).
uint64_t push(uint64_t seq, int back) {
    std::lock_guard lk(g_mtx);
    const uint64_t r = back <= 1 ? g_recent[0] : g_recent[1];
    g_recent[1] = g_recent[0];
    g_recent[0] = seq;
    return r;
}

// Blocks (no lock held) until submission `seq` completed; returns how long it waited.
int64_t wait(uint64_t seq) {
    if (seq == 0) return 0;
    const int64_t t0 = mono_now_ns();
    game_fg_pacing::wait_gpu(seq, game_fg_pacing::kGpuWaitMaxNs);
    const int64_t t1 = mono_now_ns();
    stage0::note_pace(stage0::kPaceInFlight, t0, t1);
    return t1 - t0;
}

}  // namespace in_flight

void present_after_commit(const PendingPresent& pp) {
    bool ok = false;
    const int64_t commit_ns = mono_now_ns();
    if (pp.gen_count == 0 && game_fg::active(commit_ns)) {
        // The game's own frame generation: in order through the pacer, which shows it once the GPU finished it and
        // half the game's time step after the previous present (game_fg_pacing).
        fg_pacer::Item it{pp.image_index, pp.swap_gen, pp.wait_sem, pp.submit_seq, commit_ns};
        it.game_fg = true;
        // The game's MetalFX frame interpolation goes through the same present loop and event waits; game_fg_pacing
        // already spaces these presents (verified 0.1.168), so the gate is not held on top of it.
        if (pp.gate.n) {
            present_gate::g_not_held.fetch_add(1, std::memory_order_relaxed);
            present_gate::release(pp.gate);
        }
        game_fg::g_gen_pending.store(false, std::memory_order_relaxed);
        const int pair_pos = game_fg::g_pair_pos.fetch_add(1, std::memory_order_relaxed);
        it.fg_gen = pair_pos == 0;
        it.step_ns = game_fg::present_step_ns();
        it.frame = pair_pos <= 1 ? game_fg::current_frame() : 0;  // an extra present is shown on its own
        if (pair_pos > 1) game_fg::g_extra_presents.fetch_add(1, std::memory_order_relaxed);
        fg_pacer::enqueue(it);
        ok = true;  // the result comes later, on the pacer thread
        // One game frame in flight: two presents per game frame, so the one two presents back (in_flight).
        in_flight::wait(in_flight::push(pp.submit_seq, 2));
        static std::atomic<uint64_t> s_paced{0};
        const uint64_t n = s_paced.fetch_add(1, std::memory_order_relaxed) + 1;
        if (n == 1) {
            CYP_LOGI(kTag, "Game frame generation: presents are paced from now on, half a game frame apart (game frame "
                     "%.1f ms so far)", static_cast<double>(game_fg::period_ns()) / 1e6);
        }
    } else if (pp.gen_count == 0) {
        // Ordinary present (plain_present_stats): the pacer thread presents it, in order after anything still queued
        // there, as soon as the GPU finished it, without a semaphore; this thread waits for the frame before
        // (in_flight), so the game stays at most one frame ahead of the GPU.
        fg_pacer::Item it{pp.image_index, pp.swap_gen, pp.wait_sem, pp.submit_seq, commit_ns};
        it.plain = true;
        it.gate = pp.gate;  // the pacer thread holds the present for it and releases the events
        fg_pacer::enqueue(it);
        ok = true;  // the result comes later, on the pacer thread
        const uint64_t prev = in_flight::push(pp.submit_seq, 1);
        plain_present_stats::note_wait(in_flight::wait(prev));
        // ... and starts its next frame no earlier than the GPU can begin it (low_latency).
        const int64_t delay = low_latency::frame_start_delay(prev);
        if (delay > 0) {
            const int64_t t0 = mono_now_ns();
            std::this_thread::sleep_for(std::chrono::nanoseconds(delay));
            stage0::note_pace(stage0::kPaceLowLatency, t0, mono_now_ns());
        }
    } else {
        present_gate::release(pp.gate);  // our own frame generation (LSFG) presents on its own schedule
        // P41, marker cyport_lsfg_pace: every present of the frame goes to the pacer thread (GPU first, no semaphore)
        // and this thread waits for the frame before, like the ordinary path, instead of presenting here.
        static const bool s_lsfg_pace = [] {
            const char* e = std::getenv("CYP_LSFG_PACE");
            const bool on = e && *e == '1';
            if (on) CYP_LOGW(kTag, "CYP_LSFG_PACE=1: LSFG presents on the pacer thread after the GPU, no semaphores (P41)");
            return on;
        }();
        if (!s_lsfg_pace) fg_pacer::flush();
        const uint64_t lsfg_prev = in_flight::push(pp.submit_seq, 1);
        // The game's frame period as measured (smoothed; a gap over 250 ms starts it again): the generated frames
        // and the real one are spread evenly over it.
        static std::mutex s_period_mtx;
        static int64_t s_last_ns = 0;
        static double s_period_ns = 0.0;
        int64_t step_ns = 0;
        double period_ns = 0.0;
        const int64_t now = mono_now_ns();
        {
            std::lock_guard plock(s_period_mtx);
            if (s_last_ns != 0) {
                const double dt = static_cast<double>(now - s_last_ns);
                if (dt > 250e6) {
                    s_period_ns = 0.0;
                } else if (dt > 2e6) {
                    s_period_ns = s_period_ns > 0.0 ? s_period_ns + (dt - s_period_ns) * 0.1 : dt;
                }
            }
            s_last_ns = now;
            period_ns = s_period_ns;
            step_ns = static_cast<int64_t>(period_ns / static_cast<double>(pp.gen_count + 1));
        }
        // `ok` (the "Present #N ok=" log line) is the first generated frame's result: the frame itself goes out later.
        if (s_lsfg_pace) {
            for (uint32_t g = 0; g <= pp.gen_count; ++g) {
                const bool real = g == pp.gen_count;
                fg_pacer::Item it{real ? pp.image_index : pp.gen_image[g], pp.swap_gen,
                                  real ? pp.wait_sem : pp.gen_sem[g], pp.submit_seq, now + step_ns * g};
                it.lsfg = true;
                fg_pacer::enqueue(it);
            }
            ok = true;  // the result comes later, on the pacer thread
            in_flight::wait(lsfg_prev);
        } else {
            ok = present_image_now(pp.gen_image[0], pp.swap_gen, pp.gen_sem[0], pp.submit_seq);
            for (uint32_t g = 1; g < pp.gen_count; ++g) {
                fg_pacer::enqueue({pp.gen_image[g], pp.swap_gen, pp.gen_sem[g], pp.submit_seq, now + step_ns * g});
            }
            fg_pacer::enqueue({pp.image_index, pp.swap_gen, pp.wait_sem, pp.submit_seq, now + step_ns * pp.gen_count});
        }
        static std::atomic<uint64_t> s_fg_frames{0};
        const uint64_t n = s_fg_frames.fetch_add(1, std::memory_order_relaxed) + 1;
        if (n == 1 || n % 600 == 0) {
            const framegen::Stats fs = framegen::stats();
            CYP_LOGI(kTag, "Frame generation: %u generated frame(s) per game frame, game frame %.1f ms, presents %.1f ms "
                     "apart; totals: %llu generated on %llu game frames, %llu left out (no swapchain image in time)",
                     pp.gen_count, period_ns / 1e6, static_cast<double>(step_ns) / 1e6,
                     static_cast<unsigned long long>(fs.generated), static_cast<unsigned long long>(fs.game_frames),
                     static_cast<unsigned long long>(fs.left_out));
            // P40: average wait for swapchain images on the presenting thread since the last line.
            static uint64_t s_w0 = 0, s_p0 = 0;
            const uint64_t w = fg_present::g_fg_acquire_wait_ns.load(std::memory_order_relaxed);
            const uint64_t pl = fg_present::g_fg_acquire_plans.load(std::memory_order_relaxed);
            CYP_LOGI(kTag, "Frame generation: presenting thread waited %.2f ms per game frame for swapchain images "
                     "(%llu frames)", pl > s_p0 ? (w - s_w0) / 1e6 / static_cast<double>(pl - s_p0) : 0.0,
                     static_cast<unsigned long long>(pl - s_p0));
            s_w0 = w;
            s_p0 = pl;
        }
    }
    {
        // The statistics below keep function statics (fps window, log_frame_pacing's snapshot) that g_vk_cmd_mtx used
        // to serialise; presents from two threads at once are rare, but must not tear them.
        static std::mutex s_present_stats_mtx;
        std::lock_guard slock(s_present_stats_mtx);
        uint64_t fnum = g_present_count.fetch_add(1, std::memory_order_relaxed) + 1;
        frame_probe::on_present(fnum, g_total_draw_count.load(std::memory_order_relaxed));
        liveness::on_present(fnum);
        flash_probe::process();
        static std::atomic<int64_t> last_fps_ns{0};
        static uint64_t last_frames = 0;
        static uint64_t last_draws = 0;
        int64_t now_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
                             std::chrono::steady_clock::now().time_since_epoch())
                             .count();
        int64_t prev_ns = last_fps_ns.load(std::memory_order_relaxed);
        if (prev_ns == 0) {
            last_fps_ns.store(now_ns, std::memory_order_relaxed);
        } else if (now_ns - prev_ns >= 500000000LL) {
            double dt = static_cast<double>(now_ns - prev_ns) * 1e-9;
            uint64_t cur_d = g_total_draw_count.load(std::memory_order_relaxed);
            uint32_t fps10 = static_cast<uint32_t>(std::round(((fnum - last_frames) / dt) * 10.0));
            uint32_t dps = static_cast<uint32_t>(std::round((cur_d - last_draws) / dt));
            g_fps_x10.store(fps10, std::memory_order_relaxed);
            g_draws_per_sec.store(dps, std::memory_order_relaxed);
            last_frames = fnum;
            last_draws = cur_d;
            last_fps_ns.store(now_ns, std::memory_order_relaxed);
        }
        g_last_present_ns.store(now_ns, std::memory_order_relaxed);
        alloc_log::on_present(fnum, vk::VkContext::now_ns());
        vk::perf_hint::on_present(now_ns, g_stat_gpu_busy_ns.load(std::memory_order_relaxed),
                                  g_paced_period_ns.load(std::memory_order_relaxed));
        alloc_log::note_cpu(fnum);
        maybe_save_pipeline_cache();
        maybe_dump_buffer_ranges(fnum);
        bisect_tick(fnum);
        log_frame_pacing(fnum, g_total_draw_count.load(std::memory_order_relaxed));
        skin_stats::maybe_log(now_ns, fnum);
        bufcopy_stats::maybe_log(now_ns, fnum);
        lrz_stats::maybe_log(now_ns, fnum);
        cs_tg_stats::maybe_log(now_ns, fnum);
        if (!ok || fnum <= 5 || (fnum % 120) == 0) {
            CYP_LOGI(kTag, "Present frame #%llu (idx=%u, ok=%d, fps=%.1f, total_draws=%llu, swap_draws=%llu)",
                     static_cast<unsigned long long>(fnum),
                     pp.image_index, ok ? 1 : 0,
                     static_cast<double>(g_fps_x10.load(std::memory_order_relaxed)) / 10.0,
                     static_cast<unsigned long long>(g_total_draw_count.load(std::memory_order_relaxed)),
                     static_cast<unsigned long long>(g_swap_draw_count.load(std::memory_order_relaxed)));
            // Shader translation summary, only when new functions were translated since the last one.
            uint64_t shader_total = shader_translation_total();
            if (g_last_logged_shader_total.exchange(shader_total, std::memory_order_relaxed) != shader_total) {
                log_shader_translation_stats();
            }
        }
    }
}
