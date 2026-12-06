// darwin_threads.cpp, part: os_unfair_lock, os_sync, sched_yield, mach time / semaphores.
// Included verbatim by darwin_threads.cpp at its original position: one translation unit,
// so everything above the include is visible here.

// --- os_unfair_lock & os_sync ---
// Lock word: 0 free, 1 held, 2 held with possible sleepers (private futex on the word), in both A/B modes, so the
// mode only decides whether a contended lock spins first (darwin_sync.cpp, audit D8). The flags the game passes are
// logged once per distinct value in both modes; trylock and unlock are the same code in both.
namespace {
void legacy_unfair_lock_lock(uint32_t* lock) {
    auto* a = reinterpret_cast<std::atomic<uint32_t>*>(lock);
    uint32_t expected = 0;
    if (a->compare_exchange_strong(expected, 1, std::memory_order_acquire)) {
        return;
    }
    while (a->exchange(2, std::memory_order_acquire) != 0) {
        syscall(SYS_futex, lock, FUTEX_WAIT_PRIVATE, 2, nullptr, nullptr, 0);
    }
}
}  // namespace

extern "C" void darwin_os_unfair_lock_lock_with_flags(uint32_t* lock, uint32_t options) {
    if (legacy_sync()) {
        unfair_lock_note_flags(options, __builtin_return_address(0));
        legacy_unfair_lock_lock(lock);
        return;
    }
    unfair_lock_lock(lock, options, __builtin_return_address(0));
}

extern "C" bool darwin_os_unfair_lock_trylock(uint32_t* lock) {
    return unfair_lock_trylock(lock);
}

extern "C" void darwin_os_unfair_lock_unlock(uint32_t* lock) {
    unfair_lock_unlock(lock);
}

// os_sync_wait_on_address / os_sync_wake_by_address_any / _all (<os/os_sync_wait_on_address.h>, macOS 14.4).
// Darwin contract:
//   wait: blocks while *addr == value (4- or 8-byte, naturally aligned). Returns >= 0 when woken or when the value
//         already differs (the count of threads still waiting, best effort); -1 with errno EINVAL (size, alignment),
//         EFAULT or EINTR otherwise.
//   wake: 0 when a waiter was woken, -1 with ENOENT when nobody waited.
//   OS_SYNC_*_SHARED (flag 1): the address may be shared between processes (not supported, see os_sync_futex).
// 4-byte waits are a futex on the address itself. Linux futexes are 32-bit only, so 8-byte waits park on the
// sequence word of a hashed bucket (a parking lot): the waiter registers in the bucket, reads the sequence, then
// compares the full 64-bit value; a waker bumps the sequence and wakes the whole bucket, so a hash collision can
// cause a spurious wake-up (allowed by the contract: callers re-check) but never a lost one.
namespace {

constexpr uint32_t kOsSyncShared = 1;
constexpr size_t kOsSyncBuckets = 256;

struct alignas(64) OsSyncBucket {
    std::atomic<uint32_t> seq{0};       // futex word of 8-byte waiters
    std::atomic<uint32_t> waiters64{0};  // threads parked on seq
    std::atomic<uint32_t> waiters32{0};  // threads in a 4-byte futex wait on an address hashed here (return value)
};
OsSyncBucket g_os_sync_buckets[kOsSyncBuckets];

OsSyncBucket& os_sync_bucket(const void* addr) {
    const uint64_t a = reinterpret_cast<uintptr_t>(addr) >> 2;
    return g_os_sync_buckets[(a * 0x9E3779B97F4A7C15ULL) >> 56];
}

// Each distinct (operation, size, flags) combination is logged once, with its call site.
std::atomic<uint32_t> g_os_sync_combos_logged{0};

void log_os_sync_combo_once(int op, size_t size, uint32_t flags, const void* addr, const void* caller) {
    static constexpr const char* kOps[] = {"os_sync_wait_on_address", "os_sync_wake_by_address_any",
                                           "os_sync_wake_by_address_all"};
    const unsigned size_idx = size == 4 ? 0u : size == 8 ? 1u : 2u;
    const unsigned flags_idx = flags == 0 ? 0u : flags == kOsSyncShared ? 1u : 2u;
    const uint32_t bit = 1u << (static_cast<unsigned>(op) * 9u + size_idx * 3u + flags_idx);
    if (g_os_sync_combos_logged.load(std::memory_order_relaxed) & bit) return;
    if (g_os_sync_combos_logged.fetch_or(bit, std::memory_order_relaxed) & bit) return;
    char name[32];
    current_thread_name(name, sizeof(name));
    CYP_LOGI("CYP_THR", "%s first use with size=%zu flags=0x%x: addr=%p on '%s' caller=%p%s", kOps[op], size, flags,
             addr, name, caller,
             size_idx == 2 ? " -> EINVAL (size must be 4 or 8)"
             : flags_idx == 2 ? " (unknown flag bits ignored)"
             : flags_idx == 1 ? " (SHARED: served by a process-private futex, works inside this process only)"
                              : "");
}

bool os_sync_args_valid(const void* addr, size_t size) {
    return addr && (size == 4 || size == 8) && (reinterpret_cast<uintptr_t>(addr) & (size - 1)) == 0;
}

// Always a process-private futex, as before phase 1: the game shares no memory with another process, and a
// private futex skips the shared-key page lookup. A SHARED flag is logged by log_os_sync_combo_once.
long os_sync_futex(void* word, int op, uint32_t val) {
    return syscall(SYS_futex, word, op | FUTEX_PRIVATE_FLAG, val, nullptr, nullptr, 0);
}

}  // namespace

