// libcxx_bridge.cpp, part: DarwinString / path / mutex / shared-mutex / TLS shims.
// Included verbatim by libcxx_bridge.cpp at its original position: one translation unit,
// so everything above the include is visible here.

// Log-line budget for messages that can come once per call: the first 16, then the 32nd, 64th, ... (n = 1-based).
bool log_this_occurrence(uint64_t n) { return n <= 16 || (n & (n - 1)) == 0; }

// Exact Apple ARM64 std::__1::basic_string<char> layout (_LIBCPP_ABI_ALTERNATE_STRING_LAYOUT, 24 bytes)
struct alignas(8) DarwinString {
    static constexpr size_t kShortCap = 22;
    static constexpr uint64_t kLongFlag64 = 1ULL << 63;
    static constexpr uint8_t kLongFlagByte = 0x80u;

    union {
        struct {
            char data[23];
            uint8_t size;
        } s;
        struct {
            char* data;
            size_t size;
            size_t cap;  // MSB = 1 when long
        } l;
    };

    bool is_long() const { return (s.size & kLongFlagByte) != 0; }
    size_t size() const { return is_long() ? l.size : static_cast<size_t>(s.size); }
    // libc++ keeps the allocated element count in the long form's cap field, so the usable capacity is one less
    // (the terminator). Up to 0.1.132 this returned the count itself: a string the game had allocated and a bridge
    // call then filled to exactly that many characters got its terminator written one byte past the allocation.
    size_t capacity() const { return is_long() ? (l.cap & ~kLongFlag64) - 1 : kShortCap; }
    const char* data() const { return is_long() ? l.data : s.data; }
    char* mutable_data() { return is_long() ? l.data : s.data; }

    void set_short_size(size_t n) { s.size = static_cast<uint8_t>(n); }

    void init_empty() {
        std::memset(this, 0, sizeof(*this));
    }

    void assign_bytes(const char* src, size_t n) {
        if (n <= capacity()) {
            char* dst = mutable_data();
            if (n > 0 && src) std::memmove(dst, src, n);
            dst[n] = '\0';
            if (is_long()) l.size = n;
            else set_short_size(n);
            return;
        }
        size_t new_cap = std::max(n, capacity() * 2);
        new_cap = (new_cap + 15) & ~size_t{15};
        char* buf = static_cast<char*>(guest_alloc(new_cap + 1));
        if (n > 0 && src) std::memcpy(buf, src, n);
        buf[n] = '\0';
        if (is_long() && l.data) guest_free(l.data);
        l.data = buf;
        l.size = n;
        l.cap = (new_cap + 1) | kLongFlag64;
    }

    void reserve(size_t req) {
        if (req <= capacity()) return;
        size_t new_cap = std::max(req, capacity() * 2);
        new_cap = (new_cap + 15) & ~size_t{15};
        char* buf = static_cast<char*>(guest_alloc(new_cap + 1));
        size_t cur_sz = size();
        if (cur_sz > 0) std::memcpy(buf, data(), cur_sz);
        buf[cur_sz] = '\0';
        if (is_long() && l.data) guest_free(l.data);
        l.data = buf;
        l.size = cur_sz;
        l.cap = (new_cap + 1) | kLongFlag64;
    }

    void destroy() {
        if (is_long() && l.data) {
            guest_free(l.data);
            l.data = nullptr;
        }
    }
};
static_assert(sizeof(DarwinString) == 24);

void dstr_dtor(DarwinString* self) {
    if (self) self->destroy();
}

DarwinString* dstr_assign_cstr(DarwinString* self, const char* s) {
    self->assign_bytes(s, s ? std::strlen(s) : 0);
    return self;
}

DarwinString* dstr_assign_nc(DarwinString* self, size_t n, char c) {
    self->reserve(n);
    char* dst = self->mutable_data();
    std::memset(dst, c, n);
    dst[n] = '\0';
    if (self->is_long()) self->l.size = n;
    else self->set_short_size(n);
    return self;
}

