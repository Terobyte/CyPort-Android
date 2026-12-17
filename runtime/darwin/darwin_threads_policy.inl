// darwin_threads.cpp, part: thread policy, QoS, affinity, thread creation.
// Included verbatim by darwin_threads.cpp at its original position: one translation unit,
// so everything above the include is visible here.

// --- Thread policy (runtime audit D4 / D2, thread_policy.hpp) -------------------------------------------------------
// QoS classes -> Linux nice (darwin_pthread_set_qos_class_self_np, below), the runtime threads' policy (D4a), the
// big-core affinity experiment (D4b), the CPU count the game is told (D4c) and the staged sched_yield (D2). Kept in
// this file so it has no link dependency beyond darwin_sync.cpp and the logger (tests/test_darwin builds it so).
namespace {

std::atomic<uint64_t> g_qos_calls{0}, g_qos_applied{0}, g_qos_failed{0};
std::atomic<bool> g_qos_enabled{true};

constexpr int kQosUserInteractive = 0x21;
constexpr int kQosUserInitiated = 0x19;

int qos_to_nice(int qos, bool* known) {
    *known = true;
    switch (qos) {
        case 0x21: return -4;
        case 0x19: return -2;
        case 0x15: return 0;
        case 0x00: return 0;
        case 0x11: return 4;
        case 0x09: return 10;
        default: *known = false; return 0;
    }
}

// A/B switches (thread_policy.hpp). Written once at start, before the game's threads run; read relaxed.
std::atomic<bool> g_rt_policy{true};        // D4a, new default
std::atomic<bool> g_big_affinity{false};    // D4b, experiment
std::atomic<int> g_cpu_count_override{0};   // D4c, experiment (0 = system)
std::atomic<bool> g_staged_yield{false};    // D2, experiment

// 10 us: a deadline sleep of the pacer or the completion thread ends within ~10 us of its deadline instead of up to
// Android's 50 us foreground default, while wake-ups within the same 10 us can still be merged by the kernel.
constexpr long kRuntimeTimerSlackNs = 10'000;
constexpr uint32_t kPolicyLogLimit = 32;

std::atomic<uint64_t> g_rt_threads{0}, g_rt_refused{0};
std::atomic<uint64_t> g_binds{0}, g_bind_failed{0}, g_unbinds{0}, g_children_unbound{0}, g_inherit_resets{0};
std::atomic<uint32_t> g_bind_logs{0}, g_rt_logs{0}, g_inherit_logs{0};
std::atomic<bool> g_main_thread_bound{false};
std::atomic<bool> g_policy_logged{false};
thread_local bool t_big_bound = false;  // this thread carries a big-core binding of ours

// --- CPU layout (D4b): core classes from sysfs, read once -----------------------------------------------------------
struct CpuLayout {
    int cpus = 0;             // cpuN directories present (cpu0 .. cpu(N-1))
    cpu_set_t big{};          // every core of a faster class than the slowest one (empty with a single class)
    int big_count = 0;
    bool by_khz = true;       // classes by cpuinfo_max_freq; false = by cpu_capacity (the clock files are closed)
    char classes[256] = "";  // "0-1 2.02 GHz, 5-6 2.80 GHz, 2-4 3.01 GHz, 7 3.21 GHz" (slowest first)
    char big_list[64] = "";  // "2-7"
};

uint64_t read_sys_u64(const char* path) {
    const int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return 0;
    char b[32];
    const ssize_t n = read(fd, b, sizeof(b) - 1);
    close(fd);
    if (n <= 0) return 0;
    b[n] = '\0';
    return std::strtoull(b, nullptr, 10);
}

// "0-1,5" for {0, 1, 5} (sorted input).
void cpu_list_text(const std::vector<int>& cpus, char* out, size_t cap) {
    size_t off = 0;
    out[0] = '\0';
    for (size_t i = 0; i < cpus.size();) {
        size_t j = i;
        while (j + 1 < cpus.size() && cpus[j + 1] == cpus[j] + 1) ++j;
        const int n = (i == j) ? std::snprintf(out + off, cap - off, "%s%d", off ? "," : "", cpus[i])
                               : std::snprintf(out + off, cap - off, "%s%d-%d", off ? "," : "", cpus[i], cpus[j]);
        if (n < 0 || static_cast<size_t>(n) >= cap - off) break;
        off += static_cast<size_t>(n);
        i = j + 1;
    }
}

void cpu_set_text(const cpu_set_t& s, char* out, size_t cap) {
    std::vector<int> v;
    for (int c = 0; c < 64; ++c) {
        if (CPU_ISSET(c, &s)) v.push_back(c);
    }
    cpu_list_text(v, out, cap);
}

// Classes by maximum clock, as the "Thread scheduling (M2)" log line builds them (cpu_capacity when the cpufreq
// files cannot be read). Never hard-coded: the phones the game runs on differ (8s Gen 4: 0-1 2.0 GHz, 5-6 2.8 GHz,
// 2-4 3.0 GHz, 7 3.2 GHz in log 20261201_000213).
const CpuLayout& cpu_layout() {
    static CpuLayout s_layout;
    static std::once_flag s_once;
    std::call_once(s_once, [] {
        CpuLayout& l = s_layout;
        CPU_ZERO(&l.big);
        std::vector<std::pair<int, uint64_t>> cpus;  // (cpu, key)
        char path[96];
        for (int c = 0; c < 64; ++c) {
            std::snprintf(path, sizeof(path), "/sys/devices/system/cpu/cpu%d", c);
            if (access(path, F_OK) != 0) break;
            std::snprintf(path, sizeof(path), "/sys/devices/system/cpu/cpu%d/cpufreq/cpuinfo_max_freq", c);
            cpus.emplace_back(c, read_sys_u64(path));
        }
        l.cpus = static_cast<int>(cpus.size());
        if (std::all_of(cpus.begin(), cpus.end(), [](const std::pair<int, uint64_t>& p) { return p.second == 0; })) {
            l.by_khz = false;
            for (auto& p : cpus) {
                std::snprintf(path, sizeof(path), "/sys/devices/system/cpu/cpu%d/cpu_capacity", p.first);
                p.second = read_sys_u64(path);
            }
        }
        std::vector<uint64_t> keys;
        for (const auto& p : cpus) {
            if (p.second != 0) keys.push_back(p.second);
        }
        std::sort(keys.begin(), keys.end());
        keys.erase(std::unique(keys.begin(), keys.end()), keys.end());
        size_t off = 0;
        const size_t cap = sizeof(l.classes);
        // Unreadable cores (key 0) come first as "unknown": they are never counted as big.
        for (size_t k = 0; k <= keys.size(); ++k) {
            const uint64_t key = (k == 0) ? 0 : keys[k - 1];
            std::vector<int> members;
            for (const auto& p : cpus) {
                if (p.second == key) members.push_back(p.first);
            }
            if (members.empty()) continue;
            char list[64];
            cpu_list_text(members, list, sizeof(list));
            int n = 0;
            if (key == 0) {
                n = std::snprintf(l.classes + off, cap - off, "%s%s unknown", off ? ", " : "", list);
            } else if (l.by_khz) {
                n = std::snprintf(l.classes + off, cap - off, "%s%s %.2f GHz", off ? ", " : "", list,
                                  static_cast<double>(key) * 1e-6);
            } else {
                n = std::snprintf(l.classes + off, cap - off, "%s%s capacity %llu", off ? ", " : "", list,
                                  static_cast<unsigned long long>(key));
            }
            if (n > 0 && static_cast<size_t>(n) < cap - off) off += static_cast<size_t>(n);
            if (key != 0 && key != keys.front()) {
                for (int c : members) CPU_SET(c, &l.big);
            }
        }
        l.big_count = CPU_COUNT(&l.big);
        cpu_set_text(l.big, l.big_list, sizeof(l.big_list));
    });
    return s_layout;
}

// The cores the process may use: the mask of its main thread (the Java UI thread). That is the app's cpuset, or the
// launcher's "CPU cores" mask, which jni_bridge applies to every thread. The UI thread asks for no QoS class, so it
// never carries a big-core binding of ours; if it ever did, every core the layout saw stands in.
void base_mask(cpu_set_t* out) {
    CPU_ZERO(out);
    if (!g_main_thread_bound.load(std::memory_order_relaxed) &&
        sched_getaffinity(getpid(), sizeof(*out), out) == 0 && CPU_COUNT(out) > 0) {
        return;
    }
    CPU_ZERO(out);
    const int n = std::max(1, cpu_layout().cpus);
    for (int c = 0; c < n; ++c) CPU_SET(c, out);
}

// D4b: binds the calling thread to the big cores it may use. `why` names the request in the log. Own threads may be
// rebound without any permission; a core outside the app's cpuset is refused by the kernel (EINVAL), which is logged.
void bind_self_to_big(const char* why) {
    const CpuLayout& l = cpu_layout();
    char name[32];
    current_thread_name(name, sizeof(name));
    const pid_t tid = gettid();
    if (l.big_count == 0) {
        static std::atomic<bool> s_logged{false};
        if (!s_logged.exchange(true, std::memory_order_relaxed)) {
            CYP_LOGW("CYP_THR", "Big-core affinity (experiment): sysfs shows no faster core class (%d cores: %s); '%s' "
                     "(tid %d, %s) and every other thread stay unbound (logged once)", l.cpus,
                     l.classes[0] ? l.classes : "nothing readable", name, static_cast<int>(tid), why);
        }
        return;
    }
    cpu_set_t base, want;
    base_mask(&base);
    CPU_AND(&want, &base, &l.big);
    if (CPU_COUNT(&want) == 0) {
        static std::atomic<bool> s_logged{false};
        if (!s_logged.exchange(true, std::memory_order_relaxed)) {
            char base_txt[64];
            cpu_set_text(base, base_txt, sizeof(base_txt));
            CYP_LOGW("CYP_THR", "Big-core affinity (experiment): the process may only use cores %s, none of the big "
                     "cores %s (launcher CPU mask?); '%s' (tid %d, %s) stays unbound (logged once)", base_txt,
                     l.big_list, name, static_cast<int>(tid), why);
        }
        return;
    }
    const int rc = sched_setaffinity(0, sizeof(want), &want);
    const int err = rc != 0 ? errno : 0;
    if (rc == 0) {
        t_big_bound = true;
        g_binds.fetch_add(1, std::memory_order_relaxed);
        if (tid == getpid()) g_main_thread_bound.store(true, std::memory_order_relaxed);
    } else {
        g_bind_failed.fetch_add(1, std::memory_order_relaxed);
    }
    if (g_bind_logs.fetch_add(1, std::memory_order_relaxed) < kPolicyLogLimit) {
        char want_txt[64];
        cpu_set_text(want, want_txt, sizeof(want_txt));
        if (rc == 0) {
            CYP_LOGI("CYP_THR", "Big-core affinity (experiment): '%s' (tid %d, %s) bound to cores %s (first %u logged)",
                     name, static_cast<int>(tid), why, want_txt, kPolicyLogLimit);
        } else {
            CYP_LOGW("CYP_THR", "Big-core affinity (experiment): '%s' (tid %d, %s): sched_setaffinity(cores %s) "
                     "FAILED: errno %d %s; the thread stays where it was (first %u logged)", name,
                     static_cast<int>(tid), why, want_txt, err, std::strerror(err), kPolicyLogLimit);
        }
    }
}

// D4b: undoes bind_self_to_big (the thread asked for a lower QoS class).
void unbind_self(const char* why) {
    if (!t_big_bound) return;
    cpu_set_t base;
    base_mask(&base);
    const int rc = sched_setaffinity(0, sizeof(base), &base);
    const int err = rc != 0 ? errno : 0;
    if (rc == 0) {
        t_big_bound = false;
        g_unbinds.fetch_add(1, std::memory_order_relaxed);
    } else {
        g_bind_failed.fetch_add(1, std::memory_order_relaxed);
    }
    if (g_bind_logs.fetch_add(1, std::memory_order_relaxed) < kPolicyLogLimit) {
        char name[32], base_txt[64];
        current_thread_name(name, sizeof(name));
        cpu_set_text(base, base_txt, sizeof(base_txt));
        if (rc == 0) {
            CYP_LOGI("CYP_THR", "Big-core affinity (experiment): '%s' (tid %d, %s) unbound, cores %s again (first %u "
                     "logged)", name, static_cast<int>(gettid()), why, base_txt, kPolicyLogLimit);
        } else {
            CYP_LOGW("CYP_THR", "Big-core affinity (experiment): '%s' (tid %d, %s): unbinding to cores %s FAILED: "
                     "errno %d %s (first %u logged)", name, static_cast<int>(gettid()), why, base_txt, err,
                     std::strerror(err), kPolicyLogLimit);
        }
    }
}

// One line with every switch, and the CPU layout, once the log file is open (the launcher sets the switches before).
void log_thread_policy_once() {
    if (g_policy_logged.load(std::memory_order_relaxed)) return;
    if (get_log_file_fd() < 0) return;
    if (g_policy_logged.exchange(true, std::memory_order_relaxed)) return;
    const CpuLayout& l = cpu_layout();
    const bool qos = g_qos_enabled.load(std::memory_order_relaxed);
    bool known = false;
    const int rt_nice = qos ? qos_to_nice(kQosUserInteractive, &known) : 0;
    const int over = g_cpu_count_override.load(std::memory_order_relaxed);
    const long sys = sysconf(_SC_NPROCESSORS_ONLN);
    char rt[96], cpus[96];
    if (g_rt_policy.load(std::memory_order_relaxed)) {
        std::snprintf(rt, sizeof(rt), "on (new): nice %d + timer slack %ld us", rt_nice, kRuntimeTimerSlackNs / 1000);
    } else {
        std::snprintf(rt, sizeof(rt), "off (old path: inherited nice and timer slack)");
    }
    if (over > 0) {
        std::snprintf(cpus, sizeof(cpus), "%d (EXPERIMENT override; the system has %ld online)", over, sys);
    } else {
        std::snprintf(cpus, sizeof(cpus), "%d usable by the process (%ld online; no override)",
                      device::usable_cpu_count(), sys);
    }
    CYP_LOGI("CYP_THR", "Thread policy (runtime A/B, audit D4/D2): runtime threads %s | big-core affinity of QoS "
             "user-interactive/initiated threads: %s | CPU count told to the game: %s | sched_yield: %s | QoS classes "
             "-> nice: %s", rt, g_big_affinity.load(std::memory_order_relaxed) ? "ON (experiment)" : "off", cpus,
             g_staged_yield.load(std::memory_order_relaxed)
                 ? "STAGED (experiment): ~300 ns pause x4, then sched_yield to the 64th call in a row, then 50 us sleeps"
                 : "plain (each call is sched_yield)",
             qos ? "on" : "off (cyport_no_qos)");
    CYP_LOGI("CYP_THR", "CPU layout (%s): %s | big cores (all but the slowest class): %s (%d of %d)",
             l.by_khz ? "cpuinfo_max_freq" : "cpu_capacity", l.classes[0] ? l.classes : "nothing readable",
             l.big_count ? l.big_list : "none", l.big_count, l.cpus);
}

}  // namespace

