// objc_runtime.cpp, part: autorelease pools.
// Included verbatim by objc_runtime.cpp at its original position: one translation unit,
// so everything above the include is visible here.

namespace {
bool is_valid_heap_objc_ptr(const void* p) {
    uintptr_t u = reinterpret_cast<uintptr_t>(p) & 0x00FFFFFFFFFFFFFFULL;
    return u >= 0x10000ULL && (u & 0x7ULL) == 0;
}
HostObjHeader* header_of(ObjcObject* obj) {
    return reinterpret_cast<HostObjHeader*>(reinterpret_cast<uint8_t*>(obj) - sizeof(HostObjHeader));
}
}  // namespace

// Logging half of cyp_objc_unimplemented_sel: once per (class, selector), with the guest call site (objc_msgSend
// branches to the IMP, so the stub's LR is the instruction after the caller's bl) and the thread. Runs on every such
// message, so the "already logged" check stays cheap (pointer pair, no string building). The receiver is checked
// before its isa is read: the slow path also hands this IMP to receivers that are no heap object at all.
extern "C" void cyp_objc_log_unimplemented(void* self, SEL op, void* caller) {
    struct PairHash {
        size_t operator()(const std::pair<const void*, const void*>& p) const noexcept {
            return std::hash<const void*>{}(p.first) * 31 ^ std::hash<const void*>{}(p.second);
        }
    };
    static std::mutex s_warn_mtx;
    static std::unordered_set<std::pair<const void*, const void*>, PairHash> s_warned;
    const bool valid = is_valid_heap_objc_ptr(self);
    const ObjcObject* obj = static_cast<const ObjcObject*>(self);
    const ObjcClass* cls = (valid && obj->isa) ? normalize_class(obj->isa) : nullptr;
    // Invalid receivers share one key per selector (their "class" would be whatever the pointer points at).
    const void* key_cls = valid ? static_cast<const void*>(cls) : reinterpret_cast<const void*>(1);
    bool first = false;
    {
        std::lock_guard lock(s_warn_mtx);
        first = s_warned.size() < 4096 && s_warned.insert({key_cls, op}).second;
    }
    if (!first) return;
    const char* cls_name = !valid ? "<invalid receiver>" : (cls && cls->name) ? cls->name : "<no class>";
    const char kind = (cls && cls->is_metaclass) ? '+' : '-';
    const ThreadLabel thread;
    if (const uint64_t vm = game_vm_of(caller)) {
        CYP_LOGW(kTag, "Unimplemented ObjC selector: %c[%s %s] (receiver %p), called from game vm 0x%llx, thread %s",
                 kind, cls_name, op ? op : "<null>", self, static_cast<unsigned long long>(vm), thread.text);
    } else {
        CYP_LOGW(kTag, "Unimplemented ObjC selector: %c[%s %s] (receiver %p), called from %p (outside the game "
                 "image), thread %s", kind, cls_name, op ? op : "<null>", self, caller, thread.text);
    }
}

uint64_t game_vm_address(const void* host_addr) { return game_vm_of(host_addr); }

const ObjcClass* object_class(const void* obj) {
    if (!is_valid_heap_objc_ptr(obj)) return nullptr;
    void* isa = static_cast<const ObjcObject*>(obj)->isa;
    return isa ? normalize_class(isa) : nullptr;
}

void retain_object(ObjcObject* obj) {
    if (!is_valid_heap_objc_ptr(obj)) return;
    auto* hdr = reinterpret_cast<HostObjHeader*>(reinterpret_cast<uint8_t*>(obj) - sizeof(HostObjHeader));
    if (hdr->magic == kHostObjMagic) {
        hdr->refcount.fetch_add(1, std::memory_order_relaxed);
    }
}

void release_object(ObjcObject* obj) {
    if (!is_valid_heap_objc_ptr(obj)) return;
    auto* hdr = reinterpret_cast<HostObjHeader*>(reinterpret_cast<uint8_t*>(obj) - sizeof(HostObjHeader));
    if (hdr->magic == kHostObjMagic) {
        if (hdr->refcount.fetch_sub(1, std::memory_order_acq_rel) == 1) {
            if (hdr->dtor) hdr->dtor(obj);
            if (hdr->cls) count_object_freed(hdr->cls);
            hdr->magic = 0;  // a stale extra release of freed memory must not run the dtor twice
            std::free(hdr);
        }
    }
}

void set_object_dtor(ObjcObject* obj, void (*dtor)(ObjcObject*)) {
    if (!is_valid_heap_objc_ptr(obj)) return;
    auto* hdr = reinterpret_cast<HostObjHeader*>(reinterpret_cast<uint8_t*>(obj) - sizeof(HostObjHeader));
    if (hdr->magic == kHostObjMagic) hdr->dtor = dtor;
}