DarwinString* dstr_assign_copy(DarwinString* self, const DarwinString* other) {
    if (self != other) {
        self->assign_bytes(other->data(), other->size());
    }
    return self;
}

DarwinString* dstr_assign_char(DarwinString* self, char c) {
    self->assign_bytes(&c, 1);
    return self;
}

DarwinString* dstr_append_cstr(DarwinString* self, const char* s) {
    size_t add = s ? std::strlen(s) : 0;
    size_t cur = self->size();
    self->reserve(cur + add);
    char* dst = self->mutable_data();
    if (add > 0) std::memcpy(dst + cur, s, add);
    dst[cur + add] = '\0';
    if (self->is_long()) self->l.size = cur + add;
    else self->set_short_size(cur + add);
    return self;
}

DarwinString* dstr_append_n(DarwinString* self, const char* s, size_t n) {
    size_t cur = self->size();
    self->reserve(cur + n);
    char* dst = self->mutable_data();
    if (n > 0 && s) std::memcpy(dst + cur, s, n);
    dst[cur + n] = '\0';
    if (self->is_long()) self->l.size = cur + n;
    else self->set_short_size(cur + n);
    return self;
}

void dstr_push_back(DarwinString* self, char c) {
    dstr_append_n(self, &c, 1);
}

DarwinString* dstr_resize_c(DarwinString* self, size_t n, char c) {
    size_t cur = self->size();
    if (n > cur) {
        self->reserve(n);
        std::memset(self->mutable_data() + cur, c, n - cur);
    }
    self->mutable_data()[n] = '\0';
    if (self->is_long()) self->l.size = n;
    else self->set_short_size(n);
    return self;
}

void dstr_reserve(DarwinString* self, size_t cap) {
    self->reserve(cap);
}

DarwinString* dstr_erase(DarwinString* self, size_t pos, size_t n) {
    size_t cur = self->size();
    if (pos >= cur) return self;
    size_t rem = std::min(n, cur - pos);
    char* d = self->mutable_data();
    std::memmove(d + pos, d + pos + rem, cur - pos - rem + 1);
    size_t ns = cur - rem;
    if (self->is_long()) self->l.size = ns;
    else self->set_short_size(ns);
    return self;
}

DarwinString* dstr_insert_n(DarwinString* self, size_t pos, const char* s, size_t n) {
    size_t cur = self->size();
    if (pos > cur) pos = cur;
    self->reserve(cur + n);
    char* d = self->mutable_data();
    std::memmove(d + pos + n, d + pos, cur - pos + 1);
    if (n > 0 && s) std::memcpy(d + pos, s, n);
    size_t ns = cur + n;
    if (self->is_long()) self->l.size = ns;
    else self->set_short_size(ns);
    return self;
}

DarwinString* dstr_insert_cstr(DarwinString* self, size_t pos, const char* s) {
    return dstr_insert_n(self, pos, s, s ? std::strlen(s) : 0);
}

DarwinString* dstr_replace_n(DarwinString* self, size_t pos, size_t n1, const char* s, size_t n2) {
    dstr_erase(self, pos, n1);
    return dstr_insert_n(self, pos, s, n2);
}

size_t dstr_find(const DarwinString* self, char c, size_t pos) {
    size_t sz = self->size();
    const char* d = self->data();
    for (size_t i = pos; i < sz; ++i) {
        if (d[i] == c) return i;
    }
    return size_t(-1);
}

size_t dstr_rfind(const DarwinString* self, char c, size_t pos) {
    size_t sz = self->size();
    if (sz == 0) return size_t(-1);
    size_t i = std::min(pos, sz - 1);
    const char* d = self->data();
    while (true) {
        if (d[i] == c) return i;
        if (i == 0) break;
        --i;
    }
    return size_t(-1);
}

int dstr_compare_cstr(const DarwinString* self, const char* s) {
    std::string_view a(self->data(), self->size());
    std::string_view b(s ? s : "");
    return a.compare(b);
}