void set_runtime_thread_policy(bool enabled) {
    g_rt_policy.store(enabled, std::memory_order_relaxed);
    CYP_LOGI("CYP_THR", "Thread policy: runtime threads %s", enabled ? "interactive priority + 10 us timer slack (new)"
                                                                       : "inherit priority and timer slack (old path)");
    log_thread_policy_once();
}

void set_big_core_affinity(bool enabled) {
    g_big_affinity.store(enabled, std::memory_order_relaxed);
    CYP_LOGI("CYP_THR", "Thread policy: big-core affinity of interactive QoS threads %s",
             enabled ? "ON (experiment)" : "off");
    log_thread_policy_once();
}

void set_reported_cpu_count(int count) {
    const int n = std::clamp(count, 0, 256);
    g_cpu_count_override.store(n, std::memory_order_relaxed);
    CYP_LOGI("CYP_THR", "Thread policy: CPU count told to the game %d%s (the system has %ld online)", n,
             n ? " (experiment)" : " = the cores the process may use", sysconf(_SC_NPROCESSORS_ONLN));
    log_thread_policy_once();
}

void set_staged_yield(bool enabled) {
    g_staged_yield.store(enabled, std::memory_order_relaxed);
    CYP_LOGI("CYP_THR", "Thread policy: sched_yield %s", enabled ? "STAGED (experiment)" : "plain");
    log_thread_policy_once();
}