extern "C" int darwin_os_sync_wait_on_address(void* addr, uint64_t value, size_t size, uint32_t flags) {
    log_os_sync_combo_once(0, size, flags, addr, __builtin_return_address(0));
    if (!os_sync_args_valid(addr, size)) {
        *darwin_errno_ptr() = kDarwinEINVAL;
        return -1;
    }
    OsSyncBucket& b = os_sync_bucket(addr);
    long r = 0;
    int err = 0;
    if (size == 4) {
        b.waiters32.fetch_add(1, std::memory_order_relaxed);
        r = os_sync_futex(addr, FUTEX_WAIT, static_cast<uint32_t>(value));
        err = r < 0 ? errno : 0;
        const uint32_t left = b.waiters32.fetch_sub(1, std::memory_order_relaxed) - 1;
        if (r == 0 || err == EAGAIN) return static_cast<int>(left);  // woken, or the value already differed
    } else {
        b.waiters64.fetch_add(1, std::memory_order_seq_cst);
        const uint32_t seq = b.seq.load(std::memory_order_seq_cst);
        const uint64_t cur = reinterpret_cast<std::atomic<uint64_t>*>(addr)->load(std::memory_order_seq_cst);
        if (cur != value) {
            return static_cast<int>(b.waiters64.fetch_sub(1, std::memory_order_relaxed) - 1);
        }
        r = os_sync_futex(&b.seq, FUTEX_WAIT, seq);
        err = r < 0 ? errno : 0;
        const uint32_t left = b.waiters64.fetch_sub(1, std::memory_order_relaxed) - 1;
        if (r == 0 || err == EAGAIN) return static_cast<int>(left);  // woken, or the sequence moved on
    }
    errno = err;
    sync_darwin_errno_from_host();  // EINTR / EFAULT
    return -1;
}

namespace {

int os_sync_wake(int op, void* addr, size_t size, uint32_t flags, const void* caller) {
    log_os_sync_combo_once(op, size, flags, addr, caller);
    if (!os_sync_args_valid(addr, size)) {
        *darwin_errno_ptr() = kDarwinEINVAL;
        return -1;
    }
    const bool all = op == 2;
    if (size == 4) {
        long r = os_sync_futex(addr, FUTEX_WAKE, all ? static_cast<uint32_t>(INT32_MAX) : 1u);
        if (r < 0) {
            sync_darwin_errno_from_host();
            return -1;
        }
        if (r == 0) {
            *darwin_errno_ptr() = kDarwinENOENT;
            return -1;
        }
        return 0;
    }
    OsSyncBucket& b = os_sync_bucket(addr);
    // Orders the caller's store to *addr before the sequence bump (pairs with the waiter's seq_cst loads).
    std::atomic_thread_fence(std::memory_order_seq_cst);
    b.seq.fetch_add(1, std::memory_order_seq_cst);
    if (b.waiters64.load(std::memory_order_seq_cst) == 0) {
        // Nobody parked in this bucket, so nobody waits on addr. (A waiter on another address of the bucket makes
        // this return 0 where Darwin would say ENOENT: the bucket cannot tell the addresses apart.)
        *darwin_errno_ptr() = kDarwinENOENT;
        return -1;
    }
    // Whole bucket even for wake_any: waking one thread could pick a waiter of another address in the bucket.
    long r = os_sync_futex(&b.seq, FUTEX_WAKE, static_cast<uint32_t>(INT32_MAX));
    if (r < 0) {
        sync_darwin_errno_from_host();
        return -1;
    }
    return 0;
}

}  // namespace