int dstr_compare_sub(const DarwinString* self, size_t p1, size_t n1, const DarwinString* other, size_t p2, size_t n2) {
    std::string_view a(self->data(), self->size());
    std::string_view b(other->data(), other->size());
    return a.substr(p1, n1).compare(b.substr(p2, n2));
}

DarwinString dstr_concat_cstr_dstr(const char* lhs, const DarwinString* rhs) {
    DarwinString out;
    out.init_empty();
    dstr_append_cstr(&out, lhs);
    dstr_append_n(&out, rhs->data(), rhs->size());
    return out;
}

template <typename T>
DarwinString darwin_to_string_fmt(const char* fmt, T val) {
    char buf[64];
    int n = std::snprintf(buf, sizeof(buf), fmt, val);
    DarwinString out;
    out.init_empty();
    if (n > 0) out.assign_bytes(buf, static_cast<size_t>(n));
    return out;
}

DarwinString d_to_string_i(int v) { return darwin_to_string_fmt("%d", v); }
DarwinString d_to_string_u(unsigned v) { return darwin_to_string_fmt("%u", v); }
DarwinString d_to_string_l(long v) { return darwin_to_string_fmt("%ld", v); }
DarwinString d_to_string_ul(unsigned long v) { return darwin_to_string_fmt("%lu", v); }
DarwinString d_to_string_ll(long long v) { return darwin_to_string_fmt("%lld", v); }
DarwinString d_to_string_ull(unsigned long long v) { return darwin_to_string_fmt("%llu", v); }

unsigned long long d_stoull(const DarwinString* s, size_t* idx, int base) {
    std::string tmp(s->data(), s->size());
    return std::stoull(tmp, idx, base);
}

// Apple filesystem::path wraps a single 24-byte DarwinString
struct DarwinPath {
    DarwinString pn;
};

std::string_view dpath_filename(const DarwinPath* p) {
    if (!p) return {};
    const char* s = p->pn.data();
    size_t n = p->pn.size();
    std::filesystem::path fp(std::string_view(s, n));
    std::string r = fp.filename().string();
    if (r.empty() || r.size() > n || std::memcmp(s + (n - r.size()), r.data(), r.size()) != 0) return {};
    return std::string_view(s + (n - r.size()), r.size());
}

std::string_view dpath_parent(const DarwinPath* p) {
    if (!p) return {};
    const char* s = p->pn.data();
    size_t n = p->pn.size();
    std::filesystem::path fp(std::string_view(s, n));
    std::string r = fp.parent_path().string();
    if (r.empty() || r.size() > n || std::memcmp(s, r.data(), r.size()) != 0) return {};
    return std::string_view(s, r.size());
}

std::string_view dpath_stem(const DarwinPath* p) {
    std::string_view fn = dpath_filename(p);
    if (fn.empty()) return {};
    std::filesystem::path fp(fn);
    std::string r = fp.stem().string();
    if (r.empty() || r.size() > fn.size() || std::memcmp(fn.data(), r.data(), r.size()) != 0) return {};
    return std::string_view(fn.data(), r.size());
}

int dpath_compare(const DarwinPath* p, std::string_view sv) {
    std::filesystem::path fp(std::string_view(p->pn.data(), p->pn.size()));
    return fp.compare(std::filesystem::path(sv));
}

struct DarwinErrorCode {
    int val;
    const std::error_category* cat;
};

struct DarwinFileStatus {
    int type;
    unsigned perms;
};

DarwinFileStatus d_fs_status(const DarwinPath* p, DarwinErrorCode* ec) {
    std::error_code lec;
    std::filesystem::path fp(std::string_view(p->pn.data(), p->pn.size()));
    auto st = std::filesystem::status(fp, lec);
    // The game asks this per file it opens: rate-limited (it was one line per call).
    static std::atomic<uint64_t> s_calls{0};
    const uint64_t n = s_calls.fetch_add(1, std::memory_order_relaxed) + 1;
    if (log_this_occurrence(n)) {
        CYP_LOGI(kTag, "fs::status('%s') -> type=%d ec=%d (call %llu; logged: the first 16, then every power of two)",
                 p->pn.data(), static_cast<int>(st.type()), lec.value(), static_cast<unsigned long long>(n));
    }
    if (ec) {
        ec->val = lec.value();
        ec->cat = &lec.category();
    }
    return {static_cast<int>(st.type()), static_cast<unsigned>(st.permissions())};
}