// --- Autorelease pools --------------------------------------------------------------------------------------------
// Until 0.1.95 objc_autorelease was the identity, objc_autoreleasePoolPop did nothing and NSAutoreleasePool did not
// exist (objc_lookUpClass("NSAutoreleasePool") -> nil in every log since 0.1.15, from the game's Metal backend): no
// object returned at +0 was ever released. See docs/optimization-audit-3.md, A1.
namespace {
std::atomic<bool> g_autorelease_enabled{true};
std::atomic<uint64_t> g_ar_added{0}, g_ar_released{0}, g_ar_no_pool{0}, g_ar_pushes{0}, g_ar_ignored{0};

struct PoolTls {
    static constexpr size_t kNoMark = ~size_t{0};
    static constexpr uint32_t kFreePoolObjs = 16;  // deeper than the game's pool nesting on any one thread
    std::vector<ObjcObject*> objs;  // autoreleased objects, oldest first
    uint32_t depth = 0;             // pools open on this thread
    bool warned = false;
    bool owns_stats = false;  // this thread attached a ThreadStats block: hand it back at thread exit
    size_t checkpoint_mark = kNoMark;  // objs.size() at the previous autorelease checkpoint hit (kNoMark = none yet)
    // Runtime audit O10: the object objc_autoreleaseReturnValue handed to the caller at +1 instead of autoreleasing
    // it; the caller's objc_retainAutoreleasedReturnValue (right after the `mov x29, x29` marker) takes it.
    ObjcObject* rv_handoff = nullptr;
    // Runtime audit O4: NSAutoreleasePool objects of drained pools (header magic cleared), reused by the next +alloc
    // on this thread instead of a free() + calloc() pair per pool.
    uint32_t n_free_pool_objs = 0;
    ObjcObject* free_pool_objs[kFreePoolObjs] = {};

    void drain_to(size_t mark) {
        // Releasing may autorelease more objects or open and close pools: always take the newest entry.
        const bool shared_counter = legacy();
        uint64_t released = 0;
        while (objs.size() > mark) {
            ObjcObject* o = objs.back();
            objs.pop_back();
            if (shared_counter) {
                g_ar_released.fetch_add(1, std::memory_order_relaxed);
            } else {
                ++released;
            }
            release_object(o);
        }
        if (released) stat_add(kStArReleased, released);
    }
    // A hand-off that the next runtime call did not claim (the protocol says it must): the object goes to the pool,
    // which is what objc_autoreleaseReturnValue would have done with it.
    void flush_handoff() {
        ObjcObject* h = rv_handoff;
        rv_handoff = nullptr;
        stat_add(kStRvStale);
        autorelease_object(h);
    }
    ~PoolTls() {  // thread exit: objc4 also releases what is left
        if (rv_handoff) flush_handoff();
        drain_to(0);
        for (uint32_t i = 0; i < n_free_pool_objs; ++i) std::free(header_of(free_pool_objs[i]));
        n_free_pool_objs = 0;
        if (owns_stats) detach_thread_stats();
    }
};
PoolTls& pool_tls() {
    thread_local PoolTls t;
    return t;
}

void note_thread_stats_attached() { pool_tls().owns_stats = true; }

ObjcClass* g_pool_class = nullptr;  // NSAutoreleasePool (register_objc_runtime)

// +alloc / objc_alloc of NSAutoreleasePool on the new paths: an object from the thread's free list, reset to what
// alloc_object returns (zeroed body, one reference, counted as created), or a fresh one when the list is empty.
ObjcObject* pool_object_alloc(ObjcClass* cls) {
    PoolTls& t = pool_tls();
    if (t.n_free_pool_objs == 0) {
        stat_add(kStPoolFresh);
        return alloc_object(cls, cls->instance_size);
    }
    ObjcObject* obj = t.free_pool_objs[--t.n_free_pool_objs];
    HostObjHeader* hdr = header_of(obj);
    std::memset(static_cast<void*>(obj), 0, cls->instance_size);  // the body alloc_object made for this class
    hdr->refcount.store(1, std::memory_order_relaxed);
    hdr->dtor = nullptr;
    hdr->cls = cls;
    hdr->magic = kHostObjMagic;
    obj->isa = cls;
    count_object_created(cls);
    stat_add(kStPoolReused);
    return obj;
}

// -drain / -release of an NSAutoreleasePool on the new paths, after its pool was popped: keeps the object for the next
// +alloc when this is its last reference. false = not recyclable here (another reference, a dtor, a subclass, or the
// list is full): the caller releases it as before.
bool pool_object_recycle(ObjcObject* obj) {
    HostObjHeader* hdr = header_of(obj);
    if (hdr->magic != kHostObjMagic || hdr->cls != g_pool_class || hdr->cls == nullptr || hdr->dtor) return false;
    PoolTls& t = pool_tls();
    if (t.n_free_pool_objs >= PoolTls::kFreePoolObjs) return false;
    int32_t expected = 1;
    if (!hdr->refcount.compare_exchange_strong(expected, 0, std::memory_order_acq_rel)) return false;
    hdr->magic = 0;  // as for freed memory: a stale retain / release of it is ignored, and no dtor runs
    count_object_freed(hdr->cls);
    t.free_pool_objs[t.n_free_pool_objs++] = obj;
    return true;
}
}  // namespace
