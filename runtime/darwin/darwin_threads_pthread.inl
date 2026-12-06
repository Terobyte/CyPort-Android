// darwin_threads.cpp, part: pthread mutex / cond / rwlock / once / attr.
// Included verbatim by darwin_threads.cpp at its original position: one translation unit,
// so everything above the include is visible here.

// --- pthread mutex ---
extern "C" int darwin_pthread_mutexattr_init(DarwinPthreadMutexAttr* attr) {
    std::memset(attr, 0, sizeof(*attr));
    attr->sig = kReadySig;
    return linux_errno_to_darwin(pthread_mutexattr_init(reinterpret_cast<pthread_mutexattr_t*>(attr->opaque)));
}

extern "C" int darwin_pthread_mutexattr_destroy(DarwinPthreadMutexAttr* attr) {
    return linux_errno_to_darwin(pthread_mutexattr_destroy(reinterpret_cast<pthread_mutexattr_t*>(attr->opaque)));
}

extern "C" int darwin_pthread_mutexattr_settype(DarwinPthreadMutexAttr* attr, int dtype) {
    // Darwin: PTHREAD_MUTEX_NORMAL=0, ERRORCHECK=1, RECURSIVE=2 -> matches Bionic!
    int ltype = PTHREAD_MUTEX_NORMAL;
    if (dtype == 1) ltype = PTHREAD_MUTEX_ERRORCHECK;
    else if (dtype == 2) ltype = PTHREAD_MUTEX_RECURSIVE;
    return linux_errno_to_darwin(pthread_mutexattr_settype(reinterpret_cast<pthread_mutexattr_t*>(attr->opaque), ltype));
}

namespace {

// Calling thread's name for the scheduling / protocol logs below.
void current_thread_name(char* buf, size_t n) {
    std::strncpy(buf, "?", n);
    pthread_getname_np(pthread_self(), buf, n);
}

const char* darwin_sched_policy_name(int policy) {
    switch (policy) {  // Darwin <pthread/sched.h>: SCHED_OTHER 1, SCHED_RR 2, SCHED_FIFO 4
        case 1: return "SCHED_OTHER";
        case 2: return "SCHED_RR";
        case 4: return "SCHED_FIFO";
        default: return "unknown";
    }
}

constexpr uint32_t kSchedLogLimit = 16;
std::atomic<uint32_t> g_protocol_logs{0}, g_attr_policy_logs{0}, g_attr_param_logs{0}, g_attr_getparam_logs{0};
std::atomic<uint64_t> g_pi_mutex_attrs{0};

}  // namespace

// Darwin PTHREAD_PRIO_NONE 0 / INHERIT 1 / PROTECT 2. INHERIT and PROTECT are accepted and logged but the mutex stays
// a plain one: a bionic PI futex mutex would move contention onto the kernel's rt_mutex path (no user-space fast path
// on contention, EPERM on a non-owner unlock) for possibly hot game mutexes, which is not done without a phone run.
// Whether to apply INHERIT is decided from the log in phase 2 (thread policy), see docs/workarounds.md. The first
// calls and the number of INHERIT attributes are logged.
extern "C" int darwin_pthread_mutexattr_setprotocol(DarwinPthreadMutexAttr* attr, int proto) {
    if (g_protocol_logs.fetch_add(1, std::memory_order_relaxed) < kSchedLogLimit) {
        char name[32];
        current_thread_name(name, sizeof(name));
        CYP_LOGI("CYP_THR", "pthread_mutexattr_setprotocol(%p, %d %s) on '%s' caller=%p (first %u logged)",
                 static_cast<void*>(attr), proto,
                 proto == 0 ? "PRIO_NONE" : proto == 1 ? "PRIO_INHERIT (not applied, plain mutex)"
                                          : proto == 2 ? "PRIO_PROTECT (not applied, plain mutex)"
                                                       : "unknown",
                 name, __builtin_return_address(0), kSchedLogLimit);
    }
    if (!attr || attr->sig != kReadySig) return kDarwinEINVAL;
    auto* nattr = reinterpret_cast<pthread_mutexattr_t*>(attr->opaque);
    switch (proto) {
        case 0:
            return linux_errno_to_darwin(pthread_mutexattr_setprotocol(nattr, PTHREAD_PRIO_NONE));
        case 1: {
            const uint64_t n = g_pi_mutex_attrs.fetch_add(1, std::memory_order_relaxed) + 1;
            if ((n & (n - 1)) == 0 && n > kSchedLogLimit) {  // powers of two after the first calls
                CYP_LOGI("CYP_THR", "pthread_mutexattr_setprotocol: %llu PRIO_INHERIT attributes so far (not applied)",
                         static_cast<unsigned long long>(n));
            }
            return 0;
        }
        case 2:
            return 0;
        default:
            return kDarwinEINVAL;
    }
}