extern "C" int darwin_os_sync_wake_by_address_any(void* addr, size_t size, uint32_t flags) {
    return os_sync_wake(1, addr, size, flags, __builtin_return_address(0));
}

extern "C" int darwin_os_sync_wake_by_address_all(void* addr, size_t size, uint32_t flags) {
    return os_sync_wake(2, addr, size, flags, __builtin_return_address(0));
}

// --- sched_yield (runtime audit D2) -----------------------------------------------------------------------------------
// The engine calls sched_yield from 842 places, one of them an endless wait loop. On the kernel's EEVDF scheduler a
// yield is either an empty system call (~1 us, nothing else runnable on the core) or it moves the thread behind every
// other runnable thread for up to a whole slice (~3 ms). Staged mode (experiment, set_staged_yield):
//   calls 1..4 of a run      pause ~300 ns in user space (isb loop on the virtual counter), no system call: the
//                            waited-for value often changes within that time and nobody else wanted the core anyway;
//   calls 5..64              sched_yield, as before;
//   calls 65..               sleep 50 us: a wait that went through 64 yields is not about to end, and the sleep gives
//                            the core away for a bounded time instead of spinning on yields.
// A "run" is consecutive calls from one call site on one thread with less than 20 us between the return of one call
// and the next call (a wait loop only re-checks its condition in between); a later call, or one from another call
// site, starts a new run. Both modes count the calls of each stage and the call sites of runs that went past 64 calls
// (the "Darwin yield" line, with darwin_thread_stats); the plain mode is the old sched_yield plus those counters.
namespace {

constexpr uint32_t kYieldPauseCalls = 4;
constexpr uint32_t kYieldSyscallCalls = 64;
constexpr uint64_t kYieldPauseNs = 300;
constexpr long kYieldSleepNs = 50'000;
constexpr uint64_t kYieldRunGapNs = 20'000;
constexpr uint32_t kYieldShards = 16;
constexpr size_t kYieldSites = 32;

inline void yield_cpu_relax() {
#if defined(__aarch64__)
    asm volatile("isb sy" ::: "memory");  // a short pause that, unlike `yield`, really delays the next instruction
#else
    std::atomic_signal_fence(std::memory_order_seq_cst);
#endif
}

// The arm64 virtual counter (what the vDSO's clock_gettime reads; 19.2 MHz on Snapdragon): no system call.
inline uint64_t yield_clock() {
#if defined(__aarch64__)
    uint64_t v;
    asm volatile("mrs %0, cntvct_el0" : "=r"(v));
    return v;
#else
    timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<uint64_t>(ts.tv_sec) * 1000000000ULL + static_cast<uint64_t>(ts.tv_nsec);
#endif
}

uint64_t yield_clock_hz() {
    static std::atomic<uint64_t> s_hz{0};
    uint64_t hz = s_hz.load(std::memory_order_relaxed);
    if (hz != 0) return hz;
#if defined(__aarch64__)
    asm volatile("mrs %0, cntfrq_el0" : "=r"(hz));
    if (hz < 1000000ULL || hz > 10000000000ULL) hz = 19200000ULL;  // nonsense from firmware: assume Qualcomm's
#else
    hz = 1000000000ULL;
#endif
    s_hz.store(hz, std::memory_order_relaxed);
    return hz;
}

uint64_t yield_ticks(uint64_t ns) { return std::max<uint64_t>(1, ns * yield_clock_hz() / 1000000000ULL); }

// Counters in 16 cache-line shards (a thread keeps its shard): threads that yield in a loop do not fight over one line.
struct alignas(64) YieldShard {
    std::atomic<uint64_t> calls{0}, pauses{0}, syscalls{0}, sleeps{0}, long_runs{0};
};
YieldShard g_yield_shards[kYieldShards];
std::atomic<uint32_t> g_yield_next_shard{0};

// Call sites (return addresses: the game is mapped at its link address, so these are the vm addresses of
// work/cp2077_export_labels.tsv) of runs that went past kYieldSyscallCalls calls.
struct YieldSite {
    std::atomic<uintptr_t> caller{0};
    std::atomic<uint64_t> long_runs{0}, sleeps{0};
};
YieldSite g_yield_sites[kYieldSites];
std::atomic<uint64_t> g_yield_sites_full{0};

YieldSite* yield_site(uintptr_t caller) {
    for (YieldSite& s : g_yield_sites) {
        uintptr_t c = s.caller.load(std::memory_order_acquire);
        if (c == 0 && (s.caller.compare_exchange_strong(c, caller, std::memory_order_acq_rel) || c == caller)) {
            return &s;
        }
        if (c == caller) return &s;
    }
    g_yield_sites_full.fetch_add(1, std::memory_order_relaxed);
    return nullptr;
}

struct YieldThread {
    uint64_t last = 0;        // yield_clock() when the previous call returned
    uintptr_t caller = 0;     // its call site
    uint32_t run = 0;         // calls in the current run
    uint32_t shard = UINT32_MAX;
};
thread_local YieldThread t_yield;

inline void bump(std::atomic<uint64_t>& c) { c.fetch_add(1, std::memory_order_relaxed); }

struct YieldTotals {
    uint64_t calls = 0, pauses = 0, syscalls = 0, sleeps = 0, long_runs = 0;
};

YieldTotals yield_totals() {
    YieldTotals t;
    for (const YieldShard& s : g_yield_shards) {
        t.calls += s.calls.load(std::memory_order_relaxed);
        t.pauses += s.pauses.load(std::memory_order_relaxed);
        t.syscalls += s.syscalls.load(std::memory_order_relaxed);
        t.sleeps += s.sleeps.load(std::memory_order_relaxed);
        t.long_runs += s.long_runs.load(std::memory_order_relaxed);
    }
    return t;
}

// One "Darwin yield" line per statistics interval (called with the "Darwin threads" line), plus the affinity counters
// while that experiment is on.
void log_yield_stats() {
    static std::mutex s_mtx;
    static YieldTotals s_prev;
    static uint64_t s_prev_ns = 0;
    std::lock_guard lock(s_mtx);
    timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    const uint64_t now_ns = static_cast<uint64_t>(ts.tv_sec) * 1000000000ULL + static_cast<uint64_t>(ts.tv_nsec);
    const double secs = s_prev_ns ? static_cast<double>(now_ns - s_prev_ns) * 1e-9 : 0.0;
    const YieldTotals n = yield_totals();
    const YieldTotals p = s_prev;
    s_prev = n;
    s_prev_ns = now_ns;
    auto d = [](uint64_t a, uint64_t b) { return static_cast<unsigned long long>(a - b); };
    // The call sites of long runs over the whole run, most sleeps (or most long runs) first.
    struct Site {
        uintptr_t caller;
        uint64_t long_runs, sleeps;
    };
    std::vector<Site> sites;
    for (const YieldSite& s : g_yield_sites) {
        const uintptr_t c = s.caller.load(std::memory_order_acquire);
        if (c == 0) break;
        sites.push_back({c, s.long_runs.load(std::memory_order_relaxed), s.sleeps.load(std::memory_order_relaxed)});
    }
    std::sort(sites.begin(), sites.end(), [](const Site& a, const Site& b) {
        return a.sleeps != b.sleeps ? a.sleeps > b.sleeps : a.long_runs > b.long_runs;
    });
    char sites_txt[512];
    size_t off = 0;
    sites_txt[0] = '\0';
    for (size_t i = 0; i < sites.size() && i < 8; ++i) {
        const int k = std::snprintf(sites_txt + off, sizeof(sites_txt) - off, "%s%p %llu/%llu", i ? ", " : "",
                                    reinterpret_cast<void*>(sites[i].caller),
                                    static_cast<unsigned long long>(sites[i].long_runs),
                                    static_cast<unsigned long long>(sites[i].sleeps));
        if (k < 0 || static_cast<size_t>(k) >= sizeof(sites_txt) - off) break;
        off += static_cast<size_t>(k);
    }
    const unsigned long long full = static_cast<unsigned long long>(g_yield_sites_full.load(std::memory_order_relaxed));
    char aff[256] = "";
    if (g_big_affinity.load(std::memory_order_relaxed)) {
        std::snprintf(aff, sizeof(aff), " | big-core affinity (run): %llu bound, %llu unbound, %llu failed, %llu "
                      "threads started unbound by a bound creator, %llu inherited bindings dropped",
                      static_cast<unsigned long long>(g_binds.load(std::memory_order_relaxed)),
                      static_cast<unsigned long long>(g_unbinds.load(std::memory_order_relaxed)),
                      static_cast<unsigned long long>(g_bind_failed.load(std::memory_order_relaxed)),
                      static_cast<unsigned long long>(g_children_unbound.load(std::memory_order_relaxed)),
                      static_cast<unsigned long long>(g_inherit_resets.load(std::memory_order_relaxed)));
    }
    if (g_staged_yield.load(std::memory_order_relaxed)) {
        CYP_LOGI("CYP_THR", "Darwin yield %.1fs: %llu sched_yield calls, STAGED: %llu paused ~%llu ns in user space, %llu "
                 "sched_yield, %llu slept %ld us; %llu runs went past %u calls in a row | call sites of long runs "
                 "(whole run, vm address runs/sleeps): %s%s%s",
                 secs, d(n.calls, p.calls), d(n.pauses, p.pauses), static_cast<unsigned long long>(kYieldPauseNs),
                 d(n.syscalls, p.syscalls), d(n.sleeps, p.sleeps), kYieldSleepNs / 1000, d(n.long_runs, p.long_runs),
                 kYieldSyscallCalls, sites.empty() ? "none" : sites_txt, full ? " (+ sites not tracked)" : "", aff);
    } else {
        CYP_LOGI("CYP_THR", "Darwin yield %.1fs: %llu sched_yield calls (plain, staged mode off); %llu runs went past %u "
                 "calls in a row (staged mode would sleep there) | call sites of long runs (whole run, vm address "
                 "runs): %s%s%s",
                 secs, d(n.calls, p.calls), d(n.long_runs, p.long_runs), kYieldSyscallCalls,
                 sites.empty() ? "none" : sites_txt, full ? " (+ sites not tracked)" : "", aff);
    }
}

}  // namespace