DarwinString d_error_code_message(const DarwinErrorCode* ec) {
    std::string msg = ec && ec->cat ? ec->cat->message(ec->val) : std::strerror(ec ? ec->val : 0);
    DarwinString out;
    out.init_empty();
    out.assign_bytes(msg.data(), msg.size());
    return out;
}

void d_logic_error_ctor_dstr(std::logic_error* self, const DarwinString* s) {
    new (self) std::logic_error(std::string(s->data(), s->size()));
}

void d_call_once(volatile unsigned long* flag, void* arg, void (*func)(void*)) {
    constexpr unsigned long kPending = 1UL;
    constexpr unsigned long kDone = ~0UL;
    if (__atomic_load_n(flag, __ATOMIC_ACQUIRE) == kDone) return;
    static std::mutex s_mtx;
    static std::condition_variable s_cv;
    std::unique_lock lock(s_mtx);
    while (__atomic_load_n(flag, __ATOMIC_ACQUIRE) == kPending) {
        s_cv.wait(lock);
    }
    if (__atomic_load_n(flag, __ATOMIC_ACQUIRE) == kDone) return;
    __atomic_store_n(flag, kPending, __ATOMIC_RELAXED);
    lock.unlock();
    try {
        if (func) func(arg);
    } catch (...) {
        lock.lock();
        __atomic_store_n(flag, 0UL, __ATOMIC_RELEASE);
        s_cv.notify_all();
        throw;
    }
    lock.lock();
    __atomic_store_n(flag, kDone, __ATOMIC_RELEASE);
    s_cv.notify_all();
}

#if defined(__aarch64__)
extern "C" void cyp_verbose_abort_stk(const char* fmt, void* stk) {
    struct Aarch64VaList { void* stack; void* gr_top; void* vr_top; int gr_offs; int vr_offs; };
    Aarch64VaList v{stk, nullptr, nullptr, 0, 0};
    va_list ap;
    std::memcpy(&ap, &v, sizeof(ap));
    char buf[1024];
    std::vsnprintf(buf, sizeof(buf), fmt ? fmt : "libcpp verbose abort", ap);
    CYP_LOGE(kTag, "%s", buf);
    std::abort();
}
extern "C" void d_verbose_abort(const char* fmt, ...);
__asm__(
    ".text\n"
    ".align 2\n"
    ".global d_verbose_abort\n"
    "d_verbose_abort:\n"
    "  mov x1, sp\n"
    "  b cyp_verbose_abort_stk\n"
);
#else
void d_verbose_abort(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    char buf[1024];
    std::vsnprintf(buf, sizeof(buf), fmt ? fmt : "libcpp verbose abort", ap);
    va_end(ap);
    CYP_LOGE(kTag, "%s", buf);
    std::abort();
}
#endif

void d_random_device_ctor(void* self, const DarwinString* /*token*/) {
    if (self) std::memset(self, 0, 8);
}
unsigned int d_random_device_call(void* /*self*/) {
    return arc4random();
}
void d_random_device_dtor(void* /*self*/) {}

}  // namespace