extern "C" int darwin_pthread_mutex_init(DarwinPthreadMutex* m, const DarwinPthreadMutexAttr* attr) {
    std::memset(m, 0, sizeof(*m));
    const pthread_mutexattr_t* nattr =
        (attr && attr->sig == kReadySig) ? reinterpret_cast<const pthread_mutexattr_t*>(attr->opaque) : nullptr;
    int r = pthread_mutex_init(reinterpret_cast<pthread_mutex_t*>(m->opaque), nattr);
    if (r == 0) m->sig = kReadySig;
    return linux_errno_to_darwin(r);
}

extern "C" int darwin_pthread_mutex_destroy(DarwinPthreadMutex* m) {
    if (!m || m->sig != kReadySig) return 0;
    int r = pthread_mutex_destroy(reinterpret_cast<pthread_mutex_t*>(m->opaque));
    m->sig = 0;
    return linux_errno_to_darwin(r);
}

extern "C" int darwin_pthread_mutex_lock(DarwinPthreadMutex* m) {
    return linux_errno_to_darwin(pthread_mutex_lock(ensure_mutex(m)));
}

extern "C" int darwin_pthread_mutex_trylock(DarwinPthreadMutex* m) {
    return linux_errno_to_darwin(pthread_mutex_trylock(ensure_mutex(m)));
}

extern "C" int darwin_pthread_mutex_unlock(DarwinPthreadMutex* m) {
    return linux_errno_to_darwin(pthread_mutex_unlock(ensure_mutex(m)));
}

// --- pthread cond ---
extern "C" int darwin_pthread_condattr_init(DarwinPthreadCondAttr* attr) {
    std::memset(attr, 0, sizeof(*attr));
    attr->sig = kReadySig;
    return 0;
}

extern "C" int darwin_pthread_condattr_destroy(DarwinPthreadCondAttr* /*attr*/) {
    return 0;
}

extern "C" int darwin_pthread_cond_init(DarwinPthreadCond* c, const DarwinPthreadCondAttr* /*attr*/) {
    std::memset(c, 0, sizeof(*c));
    auto* heap_cond = new pthread_cond_t;
    int r = pthread_cond_init(heap_cond, nullptr);
    if (r == 0) {
        std::memcpy(c->opaque, &heap_cond, sizeof(heap_cond));
        c->sig = kReadySig;
    } else {
        delete heap_cond;
    }
    return linux_errno_to_darwin(r);
}

extern "C" int darwin_pthread_cond_destroy(DarwinPthreadCond* c) {
    if (!c || c->sig != kReadySig) return 0;
    pthread_cond_t* heap_cond = nullptr;
    std::memcpy(&heap_cond, c->opaque, sizeof(heap_cond));
    int r = 0;
    if (heap_cond) {
        r = pthread_cond_destroy(heap_cond);
        delete heap_cond;
    }
    std::memset(c, 0, sizeof(*c));
    return linux_errno_to_darwin(r);
}

extern "C" int darwin_pthread_cond_wait(DarwinPthreadCond* c, DarwinPthreadMutex* m) {
    return linux_errno_to_darwin(pthread_cond_wait(ensure_cond(c), ensure_mutex(m)));
}