extern "C" int darwin_sched_yield() {
    const uintptr_t caller = reinterpret_cast<uintptr_t>(__builtin_return_address(0));
    YieldThread& t = t_yield;
    if (t.shard == UINT32_MAX) t.shard = g_yield_next_shard.fetch_add(1, std::memory_order_relaxed) % kYieldShards;
    YieldShard& sh = g_yield_shards[t.shard];
    bump(sh.calls);
    static const uint64_t s_gap_ticks = yield_ticks(kYieldRunGapNs);
    if (caller != t.caller || yield_clock() - t.last > s_gap_ticks) t.run = 0;
    t.caller = caller;
    if (t.run < UINT32_MAX) ++t.run;
    const uint32_t n = t.run;
    if (n == kYieldSyscallCalls + 1) {
        bump(sh.long_runs);
        if (YieldSite* s = yield_site(caller)) bump(s->long_runs);
    }
    if (!g_staged_yield.load(std::memory_order_relaxed)) {
        bump(sh.syscalls);
        sched_yield();
    } else if (n <= kYieldPauseCalls) {
        bump(sh.pauses);
        static const uint64_t s_pause_ticks = yield_ticks(kYieldPauseNs);
        const uint64_t t0 = yield_clock();
        do {
            yield_cpu_relax();
        } while (yield_clock() - t0 < s_pause_ticks);
    } else if (n <= kYieldSyscallCalls) {
        bump(sh.syscalls);
        sched_yield();
    } else {
        bump(sh.sleeps);
        if (YieldSite* s = yield_site(caller)) bump(s->sleeps);
        const timespec ts{0, kYieldSleepNs};
        nanosleep(&ts, nullptr);  // EINTR (the stall sampler's signal) only shortens this one sleep
    }
    t.last = yield_clock();
    return 0;
}