// Without the experiment override: the cores this process may use, not the online count, so a phone with a different
// core count, or a launcher "CPU cores" mask, sizes the game's worker pools to the cores its threads can really run on.
// The mask is applied before the game starts (GameActivity -> nativeSetCpuAffinity), and the engine asks at start.
int reported_cpu_count() {
    if (const int over = g_cpu_count_override.load(std::memory_order_relaxed); over > 0) return over;
    return device::usable_cpu_count();
}

bool reported_cpu_count_is_override() { return g_cpu_count_override.load(std::memory_order_relaxed) > 0; }

extern "C" int darwin_reported_cpu_count() { return reported_cpu_count(); }

void apply_runtime_thread_policy(const char* role) {
    log_thread_policy_once();
    g_rt_threads.fetch_add(1, std::memory_order_relaxed);
    const char* r = role ? role : "?";
    char name[32];
    current_thread_name(name, sizeof(name));
    const pid_t tid = gettid();
    errno = 0;
    const int prev_nice = getpriority(PRIO_PROCESS, static_cast<id_t>(tid));
    const bool prev_nice_known = errno == 0;
    const int prev_slack = prctl(PR_GET_TIMERSLACK, 0, 0, 0, 0);
    if (!g_rt_policy.load(std::memory_order_relaxed)) {
        // Old path: nothing changes. Under the affinity experiment the thread must still not keep a big-core binding
        // inherited from a bound creator: without the policy it is not one of the interactive threads.
        reset_inherited_affinity();
        if (g_rt_logs.fetch_add(1, std::memory_order_relaxed) < kPolicyLogLimit) {
            CYP_LOGI("CYP_THR", "Runtime thread '%s' (tid %d, %s): thread policy off (old path), keeps the inherited "
                     "nice %d%s and timer slack %d ns (first %u logged)", name, static_cast<int>(tid), r, prev_nice,
                     prev_nice_known ? "" : " (unread)", prev_slack, kPolicyLogLimit);
        }
        return;
    }
    // The game's QoS USER_INTERACTIVE threads (GameThread, redDispatcher1-7) run at this nice; at nice 0 the present
    // and completion threads lost the CPU to them under load (audit D4: "waiting for a core" 60 ms/s on the pacer).
    // Lowering nice below 0 needs RLIMIT_NICE, which Android's init raises for every process (setrlimit nice 40 40),
    // so it is allowed for the app's own threads; a refusal is logged with its errno.
    bool known = false;
    const int want_nice = g_qos_enabled.load(std::memory_order_relaxed) ? qos_to_nice(kQosUserInteractive, &known) : 0;
    const int nrc = setpriority(PRIO_PROCESS, static_cast<id_t>(tid), want_nice);
    const int nerr = nrc != 0 ? errno : 0;
    const int src = prctl(PR_SET_TIMERSLACK, static_cast<unsigned long>(kRuntimeTimerSlackNs), 0, 0, 0);
    const int serr = src != 0 ? errno : 0;
    if (nrc != 0 || src != 0) g_rt_refused.fetch_add(1, std::memory_order_relaxed);
    if (g_rt_logs.fetch_add(1, std::memory_order_relaxed) < kPolicyLogLimit) {
        if (nrc == 0 && src == 0) {
            CYP_LOGI("CYP_THR", "Runtime thread policy: '%s' (tid %d, %s): nice %d%s -> %d, timer slack %d -> %ld ns "
                     "(first %u logged)", name, static_cast<int>(tid), r, prev_nice, prev_nice_known ? "" : "?",
                     want_nice, prev_slack, kRuntimeTimerSlackNs, kPolicyLogLimit);
        } else {
            CYP_LOGW("CYP_THR", "Runtime thread policy: '%s' (tid %d, %s): nice %d%s -> %d %s%s%s, timer slack %d -> "
                     "%ld ns %s%s%s (first %u logged)", name, static_cast<int>(tid), r, prev_nice,
                     prev_nice_known ? "" : "?", want_nice, nrc ? "REFUSED (errno " : "ok", nrc ? std::strerror(nerr) : "",
                     nrc ? ")" : "", prev_slack, kRuntimeTimerSlackNs, src ? "REFUSED (errno " : "ok",
                     src ? std::strerror(serr) : "", src ? ")" : "", kPolicyLogLimit);
        }
    }
    if (g_big_affinity.load(std::memory_order_relaxed)) bind_self_to_big(r);  // logs its own line
}