// Darwin's _pthread_cond_wait() treats a NULL time as "no timeout", for the absolute and the relative variant alike.
extern "C" int darwin_pthread_cond_timedwait(DarwinPthreadCond* c, DarwinPthreadMutex* m, const DarwinTimespec* abstime) {
    if (!abstime) return darwin_pthread_cond_wait(c, m);
    timespec ts{abstime->tv_sec, abstime->tv_nsec};
    return linux_errno_to_darwin(pthread_cond_timedwait(ensure_cond(c), ensure_mutex(m), &ts));
}

extern "C" int darwin_pthread_cond_timedwait_relative_np(
    DarwinPthreadCond* c,
    DarwinPthreadMutex* m,
    const DarwinTimespec* reltime) {
    if (!reltime) return darwin_pthread_cond_wait(c, m);
    // A relative wait must not depend on the wall clock (a time sync would stretch or cut it): monotonic deadline.
    timespec now{};
    clock_gettime(CLOCK_MONOTONIC, &now);
    now.tv_sec += reltime->tv_sec;
    now.tv_nsec += reltime->tv_nsec;
    if (now.tv_nsec >= 1000000000L) {
        now.tv_sec += now.tv_nsec / 1000000000L;
        now.tv_nsec %= 1000000000L;
    }
    return linux_errno_to_darwin(pthread_cond_timedwait_monotonic_np(ensure_cond(c), ensure_mutex(m), &now));
}

extern "C" int darwin_pthread_cond_signal(DarwinPthreadCond* c) {
    return linux_errno_to_darwin(pthread_cond_signal(ensure_cond(c)));
}

extern "C" int darwin_pthread_cond_broadcast(DarwinPthreadCond* c) {
    return linux_errno_to_darwin(pthread_cond_broadcast(ensure_cond(c)));
}

// --- pthread rwlock ---
extern "C" int darwin_pthread_rwlock_init(DarwinPthreadRwlock* rw, const void* /*attr*/) {
    std::memset(rw, 0, sizeof(*rw));
    int r = pthread_rwlock_init(reinterpret_cast<pthread_rwlock_t*>(rw->opaque), nullptr);
    if (r == 0) rw->sig = kReadySig;
    return linux_errno_to_darwin(r);
}

extern "C" int darwin_pthread_rwlock_destroy(DarwinPthreadRwlock* rw) {
    if (!rw || rw->sig != kReadySig) return 0;
    int r = pthread_rwlock_destroy(reinterpret_cast<pthread_rwlock_t*>(rw->opaque));
    rw->sig = 0;
    return linux_errno_to_darwin(r);
}

extern "C" int darwin_pthread_rwlock_rdlock(DarwinPthreadRwlock* rw) {
    return linux_errno_to_darwin(pthread_rwlock_rdlock(ensure_rwlock(rw)));
}

extern "C" int darwin_pthread_rwlock_wrlock(DarwinPthreadRwlock* rw) {
    return linux_errno_to_darwin(pthread_rwlock_wrlock(ensure_rwlock(rw)));
}

extern "C" int darwin_pthread_rwlock_unlock(DarwinPthreadRwlock* rw) {
    return linux_errno_to_darwin(pthread_rwlock_unlock(ensure_rwlock(rw)));
}

// --- pthread once ---
extern "C" int darwin_pthread_once(DarwinPthreadOnce* once, void (*init_routine)(void)) {
    constexpr int64_t kOncePending = 1;
    constexpr int64_t kOnceDone = 2;
    auto* state = reinterpret_cast<std::atomic<int64_t>*>(&once->sig);
    if (state->load(std::memory_order_acquire) == kOnceDone) {
        return 0;
    }
    static std::mutex s_once_mtx;
    static std::condition_variable s_once_cv;
    std::unique_lock lock(s_once_mtx);
    while (state->load(std::memory_order_acquire) == kOncePending) {
        s_once_cv.wait(lock);
    }
    const int64_t cur = state->load(std::memory_order_relaxed);
    if (cur == kOnceDone) {
        return 0;
    }
    state->store(kOncePending, std::memory_order_relaxed);
    lock.unlock();
    try {
        if (init_routine) init_routine();
    } catch (...) {
        lock.lock();
        state->store(cur, std::memory_order_release);
        s_once_cv.notify_all();
        throw;
    }
    lock.lock();
    state->store(kOnceDone, std::memory_order_release);
    s_once_cv.notify_all();
    return 0;
}