// Darwin-ABI pthread primitives from darwin_threads.cpp (translate 0x32AAABA7 / 0x3CB0B1BB)
extern "C" {
int darwin_pthread_mutexattr_init(cyport::darwin::DarwinPthreadMutexAttr*);
int darwin_pthread_mutexattr_destroy(cyport::darwin::DarwinPthreadMutexAttr*);
int darwin_pthread_mutexattr_settype(cyport::darwin::DarwinPthreadMutexAttr*, int);
int darwin_pthread_mutex_init(cyport::darwin::DarwinPthreadMutex*, const cyport::darwin::DarwinPthreadMutexAttr*);
int darwin_pthread_mutex_destroy(cyport::darwin::DarwinPthreadMutex*);
int darwin_pthread_mutex_lock(cyport::darwin::DarwinPthreadMutex*);
int darwin_pthread_mutex_trylock(cyport::darwin::DarwinPthreadMutex*);
int darwin_pthread_mutex_unlock(cyport::darwin::DarwinPthreadMutex*);
int darwin_pthread_cond_destroy(cyport::darwin::DarwinPthreadCond*);
int darwin_pthread_cond_wait(cyport::darwin::DarwinPthreadCond*, cyport::darwin::DarwinPthreadMutex*);
int darwin_pthread_cond_timedwait(cyport::darwin::DarwinPthreadCond*, cyport::darwin::DarwinPthreadMutex*, const cyport::darwin::DarwinTimespec*);
int darwin_pthread_cond_signal(cyport::darwin::DarwinPthreadCond*);
int darwin_pthread_cond_broadcast(cyport::darwin::DarwinPthreadCond*);
}