void reset_inherited_affinity() {
    if (!g_big_affinity.load(std::memory_order_relaxed)) return;
    cpu_set_t cur, base, big_part;
    if (sched_getaffinity(0, sizeof(cur), &cur) != 0) return;
    base_mask(&base);
    if (CPU_EQUAL(&cur, &base)) return;
    // Only a binding of ours is dropped: a mask with a core outside the big cores was set by someone else.
    const CpuLayout& l = cpu_layout();
    CPU_AND(&big_part, &cur, &l.big);
    if (l.big_count == 0 || !CPU_EQUAL(&big_part, &cur)) return;
    const int rc = sched_setaffinity(0, sizeof(base), &base);
    const int err = rc != 0 ? errno : 0;
    if (rc == 0) {
        t_big_bound = false;
        g_inherit_resets.fetch_add(1, std::memory_order_relaxed);
    }
    if (g_inherit_logs.fetch_add(1, std::memory_order_relaxed) < 8) {
        char name[32], base_txt[64];
        current_thread_name(name, sizeof(name));
        cpu_set_text(base, base_txt, sizeof(base_txt));
        CYP_LOGI("CYP_THR", "Big-core affinity (experiment): '%s' (tid %d) inherited a big-core binding from its "
                 "creator; %s cores %s%s%s (first 8 logged)", name, static_cast<int>(gettid()),
                 rc == 0 ? "back on" : "FAILED to set", base_txt, rc ? ": " : "", rc ? std::strerror(err) : "");
    }
}

