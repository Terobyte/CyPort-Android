#include "darwin_abi.hpp"
#include "darwin_sync.hpp"
#include "thread_policy.hpp"
#include "../core/device_info.hpp"
#include "../core/logger.hpp"

#include <fcntl.h>
#include <linux/futex.h>
#include <pthread.h>
#include <sched.h>
#include <semaphore.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <utility>
#include <vector>

#include "../core/logger.hpp"

namespace cyport::darwin {
namespace {

constexpr int64_t kReadySig = 0x4D324452LL;  // "CypR"

static_assert(sizeof(pthread_mutex_t) <= sizeof(DarwinPthreadMutex::opaque),
              "Bionic pthread_mutex_t must fit inside DarwinPthreadMutex::opaque");
static_assert(sizeof(pthread_mutexattr_t) <= sizeof(DarwinPthreadMutexAttr::opaque),
              "Bionic pthread_mutexattr_t must fit inside DarwinPthreadMutexAttr::opaque");
static_assert(sizeof(pthread_cond_t*) <= sizeof(DarwinPthreadCond::opaque),
              "Pointer must fit in DarwinPthreadCond::opaque");
static_assert(sizeof(pthread_rwlock_t) <= sizeof(DarwinPthreadRwlock::opaque),
              "Bionic pthread_rwlock_t must fit inside DarwinPthreadRwlock::opaque");
static_assert(sizeof(pthread_attr_t) <= sizeof(DarwinPthreadAttr::opaque),
              "Bionic pthread_attr_t must fit inside DarwinPthreadAttr::opaque");

std::mutex g_lazy_init_mutex;

// Darwin's static initializers put the mutex type into the signature word (<pthread/pthread_impl.h>):
// PTHREAD_MUTEX_INITIALIZER 0x32AAABA7, PTHREAD_ERRORCHECK_MUTEX_INITIALIZER 0x32AAABA1,
// PTHREAD_RECURSIVE_MUTEX_INITIALIZER 0x32AAABA2. Until 0.1.95 every statically initialized mutex became a normal
// one, so a recursive lock of a PTHREAD_RECURSIVE_MUTEX_INITIALIZER mutex would have deadlocked.
constexpr int64_t kDarwinErrorCheckMutexSigInit = 0x32AAABA1;
constexpr int64_t kDarwinRecursiveMutexSigInit = 0x32AAABA2;

pthread_mutex_t* ensure_mutex(DarwinPthreadMutex* m) {
    auto* sig_atomic = reinterpret_cast<std::atomic<int64_t>*>(&m->sig);
    if (sig_atomic->load(std::memory_order_acquire) != kReadySig) {
        std::lock_guard lock(g_lazy_init_mutex);
        const int64_t sig = sig_atomic->load(std::memory_order_relaxed);
        if (sig != kReadySig) {
            auto* native = reinterpret_cast<pthread_mutex_t*>(m->opaque);
            int type = PTHREAD_MUTEX_NORMAL;
            if (sig == kDarwinRecursiveMutexSigInit) type = PTHREAD_MUTEX_RECURSIVE;
            if (sig == kDarwinErrorCheckMutexSigInit) type = PTHREAD_MUTEX_ERRORCHECK;
            if (type == PTHREAD_MUTEX_NORMAL) {
                pthread_mutex_init(native, nullptr);
            } else {
                pthread_mutexattr_t attr;
                pthread_mutexattr_init(&attr);
                pthread_mutexattr_settype(&attr, type);
                pthread_mutex_init(native, &attr);
                pthread_mutexattr_destroy(&attr);
                static std::atomic<uint32_t> s_logs{0};
                if (s_logs.fetch_add(1, std::memory_order_relaxed) < 4) {
                    CYP_LOGI("CYP_THR", "Statically initialized %s mutex %p", type == PTHREAD_MUTEX_RECURSIVE
                                                                                     ? "recursive" : "error-checking",
                             static_cast<void*>(m));
                }
            }
            sig_atomic->store(kReadySig, std::memory_order_release);
        }
    }
    return reinterpret_cast<pthread_mutex_t*>(m->opaque);
}

pthread_cond_t* ensure_cond(DarwinPthreadCond* c) {
    auto* sig_atomic = reinterpret_cast<std::atomic<int64_t>*>(&c->sig);
    if (sig_atomic->load(std::memory_order_acquire) != kReadySig) {
        std::lock_guard lock(g_lazy_init_mutex);
        if (c->sig != kReadySig) {
            auto* heap_cond = new pthread_cond_t;
            pthread_cond_init(heap_cond, nullptr);
            std::memcpy(c->opaque, &heap_cond, sizeof(heap_cond));
            sig_atomic->store(kReadySig, std::memory_order_release);
        }
    }
    pthread_cond_t* heap_cond = nullptr;
    std::memcpy(&heap_cond, c->opaque, sizeof(heap_cond));
    return heap_cond;
}

pthread_rwlock_t* ensure_rwlock(DarwinPthreadRwlock* rw) {
    auto* sig_atomic = reinterpret_cast<std::atomic<int64_t>*>(&rw->sig);
    if (sig_atomic->load(std::memory_order_acquire) != kReadySig) {
        std::lock_guard lock(g_lazy_init_mutex);
        if (rw->sig != kReadySig) {
            auto* native = reinterpret_cast<pthread_rwlock_t*>(rw->opaque);
            pthread_rwlock_init(native, nullptr);
            sig_atomic->store(kReadySig, std::memory_order_release);
        }
    }
    return reinterpret_cast<pthread_rwlock_t*>(rw->opaque);
}

}  // namespace

// pthread mutex / cond / rwlock / once / attr: darwin_threads_pthread.inl
#include "darwin_threads_pthread.inl"

// thread policy, QoS, affinity, thread creation: darwin_threads_policy.inl
#include "darwin_threads_policy.inl"

// os_unfair_lock, os_sync, sched_yield, mach time / semaphores: darwin_threads_sync.inl
#include "darwin_threads_sync.inl"

}  // namespace cyport::darwin