// --- pthread attr & threads ---
extern "C" int darwin_pthread_attr_init(DarwinPthreadAttr* attr) {
    std::memset(attr, 0, sizeof(*attr));
    attr->sig = kReadySig;
    return linux_errno_to_darwin(pthread_attr_init(reinterpret_cast<pthread_attr_t*>(attr->opaque)));
}

extern "C" int darwin_pthread_attr_destroy(DarwinPthreadAttr* attr) {
    return linux_errno_to_darwin(pthread_attr_destroy(reinterpret_cast<pthread_attr_t*>(attr->opaque)));
}

extern "C" int darwin_pthread_attr_setstacksize(DarwinPthreadAttr* attr, size_t sz) {
    return linux_errno_to_darwin(pthread_attr_setstacksize(reinterpret_cast<pthread_attr_t*>(attr->opaque), sz));
}

extern "C" int darwin_pthread_attr_setdetachstate(DarwinPthreadAttr* attr, int state) {
    // Darwin: PTHREAD_CREATE_JOINABLE=1, PTHREAD_CREATE_DETACHED=2
    // Bionic: PTHREAD_CREATE_JOINABLE=0, PTHREAD_CREATE_DETACHED=1
    int bstate = (state == 2) ? PTHREAD_CREATE_DETACHED : PTHREAD_CREATE_JOINABLE;
    return linux_errno_to_darwin(pthread_attr_setdetachstate(reinterpret_cast<pthread_attr_t*>(attr->opaque), bstate));
}

extern "C" int darwin_pthread_attr_setinheritsched(DarwinPthreadAttr* /*attr*/, int /*inherit*/) {
    return 0;
}

extern "C" int darwin_pthread_attr_getinheritsched(const DarwinPthreadAttr* /*attr*/, int* inherit) {
    if (inherit) *inherit = 1;
    return 0;
}

// Thread scheduling attributes are accepted and not applied (thread policy is a later stage); the first calls are
// logged with the creating thread's name so the game's requests are known.
extern "C" int darwin_pthread_attr_setschedpolicy(DarwinPthreadAttr* attr, int pol) {
    if (g_attr_policy_logs.fetch_add(1, std::memory_order_relaxed) < kSchedLogLimit) {
        char name[32];
        current_thread_name(name, sizeof(name));
        CYP_LOGI("CYP_THR", "pthread_attr_setschedpolicy(%p, %d %s) on '%s' caller=%p: not applied (first %u logged)",
                 static_cast<void*>(attr), pol, darwin_sched_policy_name(pol), name, __builtin_return_address(0),
                 kSchedLogLimit);
    }
    return 0;
}

extern "C" int darwin_pthread_attr_setschedparam(DarwinPthreadAttr* attr, const sched_param* p) {
    if (g_attr_param_logs.fetch_add(1, std::memory_order_relaxed) < kSchedLogLimit) {
        char name[32];
        current_thread_name(name, sizeof(name));
        CYP_LOGI("CYP_THR", "pthread_attr_setschedparam(%p, priority=%d) on '%s' caller=%p: not applied (first %u "
                 "logged)", static_cast<void*>(attr), p ? p->sched_priority : -1, name, __builtin_return_address(0),
                 kSchedLogLimit);
    }
    return 0;
}

// Darwin's default thread priority is 31 (the middle of sched_get_priority_min/max, 15..47).
extern "C" int darwin_pthread_attr_getschedparam(const DarwinPthreadAttr* attr, sched_param* p) {
    if (p) p->sched_priority = 31;
    if (g_attr_getparam_logs.fetch_add(1, std::memory_order_relaxed) < kSchedLogLimit) {
        char name[32];
        current_thread_name(name, sizeof(name));
        CYP_LOGI("CYP_THR", "pthread_attr_getschedparam(%p) on '%s' caller=%p -> priority 31 (first %u logged)",
                 static_cast<const void*>(attr), name, __builtin_return_address(0), kSchedLogLimit);
    }
    return 0;
}