extern "C" int darwin_pthread_create(
    pthread_t* thread,
    const DarwinPthreadAttr* attr,
    void* (*start_routine)(void*),
    void* arg) {
    log_thread_policy_once();
    const pthread_attr_t* nattr =
        (attr && attr->sig == kReadySig) ? reinterpret_cast<const pthread_attr_t*>(attr->opaque) : nullptr;
    // D4b: a new thread inherits its creator's CPU mask. GameThread asks for QoS user-interactive before it starts
    // most of the game's threads, so under the experiment it would pass its big-core binding on to all of them: the
    // creator is unbound around the call (two sched_setaffinity calls per created thread, a rare event).
    cpu_set_t bound;
    bool rebind = false;
    if (t_big_bound && sched_getaffinity(0, sizeof(bound), &bound) == 0) {
        cpu_set_t base;
        base_mask(&base);
        rebind = sched_setaffinity(0, sizeof(base), &base) == 0;
        if (!rebind) {
            const int err = errno;
            static std::atomic<bool> s_logged{false};
            if (!s_logged.exchange(true, std::memory_order_relaxed)) {
                CYP_LOGW("CYP_THR", "Big-core affinity (experiment): unbinding the creator before pthread_create failed "
                         "(errno %d %s): the new thread inherits the binding (logged once)", err, std::strerror(err));
            }
        }
    }
    int rc = pthread_create(thread, nattr, start_routine, arg);
    if (rebind) {
        if (sched_setaffinity(0, sizeof(bound), &bound) != 0) {
            t_big_bound = false;  // left on the base mask
            g_bind_failed.fetch_add(1, std::memory_order_relaxed);
        }
        if (rc == 0) g_children_unbound.fetch_add(1, std::memory_order_relaxed);
    }
    CYP_LOGI("CYP_THR", "pthread_create(start=%p) -> rc=%d", reinterpret_cast<void*>(start_routine), rc);
    return linux_errno_to_darwin(rc);
}