namespace {

using cyport::darwin::DarwinPthreadCond;
using cyport::darwin::DarwinPthreadMutex;
using cyport::darwin::DarwinPthreadMutexAttr;
using cyport::darwin::DarwinTimespec;

// Apple std::__1::mutex is 64B wrapping Darwin pthread_mutex_t (sig = 0x32AAABA7).
// The autorelease checkpoint (objc_runtime.hpp) is keyed on this call's return address: one compare when it does not
// match. It runs before the lock is taken, so releasing objects never happens under the game's mutex.
void d_mutex_lock(DarwinPthreadMutex* m) {
    cyport::objc::autorelease_checkpoint(__builtin_return_address(0));
    if (!m) return;
    int rc = darwin_pthread_mutex_lock(m);
    if (rc != 0) std::__ndk1::__throw_system_error(rc, "mutex lock failed");
}
bool d_mutex_try_lock(DarwinPthreadMutex* m) {
    return m && darwin_pthread_mutex_trylock(m) == 0;
}
void d_mutex_unlock(DarwinPthreadMutex* m) {
    if (m) darwin_pthread_mutex_unlock(m);
}
void d_mutex_dtor(DarwinPthreadMutex* m) {
    if (m) darwin_pthread_mutex_destroy(m);
}

// Apple std::__1::recursive_mutex is also 64B wrapping Darwin pthread_mutex_t.
void d_rmutex_ctor(DarwinPthreadMutex* m) {
    if (!m) return;
    DarwinPthreadMutexAttr attr{};
    darwin_pthread_mutexattr_init(&attr);
    darwin_pthread_mutexattr_settype(&attr, 2 /*PTHREAD_MUTEX_RECURSIVE*/);
    darwin_pthread_mutex_init(m, &attr);
    darwin_pthread_mutexattr_destroy(&attr);
}
void d_rmutex_lock(DarwinPthreadMutex* m) {
    if (!m) return;
    if (m->sig != 0x4D324452LL) d_rmutex_ctor(m);
    int rc = darwin_pthread_mutex_lock(m);
    if (rc != 0) std::__ndk1::__throw_system_error(rc, "recursive_mutex lock failed");
}
void d_rmutex_unlock(DarwinPthreadMutex* m) {
    if (m) darwin_pthread_mutex_unlock(m);
}
void d_rmutex_dtor(DarwinPthreadMutex* m) {
    if (m) darwin_pthread_mutex_destroy(m);
}

// Apple std::__1::condition_variable is 48B wrapping Darwin pthread_cond_t (sig = 0x3CB0B1BB).
// unique_lock<mutex> stores { mutex* __m_; bool __owns_; }.
void d_cv_wait(DarwinPthreadCond* c, DarwinPthreadMutex** lk) {
    if (c && lk && *lk) darwin_pthread_cond_wait(c, *lk);
}
void d_cv_do_timed_wait(DarwinPthreadCond* c, DarwinPthreadMutex** lk, int64_t tp_ns) {
    if (!c || !lk || !*lk) return;
    DarwinTimespec ts{};
    if (tp_ns > 0) {
        ts.tv_sec = tp_ns / 1000000000LL;
        ts.tv_nsec = tp_ns % 1000000000LL;
    }
    darwin_pthread_cond_timedwait(c, *lk, &ts);
}
void d_cv_notify_one(DarwinPthreadCond* c) {
    if (c) darwin_pthread_cond_signal(c);
}
void d_cv_notify_all(DarwinPthreadCond* c) {
    if (c) darwin_pthread_cond_broadcast(c);
}
void d_cv_dtor(DarwinPthreadCond* c) {
    if (c) darwin_pthread_cond_destroy(c);
}

// Binary-identical layout to Apple std::__1::__shared_mutex_base (168 bytes) and
// std::__1::shared_timed_mutex so inline ~__shared_mutex_base() field dtors work safely.
struct DarwinSharedMutexBase {
    DarwinPthreadMutex mut;
    DarwinPthreadCond gate1;
    DarwinPthreadCond gate2;
    uint32_t state;
    uint32_t pad;
};
static_assert(sizeof(DarwinSharedMutexBase) == 168);

constexpr uint32_t kWriteEntered = 1U << 31;
constexpr uint32_t kReadersMask = ~kWriteEntered;

void d_shared_mutex_ctor(DarwinSharedMutexBase* sm) {
    if (sm) std::memset(sm, 0, sizeof(*sm));
}
void d_shared_mutex_lock(DarwinSharedMutexBase* sm) {
    if (!sm) return;
    darwin_pthread_mutex_lock(&sm->mut);
    while (sm->state & kWriteEntered) {
        darwin_pthread_cond_wait(&sm->gate1, &sm->mut);
    }
    sm->state |= kWriteEntered;
    while (sm->state & kReadersMask) {
        darwin_pthread_cond_wait(&sm->gate2, &sm->mut);
    }
    darwin_pthread_mutex_unlock(&sm->mut);
}
bool d_shared_mutex_try_lock(DarwinSharedMutexBase* sm) {
    if (!sm) return false;
    darwin_pthread_mutex_lock(&sm->mut);
    bool acquired = (sm->state == 0);
    if (acquired) sm->state = kWriteEntered;
    darwin_pthread_mutex_unlock(&sm->mut);
    return acquired;
}
void d_shared_mutex_unlock(DarwinSharedMutexBase* sm) {
    if (!sm) return;
    darwin_pthread_mutex_lock(&sm->mut);
    sm->state = 0;
    darwin_pthread_cond_broadcast(&sm->gate1);
    darwin_pthread_mutex_unlock(&sm->mut);
}
void d_shared_mutex_lock_shared(DarwinSharedMutexBase* sm) {
    if (!sm) return;
    darwin_pthread_mutex_lock(&sm->mut);
    while ((sm->state & kWriteEntered) || ((sm->state & kReadersMask) == kReadersMask)) {
        darwin_pthread_cond_wait(&sm->gate1, &sm->mut);
    }
    uint32_t num_readers = (sm->state & kReadersMask) + 1;
    sm->state = (sm->state & kWriteEntered) | num_readers;
    darwin_pthread_mutex_unlock(&sm->mut);
}
void d_shared_mutex_unlock_shared(DarwinSharedMutexBase* sm) {
    if (!sm) return;
    darwin_pthread_mutex_lock(&sm->mut);
    uint32_t num_readers = (sm->state & kReadersMask) - 1;
    sm->state = (sm->state & kWriteEntered) | num_readers;
    if (sm->state & kWriteEntered) {
        if (num_readers == 0) darwin_pthread_cond_signal(&sm->gate2);
    } else if (num_readers == kReadersMask - 1) {
        darwin_pthread_cond_signal(&sm->gate1);
    }
    darwin_pthread_mutex_unlock(&sm->mut);
}

}  // namespace