// --- Mach time & Mach semaphores ---
extern "C" uint64_t darwin_mach_absolute_time() {
    timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<uint64_t>(ts.tv_sec) * 1000000000ULL + static_cast<uint64_t>(ts.tv_nsec);
}

extern "C" int darwin_mach_timebase_info(DarwinMachTimebaseInfo* info) {
    if (info) {
        info->numer = 1;
        info->denom = 1;
    }
    return 0;
}

extern "C" int darwin_clock_gettime(int clk_id, DarwinTimespec* tp) {
    // Darwin: CLOCK_REALTIME=0, CLOCK_MONOTONIC_RAW=4, CLOCK_MONOTONIC_RAW_APPROX=5, CLOCK_MONOTONIC=6,
    // CLOCK_UPTIME_RAW=8, CLOCK_UPTIME_RAW_APPROX=9, CLOCK_PROCESS_CPUTIME_ID=12, CLOCK_THREAD_CPUTIME_ID=16.
    clockid_t lclk = CLOCK_REALTIME;
    if (clk_id == 4 || clk_id == 5 || clk_id == 6 || clk_id == 8 || clk_id == 9) {
        lclk = CLOCK_MONOTONIC;
    } else if (clk_id == 12) {
        lclk = CLOCK_PROCESS_CPUTIME_ID;
    } else if (clk_id == 16) {
        lclk = CLOCK_THREAD_CPUTIME_ID;
    } else if (clk_id != 0) {
        static std::atomic<int> s_warned{0};
        if (s_warned.fetch_add(1, std::memory_order_relaxed) < 4) {
            CYP_LOGW("CYP_SYS", "clock_gettime: unknown Darwin clock id %d, using CLOCK_REALTIME", clk_id);
        }
    }
    timespec ts{};
    int r = clock_gettime(lclk, &ts);
    if (r < 0) {
        sync_darwin_errno_from_host();
        return r;
    }
    if (tp) {
        tp->tv_sec = ts.tv_sec;
        tp->tv_nsec = ts.tv_nsec;
    }
    return 0;
}