// Darwin pthread_setname_np takes ONLY 1 argument (const char*), unlike Linux (2 args)!
extern "C" int darwin_pthread_setname_np(const char* name) {
    if (!name) return 0;
    char truncated[16];
    std::strncpy(truncated, name, 15);
    truncated[15] = '\0';
    return linux_errno_to_darwin(pthread_setname_np(pthread_self(), truncated));
}

// --- QoS classes -> Linux nice ---------------------------------------------------------------------------------
// Until 0.1.95 pthread_set_qos_class_self_np did nothing (silently): every game thread ran at nice 0, so the
// scheduler could not tell the frame's threads from background work. Darwin QoS classes map to nice values (lower =
// more CPU under contention); the game's own choice is logged once per class and thread name.
//   QOS_CLASS_USER_INTERACTIVE 0x21 -> -4   USER_INITIATED 0x19 -> -2   DEFAULT 0x15 / UNSPECIFIED 0 -> 0
//   QOS_CLASS_UTILITY 0x11 -> +4            BACKGROUND 0x09 -> +10
// relative_priority (0..-15 inside a class) is ignored. Marker file cyport_no_qos (next to the game folder, read
// by the runner) keeps every thread at nice 0 for an A/B run. (g_qos_* and qos_to_nice are defined with the thread
// policy above.) Under the big-core affinity experiment (D4b) the interactive classes also bind the thread to the
// big cores, and a lower class unbinds it.

