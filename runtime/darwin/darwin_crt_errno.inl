// darwin_crt.cpp, part: ErrnoSync libc shims, stdio, pthread keys, sched requests.
// Included verbatim by darwin_crt.cpp at its original position: one translation unit,
// so everything above the include is visible here.

// --- errno of the libc calls bound straight to bionic -------------------------------------------------------------
// Those calls set bionic's errno, but the game reads errno through ___error(), which is the separate Darwin errno
// (darwin_errno_fs.cpp). Until phase 1 a failing socket(), strtol(), fseek(), ... left the game reading a stale
// value. ErrnoSync<fn, mode>::call clears bionic's errno, calls fn and, when the call failed by `mode` and set
// errno, stores the translated value as the Darwin errno. Success leaves the Darwin errno alone, as Apple's libc does.
enum class Fails {
    kMinusOne,  // -1 / EOF (int, long, ssize_t, off_t, time_t)
    kNull,      // nullptr
    kNonZero,   // setvbuf
    kErrnoSet,  // errno is the only report (strto*: ERANGE / EINVAL)
};

template <Fails M, typename R>
bool call_failed(R r) {
    if constexpr (M == Fails::kMinusOne) {
        return r == static_cast<R>(-1);
    } else if constexpr (M == Fails::kNull) {
        return r == nullptr;
    } else if constexpr (M == Fails::kNonZero) {
        return r != 0;
    } else {
        (void)r;
        return true;
    }
}

template <auto Fn, Fails M>
struct ErrnoSync;

template <typename R, typename... A, R (*Fn)(A...), Fails M>
struct ErrnoSync<Fn, M> {
    static R call(A... args) {
        errno = 0;
        R r = Fn(args...);
        if (errno != 0 && call_failed<M>(r)) sync_darwin_errno_from_host();
        return r;
    }
};

template <typename R, typename... A, R (*Fn)(A...) noexcept, Fails M>
struct ErrnoSync<Fn, M> {
    static R call(A... args) {
        errno = 0;
        R r = Fn(args...);
        if (errno != 0 && call_failed<M>(r)) sync_darwin_errno_from_host();
        return r;
    }
};

template <auto Fn, Fails M>
constexpr auto errno_synced = &ErrnoSync<Fn, M>::call;

// fread / fwrite report an error by a short count (errno set) and the end of file by a short count without errno.
size_t darwin_fread(void* ptr, size_t size, size_t n, FILE* f) {
    errno = 0;
    size_t r = std::fread(ptr, size, n, f);
    if (r < n && errno != 0) sync_darwin_errno_from_host();
    return r;
}

size_t darwin_fwrite(const void* ptr, size_t size, size_t n, FILE* f) {
    errno = 0;
    size_t r = std::fwrite(ptr, size, n, f);
    if (r < n && errno != 0) sync_darwin_errno_from_host();
    return r;
}

// perror prints the errno the game sees (Darwin's), not bionic's.
void darwin_perror(const char* s) {
    const char* msg = darwin_strerror(*darwin_errno_ptr());
    if (s && *s) {
        std::fprintf(stderr, "%s: %s\n", s, msg);
    } else {
        std::fprintf(stderr, "%s\n", msg);
    }
}

// pthread calls that return an error number: the number is translated (Linux EAGAIN 11 is Darwin EDEADLK).
int darwin_pthread_join(pthread_t th, void** ret) {
    CYP_LOGI("CYP_CRT", "pthread_join(th=%p)", reinterpret_cast<void*>(th));
    return linux_errno_to_darwin(pthread_join(th, ret));
}

int darwin_pthread_detach(pthread_t th) {
    return linux_errno_to_darwin(pthread_detach(th));
}

// Darwin's pthread_key_t is an unsigned long (8 bytes), bionic's an int: all 8 bytes of the game's key are written.
int darwin_pthread_key_create(unsigned long* key, void (*destructor)(void*)) {
    pthread_key_t k{};
    int r = pthread_key_create(&k, destructor);
    if (r == 0 && key) *key = static_cast<unsigned long>(static_cast<uint32_t>(k));
    return linux_errno_to_darwin(r);
}