// Mach semaphores: semaphore_create / destroy / signal / wait are all the game imports (checked in the binary and in
// its four dylibs). Until 0.1.95 every semaphore_signal / semaphore_wait took one process-wide mutex to look the name
// up. Now the table is read without a lock: fixed-size chunks of atomic slots that are allocated under the mutex and
// never freed or moved. A destroyed semaphore object is kept and reused by a later create, so a thread that raced
// with the destroy touches a valid (if unrelated) object instead of freed memory.
// Stage 2 (audit D3): the semaphore is a FutexSemaphore (darwin_sync.hpp): semaphore_signal hands its count to ONE
// waiter, with no system call when nobody sleeps; bionic's sem_post woke every waiter, which then fought over the one
// count. The sem_t stays for Runtime A/B "old"; each object keeps the mode it was created in.
namespace {
constexpr int kKernSuccess = 0;
constexpr int kKernNoSpace = 3;
constexpr int kKernInvalidArgument = 4;
constexpr int kKernFailure = 5;
constexpr int kKernInvalidName = 15;
constexpr int kKernTerminated = 37;

struct MachSemaphore {
    FutexSemaphore fsem{0, SemKind::Mach};
    sem_t legacy_sem{};
    std::atomic<uint32_t> generation{0};  // bumped by semaphore_destroy: the waiters it releases get KERN_TERMINATED
    std::atomic<uint32_t> use_state{0};   // active callers inside signal/wait
    std::atomic<bool> legacy{false};
    bool legacy_initialized = false;
};

constexpr uint32_t kSemChunkBits = 10;
constexpr uint32_t kSemChunkSize = 1u << kSemChunkBits;
constexpr uint32_t kSemMaxChunks = 256;  // 262144 names
struct SemChunk {
    std::atomic<MachSemaphore*> slots[kSemChunkSize];
};
std::atomic<SemChunk*> g_sem_chunks[kSemMaxChunks];
std::mutex g_sem_table_mtx;        // create / destroy only
uint32_t g_sem_next = 1;           // name 0 is MACH_PORT_NULL (guarded by g_sem_table_mtx)
std::vector<uint32_t> g_sem_free_names;
std::vector<MachSemaphore*> g_sem_free_objs;
std::atomic<uint64_t> g_sem_signals{0}, g_sem_waits{0}, g_sem_created{0}, g_sem_bad{0};

void sem_release_user(MachSemaphore* s) {
    s->use_state.fetch_sub(1, std::memory_order_acq_rel);
}

struct SemUserGuard {
    MachSemaphore* s = nullptr;
    ~SemUserGuard() {
        if (s) sem_release_user(s);
    }
};

MachSemaphore* sem_lookup_acquire(uint32_t name, uint32_t* out_gen = nullptr) {
    std::lock_guard lock(g_sem_table_mtx);
    const uint32_t ci = name >> kSemChunkBits;
    if (ci >= kSemMaxChunks) return nullptr;
    SemChunk* c = g_sem_chunks[ci].load(std::memory_order_relaxed);
    if (!c) return nullptr;
    MachSemaphore* s = c->slots[name & (kSemChunkSize - 1)].load(std::memory_order_relaxed);
    if (!s) return nullptr;
    s->use_state.fetch_add(1, std::memory_order_relaxed);
    if (out_gen) *out_gen = s->generation.load(std::memory_order_relaxed);
    return s;
}

// A name with no semaphore: counted and logged with the caller (first 8). xnu's port_name_to_semaphore answers
// KERN_INVALID_ARGUMENT for MACH_PORT_NULL and KERN_INVALID_NAME for a dead name; the legacy path always said 15.
int sem_bad_name(const char* op, uint32_t name, const void* caller) {
    const bool legacy = legacy_sync();
    const int kr = (!legacy && name == 0) ? kKernInvalidArgument : kKernInvalidName;
    if (g_sem_bad.fetch_add(1, std::memory_order_relaxed) < 8) {
        char tname[32];
        current_thread_name(tname, sizeof(tname));
        CYP_LOGW("CYP_THR", "%s(%u): no such semaphore, on '%s' caller=%p -> %d (first 8 logged)", op, name, tname,
                 caller, kr);
    }
    return kr;
}
}  // namespace