extern "C" void darwin_set_qos_mapping_enabled(bool enabled) {
    g_qos_enabled.store(enabled, std::memory_order_relaxed);
}

extern "C" int darwin_pthread_set_qos_class_self_np(int qos_class, int relative_priority) {
    log_thread_policy_once();
    g_qos_calls.fetch_add(1, std::memory_order_relaxed);
    bool known = false;
    const int nice_val = qos_to_nice(qos_class, &known);
    const bool disabled = !g_qos_enabled.load(std::memory_order_relaxed);
    const pid_t tid = static_cast<pid_t>(syscall(SYS_gettid));
    int rc = 0;
    int err = 0;
    if (known && !disabled) {
        rc = setpriority(PRIO_PROCESS, static_cast<id_t>(tid), nice_val);
        err = rc ? errno : 0;
        (rc == 0 ? g_qos_applied : g_qos_failed).fetch_add(1, std::memory_order_relaxed);
    }
    static std::atomic<uint32_t> s_logs{0};
    if (s_logs.fetch_add(1, std::memory_order_relaxed) < 48) {
        char name[32] = "?";
        pthread_getname_np(pthread_self(), name, sizeof(name));
        CYP_LOGI("CYP_THR", "pthread_set_qos_class_self_np(qos=0x%x, relpri=%d) on '%s' (tid %d) -> %s nice %d%s", qos_class,
                 relative_priority, name, static_cast<int>(tid),
                 !known ? "UNKNOWN class, kept at" : disabled ? "mapping off, kept at" : rc == 0 ? "set" : "FAILED to set",
                 known && !disabled ? nice_val : 0, err == EACCES || err == EPERM ? " (not permitted)" : "");
    }
    if (known && g_big_affinity.load(std::memory_order_relaxed)) {
        if (qos_class == kQosUserInteractive || qos_class == kQosUserInitiated) {
            if (!t_big_bound) {
                bind_self_to_big(qos_class == kQosUserInteractive ? "QoS user-interactive" : "QoS user-initiated");
            }
        } else {
            unbind_self("QoS below user-initiated");
        }
    }
    return 0;
}

extern "C" uint32_t darwin_pthread_mach_thread_np(pthread_t thr) {
    return static_cast<uint32_t>(static_cast<uintptr_t>(thr) & 0xFFFFFFFFu);
}