int darwin_pthread_key_delete(unsigned long key) {
    return linux_errno_to_darwin(pthread_key_delete(static_cast<pthread_key_t>(key)));
}

int darwin_pthread_setspecific(unsigned long key, const void* value) {
    return linux_errno_to_darwin(pthread_setspecific(static_cast<pthread_key_t>(key), value));
}

// --- thread scheduling requests (accepted, not applied yet; logged) ------------------------------------------------
constexpr uint32_t kSchedLogLimit = 16;
std::atomic<uint32_t> g_setschedparam_logs{0}, g_cancel_logs{0}, g_prio_range_logs{0};

// Name of `th` for the log. Only the calling thread is looked up: bionic aborts on a pthread_t of a thread that is
// gone, and a log line must not be able to kill the game.
void describe_thread(pthread_t th, char* buf, size_t n) {
    if (pthread_equal(th, pthread_self())) {
        char name[32] = "?";
        pthread_getname_np(th, name, sizeof(name));
        std::snprintf(buf, n, "'%s' (self)", name);
    } else {
        std::snprintf(buf, n, "other thread %p", reinterpret_cast<void*>(th));
    }
}

const char* darwin_policy_name(int policy) {
    switch (policy) {  // Darwin: SCHED_OTHER 1, SCHED_RR 2, SCHED_FIFO 4
        case 1: return "SCHED_OTHER";
        case 2: return "SCHED_RR";
        case 4: return "SCHED_FIFO";
        default: return "unknown";
    }
}

int darwin_pthread_setschedparam(pthread_t th, int policy, const sched_param* param) {
    if (g_setschedparam_logs.fetch_add(1, std::memory_order_relaxed) < kSchedLogLimit) {
        char who[64];
        describe_thread(th, who, sizeof(who));
        CYP_LOGI(kTag, "pthread_setschedparam(%s, policy=%d %s, priority=%d) caller=%p: not applied (first %u logged)",
                 who, policy, darwin_policy_name(policy), param ? param->sched_priority : -1,
                 __builtin_return_address(0), kSchedLogLimit);
    }
    return 0;
}

// Deferred cancellation is not implemented: the request is logged and reported as accepted (behaviour so far).
int darwin_pthread_cancel(pthread_t th) {
    if (g_cancel_logs.fetch_add(1, std::memory_order_relaxed) < kSchedLogLimit) {
        char who[64];
        describe_thread(th, who, sizeof(who));
        CYP_LOGW(kTag, "pthread_cancel(%s) caller=%p: cancellation is not implemented, the thread runs on (first %u "
                 "logged)", who, __builtin_return_address(0), kSchedLogLimit);
    }
    return 0;
}

// Darwin's libpthread returns default_priority -16 / +16 (15 / 47) for every policy. The Darwin policy numbers
// (OTHER 1, RR 2, FIFO 4) mean other policies to bionic (1 = SCHED_FIFO -> 1..99), so they are not passed on.
int darwin_sched_get_priority_min(int policy) {
    if (g_prio_range_logs.fetch_add(1, std::memory_order_relaxed) < 4) {
        CYP_LOGI(kTag, "sched_get_priority_min(%d %s) -> 15 caller=%p", policy, darwin_policy_name(policy),
                 __builtin_return_address(0));
    }
    return 15;
}

int darwin_sched_get_priority_max(int policy) {
    if (g_prio_range_logs.fetch_add(1, std::memory_order_relaxed) < 4) {
        CYP_LOGI(kTag, "sched_get_priority_max(%d %s) -> 47 caller=%p", policy, darwin_policy_name(policy),
                 __builtin_return_address(0));
    }
    return 47;
}

uintptr_t g_stack_chk_guard = 0x595A4D3244323037ULL;
uint32_t g_mach_task_self = 0x103u;
FILE* g_stdinp = nullptr;
FILE* g_stdoutp = nullptr;
FILE* g_stderrp = nullptr;
fenv_t g_fe_dfl_env{};

}  // namespace