extern "C" void darwin_thread_stats(uint64_t out[6]) {
    out[0] = g_sem_signals.load(std::memory_order_relaxed);
    out[1] = g_sem_waits.load(std::memory_order_relaxed);
    out[2] = g_sem_created.load(std::memory_order_relaxed);
    out[3] = g_qos_calls.load(std::memory_order_relaxed);
    out[4] = g_qos_applied.load(std::memory_order_relaxed);
    out[5] = g_qos_failed.load(std::memory_order_relaxed);
    // The metal statistics thread calls this once per log interval, right before its "Darwin threads" line: the
    // futex counters go to a "Darwin sync" line beside it, the sched_yield counters to a "Darwin yield" line.
    log_thread_policy_once();
    log_sync_stats();
    log_yield_stats();
}

extern "C" int darwin_mach_semaphore_create(uint32_t /*task*/, uint32_t* out_sem, int policy, int value) {
    log_sync_mode_once();
    const bool legacy = legacy_sync();
    if (!legacy && (!out_sem || value < 0)) {  // xnu semaphore_create: a negative value is KERN_INVALID_ARGUMENT
        static std::atomic<uint32_t> s_logs{0};
        if (s_logs.fetch_add(1, std::memory_order_relaxed) < 8) {
            CYP_LOGW("CYP_THR", "semaphore_create(out=%p, policy=%d, value=%d) caller=%p -> KERN_INVALID_ARGUMENT "
                     "(first 8 logged)", static_cast<void*>(out_sem), policy, value, __builtin_return_address(0));
        }
        return kKernInvalidArgument;
    }
    std::lock_guard lock(g_sem_table_mtx);
    MachSemaphore* sem = nullptr;
    // Reuse a destroyed object only once no thread is inside signal/wait and (on futex mode) the semaphore is idle.
    for (size_t i = g_sem_free_objs.size(); i-- > 0;) {
        MachSemaphore* cand = g_sem_free_objs[i];
        if (cand->use_state.load(std::memory_order_acquire) == 0 && (legacy || cand->fsem.idle())) {
            sem = cand;
            g_sem_free_objs.erase(g_sem_free_objs.begin() + static_cast<std::ptrdiff_t>(i));
            break;
        }
    }
    if (!sem) sem = new MachSemaphore();
    if (legacy) {
        if (sem->legacy_initialized) {
            sem_destroy(&sem->legacy_sem);
            sem->legacy_initialized = false;
        }
        if (sem_init(&sem->legacy_sem, 0, static_cast<unsigned int>(value)) != 0) {
            g_sem_free_objs.push_back(sem);
            return kKernFailure;
        }
        sem->legacy_initialized = true;
    } else {
        sem->fsem.reset(value);
    }
    sem->legacy.store(legacy, std::memory_order_relaxed);
    uint32_t name = 0;
    if (!g_sem_free_names.empty()) {
        name = g_sem_free_names.back();
        g_sem_free_names.pop_back();
    } else if ((g_sem_next >> kSemChunkBits) < kSemMaxChunks) {
        name = g_sem_next++;
    } else {
        CYP_LOGE("CYP_THR", "semaphore_create: name table full (%u semaphores alive)", g_sem_next);
        g_sem_free_objs.push_back(sem);
        return kKernNoSpace;
    }
    const uint32_t ci = name >> kSemChunkBits;
    SemChunk* c = g_sem_chunks[ci].load(std::memory_order_relaxed);
    if (!c) {
        c = new SemChunk();
        g_sem_chunks[ci].store(c, std::memory_order_release);
    }
    c->slots[name & (kSemChunkSize - 1)].store(sem, std::memory_order_release);
    g_sem_created.fetch_add(1, std::memory_order_relaxed);
    *out_sem = name;
    return kKernSuccess;
}

extern "C" int darwin_mach_semaphore_destroy(uint32_t /*task*/, uint32_t sem_id) {
    std::lock_guard lock(g_sem_table_mtx);
    const uint32_t ci = sem_id >> kSemChunkBits;
    SemChunk* c = ci < kSemMaxChunks ? g_sem_chunks[ci].load(std::memory_order_relaxed) : nullptr;
    MachSemaphore* sem =
        c ? c->slots[sem_id & (kSemChunkSize - 1)].exchange(nullptr, std::memory_order_acq_rel) : nullptr;
    if (!sem) {
        if (legacy_sync()) return kKernSuccess;  // the pre-stage-2 answer
        return sem_bad_name("semaphore_destroy", sem_id, __builtin_return_address(0));
    }
    // Release both blocked waiters and callers that pinned the object just before destroy.
    sem->generation.fetch_add(1, std::memory_order_release);
    const uint32_t active = sem->use_state.load(std::memory_order_acquire);
    if (sem->legacy.load(std::memory_order_relaxed)) {
        for (uint32_t i = 0; i < active; ++i) sem_post(&sem->legacy_sem);
    } else {
        const uint32_t n = sem->fsem.signal_all();
        for (uint32_t i = n; i < active; ++i) sem->fsem.signal();
        if (n > 0) {
            static std::atomic<uint32_t> s_logs{0};
            if (s_logs.fetch_add(1, std::memory_order_relaxed) < 8) {
                CYP_LOGW("CYP_THR", "semaphore_destroy(%u) caller=%p: %u thread(s) still waiting, released with "
                         "KERN_TERMINATED (first 8 logged)", sem_id, __builtin_return_address(0), n);
            }
        }
    }
    g_sem_free_objs.push_back(sem);  // reused only when use_state == 0 and fsem.idle()
    g_sem_free_names.push_back(sem_id);
    return kKernSuccess;
}

extern "C" int darwin_mach_semaphore_signal(uint32_t sem_id) {
    SemUserGuard guard{sem_lookup_acquire(sem_id)};
    MachSemaphore* s = guard.s;
    if (!s) return sem_bad_name("semaphore_signal", sem_id, __builtin_return_address(0));
    g_sem_signals.fetch_add(1, std::memory_order_relaxed);
    if (s->legacy.load(std::memory_order_relaxed)) {
        sem_post(&s->legacy_sem);
        return kKernSuccess;
    }
    s->fsem.signal();  // KERN_SUCCESS whether or not a thread was waiting, as xnu's semaphore_signal
    return kKernSuccess;
}

// An interrupted wait (EINTR) is retried inside, never reported: Darwin answers KERN_ABORTED (14) there, and a retry
// is the same as the signal handler having run just before the call.
extern "C" int darwin_mach_semaphore_wait(uint32_t sem_id) {
    uint32_t gen = 0;
    SemUserGuard guard{sem_lookup_acquire(sem_id, &gen)};
    MachSemaphore* s = guard.s;
    if (!s) return sem_bad_name("semaphore_wait", sem_id, __builtin_return_address(0));
    g_sem_waits.fetch_add(1, std::memory_order_relaxed);
    if (s->generation.load(std::memory_order_acquire) != gen) return kKernTerminated;
    if (s->legacy.load(std::memory_order_relaxed)) {
        while (sem_wait(&s->legacy_sem) != 0 && errno == EINTR) {}
    } else {
        s->fsem.wait();
    }
    return s->generation.load(std::memory_order_acquire) == gen ? kKernSuccess : kKernTerminated;
}

// thread_policy_set flavors (THREAD_EXTENDED_POLICY 1, TIME_CONSTRAINT 2, PRECEDENCE 3, AFFINITY 4, ...) have no
// Linux equivalent that an app may set; the requests are logged (first 24) so that it is known what the game asks.
extern "C" int darwin_thread_policy_set(uint32_t thr, uint32_t flavor, void* policy, uint32_t count) {
    static std::atomic<uint32_t> s_logs{0};
    if (s_logs.fetch_add(1, std::memory_order_relaxed) < 24) {
        char name[32] = "?";
        pthread_getname_np(pthread_self(), name, sizeof(name));
        const auto* p = static_cast<const int32_t*>(policy);
        CYP_LOGI("CYP_THR", "thread_policy_set(thread=0x%x, flavor=%u, count=%u, data=[%d %d %d %d]) from '%s': not "
                 "applied (no Linux equivalent)", thr, flavor, count, (p && count > 0) ? p[0] : 0,
                 (p && count > 1) ? p[1] : 0, (p && count > 2) ? p[2] : 0, (p && count > 3) ? p[3] : 0, name);
    }
    return 0;
}

// --- ___chkstk_darwin: x9 contains byte size to probe down from sp; preserves all regs ---
#if defined(__aarch64__)
extern "C" void darwin_chkstk_darwin();
__asm__(
    ".text\n"
    ".align 4\n"
    ".global darwin_chkstk_darwin\n"
    ".type darwin_chkstk_darwin, %function\n"
    "darwin_chkstk_darwin:\n"
    "  stp x10, x11, [sp, #-16]!\n"
    "  add x10, sp, #16\n"
    "  mov x11, x9\n"
    "1:\n"
    "  cmp x11, #4096\n"
    "  b.le 2f\n"
    "  sub x10, x10, #4096\n"
    "  ldr xzr, [x10]\n"
    "  sub x11, x11, #4096\n"
    "  b 1b\n"
    "2:\n"
    "  ldp x10, x11, [sp], #16\n"
    "  ret\n"
);
#else
extern "C" void darwin_chkstk_darwin() {}
#endif
