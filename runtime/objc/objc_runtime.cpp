#include "objc_runtime.hpp"

#include <pthread.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <shared_mutex>
#include <string_view>
#include <unordered_set>
#include <vector>

#include "../core/logger.hpp"

// Fallback IMP for unimplemented selectors (assembly below): logs, then returns nil / 0 in x0, x1 and d0-d3.
extern "C" void cyp_objc_unimplemented_sel();
// Host libc++abi (the game's C++ frames already use it as ___gxx_personality_v0).
extern "C" int __gxx_personality_v0(int, int, uint64_t, void*, void*);
extern "C" void* __cxa_begin_catch(void* exception_object);
extern "C" void __cxa_end_catch();

// --- objc_msgSend method cache ------------------------------------------------------------------------------------
// Until 0.1.78 every objc_msgSend (metal-cpp sends ~15-25k per frame from the game's render threads) took the global
// g_objc_mtx, did two hash lookups on the receiver and built a std::string from the selector for every class level it
// searched (a heap allocation for selectors longer than 22 characters). Now a global open-addressing cache maps
// (isa, SEL pointer) -> IMP. cyp_objc_msgSend probes it in assembly without locks or register spills; a miss takes the
// C++ slow path (cyp_objc_lookup_imp), which searches the class tables by selector NAME (so selectors that were not
// interned still resolve correctly) and inserts the result.
//
// Concurrency: entries are filled in place, only into empty slots, and never change afterwards: the writer stores
// sel and imp, then publishes isa with a release store; readers load isa with acquire. A grown table is a fresh copy
// published through cyp_objc_imp_cache. Method registration (startup, lazily registered classes) drops the whole
// table (pointer set to null, the next miss builds a new one). Old tables are never freed: a reader may still be
// probing one; they are small and only replaced when the cache grows or methods change.
namespace cyport::objc {
struct ImpCacheEntry {
    std::atomic<uintptr_t> isa;  // 0 = empty slot
    std::atomic<uintptr_t> sel;
    std::atomic<uintptr_t> imp;
    uintptr_t pad;
};
struct ImpCache {
    uint64_t mask;   // capacity - 1 (capacity is a power of two)
    uint64_t shift;  // 64 - log2(capacity): slot = ((isa ^ (sel << 7)) * kImpHashMul) >> shift
    uint64_t mul;    // kImpHashMul (read by the assembly probe)
    uint64_t count;  // filled slots (guarded by g_imp_cache_mtx)
    ImpCacheEntry entries[1];
};
static_assert(sizeof(ImpCacheEntry) == 32, "cyp_objc_msgSend indexes entries with lsl #5");
static_assert(offsetof(ImpCache, entries) == 32, "cyp_objc_msgSend expects the entries at +32");
}  // namespace cyport::objc

extern "C" __attribute__((visibility("hidden"))) std::atomic<cyport::objc::ImpCache*> cyp_objc_imp_cache{nullptr};

namespace cyport::objc {
namespace {

constexpr const char* kTag = "CYP_OBJC";
constexpr uint64_t kHostObjMagic = 0x4D32444F424A4331ULL;  // "CypOBJC1"
constexpr uint64_t kImpHashMul = 0x9E3779B97F4A7C15ULL;
constexpr uint64_t kImpCacheMinCapacity = 1024;

// 32 bytes in front of every host object: with calloc's 16-byte alignment the object itself is 16-byte aligned, as
// on Darwin (the 24-byte header before 0.1.96 put objects at 8 mod 16).
struct HostObjHeader {
    uint64_t magic;
    std::atomic<int32_t> refcount;
    void (*dtor)(ObjcObject*);
    ObjcClass* cls;  // class at allocation time (object accounting, autorelease policy)
};
static_assert(sizeof(HostObjHeader) == 32, "host objects must stay 16-byte aligned");

std::mutex g_objc_mtx;  // classes, selectors, method tables, associated objects
std::unordered_map<std::string, ObjcClass*, SelNameHash, std::equal_to<>> g_classes;
std::unordered_map<std::string, SEL, SelNameHash, std::equal_to<>> g_selectors;
std::unordered_map<void*, std::unordered_map<const void*, void*>> g_assoc_objects;
// Raw guest class / metaclass pointer -> host class. Written only while an image's ObjC metadata is registered.
std::shared_mutex g_raw_mtx;
std::unordered_map<const void*, ObjcClass*> g_raw_class_map;
void* g_empty_cache[2] = {nullptr, nullptr};

ObjcClass* g_ns_object_class = nullptr;
ObjcClass* g_ns_object_meta = nullptr;

std::mutex g_imp_cache_mtx;  // cache writers (insert, grow, invalidate)
std::vector<ImpCache*> g_imp_cache_retired;  // replaced tables (kept alive: readers may still probe them)
std::atomic<uint64_t> g_imp_slow_lookups{0};
std::atomic<uint64_t> g_imp_invalidations{0};
std::atomic<uint64_t> g_imp_epoch{0};  // bumped by every invalidation (under g_imp_cache_mtx)
// objc_msgSendSuper2 lookups (runtime audit O4): same table layout and rules as cyp_objc_imp_cache, keyed by
// (ObjcSuper::super_class as the game passes it, SEL). Dropped together with the objc_msgSend cache, and filled only
// on the new paths (see set_legacy_paths). Small first table: every invalidation retires the current one.
std::atomic<ImpCache*> g_super_cache{nullptr};
constexpr uint64_t kSuperCacheMinCapacity = 64;

// --- A/B switch (set_legacy_paths, runtime audit O4 / O10) ---
// Read on every hot path, so it sits alone on its cache line: the counters written next to it in .bss would
// otherwise keep invalidating the line that every thread reads.
struct alignas(64) LegacyPathsFlag {
    std::atomic<bool> on{false};
};
LegacyPathsFlag g_legacy_paths;
std::atomic<bool> g_legacy_paths_set{false};  // set_legacy_paths was called (register_objc_runtime stays quiet)
inline bool legacy() { return g_legacy_paths.on.load(std::memory_order_relaxed); }

// The main executable's mapping (register_macho_objc_metadata): host address - slide = game vm address.
std::atomic<uintptr_t> g_main_span_start{0}, g_main_span_end{0};
std::atomic<intptr_t> g_main_slide{0};

// Game vm address of a host address inside the main executable, 0 outside it.
uint64_t game_vm_of(const void* p) {
    const auto u = reinterpret_cast<uintptr_t>(p);
    const uintptr_t lo = g_main_span_start.load(std::memory_order_relaxed);
    const uintptr_t hi = g_main_span_end.load(std::memory_order_relaxed);
    if (!lo || u < lo || u >= hi) return 0;
    return static_cast<uint64_t>(static_cast<intptr_t>(u) - g_main_slide.load(std::memory_order_relaxed));
}

// "tid 'name'" of the calling thread, for log lines.
struct ThreadLabel {
    char text[48];
    ThreadLabel() {
        char name[32] = "?";
        pthread_getname_np(pthread_self(), name, sizeof(name));
        std::snprintf(text, sizeof(text), "%d '%s'", static_cast<int>(gettid()), name);
    }
};

// Autorelease checkpoint statistics (log_object_stats).
std::atomic<uint64_t> g_ckpt_hits{0}, g_ckpt_drained{0}, g_ckpt_with_pool{0};

// lock-free raw guest->host class map, stats, IMP cache: objc_runtime_rawmap.inl
#include "objc_runtime_rawmap.inl"

ImpCacheStats imp_cache_stats() {
    ImpCacheStats s;
    s.slow_lookups = g_imp_slow_lookups.load(std::memory_order_relaxed);
    s.invalidations = g_imp_invalidations.load(std::memory_order_relaxed);
    std::lock_guard lock(g_imp_cache_mtx);
    if (const ImpCache* c = cyp_objc_imp_cache.load(std::memory_order_relaxed)) {
        s.entries = c->count;
        s.capacity = c->mask + 1;
    }
    return s;
}

SEL register_selector(const char* name) {
    if (!name) return nullptr;
    std::lock_guard lock(g_objc_mtx);
    auto it = g_selectors.find(std::string_view(name));
    if (it != g_selectors.end()) return it->second;
    char* interned = strdup(name);
    g_selectors.emplace(interned, interned);
    return interned;
}

ObjcClass* register_class(const char* name, ObjcClass* superclass, size_t instance_size) {
    std::lock_guard lock(g_objc_mtx);
    if (auto it = g_classes.find(std::string_view(name)); it != g_classes.end()) {
        return it->second;
    }
    auto* meta = new ObjcClass();
    meta->name = strdup(name);
    meta->is_metaclass = true;
    meta->superclass = superclass ? superclass->isa : g_ns_object_meta;
    meta->isa = g_ns_object_meta ? g_ns_object_meta : meta;
    meta->instance_size = sizeof(ObjcClass);
    meta->stats_index = g_next_stats_index.fetch_add(1, std::memory_order_relaxed);

    auto* cls = new ObjcClass();
    cls->name = meta->name;
    cls->isa = meta;
    cls->superclass = superclass;
    cls->instance_size = instance_size;
    cls->stats_index = g_next_stats_index.fetch_add(1, std::memory_order_relaxed);

    g_classes.emplace(cls->name, cls);
    return cls;
}

void register_method(ObjcClass* cls, const char* sel_name, IMP imp) {
    if (!cls || !sel_name || !imp) return;
    SEL s = register_selector(sel_name);
    {
        std::lock_guard lock(g_objc_mtx);
        cls->methods[s] = imp;
    }
    imp_cache_invalidate();
}

void register_class_method(ObjcClass* cls, const char* sel_name, IMP imp) {
    if (!cls || !cls->isa || !sel_name || !imp) return;
    SEL s = register_selector(sel_name);
    {
        std::lock_guard lock(g_objc_mtx);
        cls->isa->methods[s] = imp;
    }
    imp_cache_invalidate();
}

ObjcClass* lookup_class(const char* name) {
    if (!name) return nullptr;
    std::lock_guard lock(g_objc_mtx);
    auto it = g_classes.find(std::string_view(name));
    return (it != g_classes.end()) ? it->second : nullptr;
}

// Game-facing objc_lookUpClass / objc_getClass / NSClassFromString: a nil class silently turns every message to
// it into a no-op (how MTLVertexDescriptor went missing until 0.1.15), so unknown names are logged once.
ObjcClass* rt_lookup_class_logged(const char* name) {
    ObjcClass* c = lookup_class(name);
    if (!c && name) {
        static std::mutex s_mtx;
        static std::unordered_set<std::string> s_seen;
        bool first = false;
        {
            std::lock_guard lock(s_mtx);
            first = s_seen.size() < 512 && s_seen.insert(name).second;
        }
        if (first) {
            CYP_LOGW(kTag, "objc_lookUpClass(\"%s\") -> nil: class not implemented (caller LR=%p)", name,
                     __builtin_return_address(0));
        }
    }
    return c;
}

ObjcObject* alloc_object(ObjcClass* cls, size_t size_bytes) {
    cls = normalize_class(cls);  // raw guest class -> host class (lock-free on the new paths)
    size_t cls_sz = cls ? cls->instance_size : sizeof(ObjcObject);
    if (cls_sz > 64ULL * 1024 * 1024) {
        CYP_LOGE(kTag, "Suspicious instance_size=%zu for class %p (%s), clamping",
                 cls_sz, static_cast<void*>(cls), (cls && cls->name) ? cls->name : "?");
        cls_sz = sizeof(ObjcObject);
    }
    size_t body_sz = std::max<size_t>(std::max<size_t>(size_bytes, cls_sz), sizeof(ObjcObject));
    auto* raw = static_cast<uint8_t*>(std::calloc(1, sizeof(HostObjHeader) + body_sz));
    if (!raw) {
        CYP_LOGE(kTag, "calloc failed in alloc_object(body_sz=%zu)", body_sz);
        std::abort();
    }
    auto* hdr = reinterpret_cast<HostObjHeader*>(raw);
    hdr->magic = kHostObjMagic;
    hdr->refcount.store(1, std::memory_order_relaxed);
    hdr->dtor = nullptr;
    hdr->cls = cls;
    if (cls) count_object_created(cls);
    auto* obj = reinterpret_cast<ObjcObject*>(raw + sizeof(HostObjHeader));
    obj->isa = cls;
    return obj;
}

// autorelease pools: objc_runtime_pools.inl
#include "objc_runtime_pools.inl"

void set_autorelease_enabled(bool enabled) { g_autorelease_enabled.store(enabled, std::memory_order_relaxed); }
bool autorelease_enabled() { return g_autorelease_enabled.load(std::memory_order_relaxed); }

void set_pool_managed(ObjcClass* cls, bool managed) {
    if (cls) cls->pool_managed.store(managed, std::memory_order_relaxed);
}

size_t set_pool_managed_by_prefix(std::initializer_list<const char*> prefixes) {
    size_t n = 0;
    std::lock_guard lock(g_objc_mtx);
    for (auto& [name, cls] : g_classes) {
        for (const char* p : prefixes) {
            if (name.compare(0, std::strlen(p), p) == 0) {
                cls->pool_managed.store(true, std::memory_order_relaxed);
                ++n;
                break;
            }
        }
    }
    return n;
}

void* autorelease_pool_push() {
    PoolTls& t = pool_tls();
    ++t.depth;
    count_event(kStArPushes, g_ar_pushes);
    // Token = number of objects below this pool + 1 (never null). Popping an outer pool also pops the inner ones.
    return reinterpret_cast<void*>(static_cast<uintptr_t>(t.objs.size()) + 1);
}

void autorelease_pool_pop(void* token) {
    if (!token) return;
    PoolTls& t = pool_tls();
    if (t.rv_handoff) t.flush_handoff();  // never on a correct handshake; the pool then still releases the object
    const size_t mark = static_cast<size_t>(reinterpret_cast<uintptr_t>(token) - 1);
    if (t.depth) --t.depth;
    if (mark <= t.objs.size()) t.drain_to(mark);
}

std::atomic<uintptr_t> g_autorelease_checkpoint_ra{0};

// One iteration of the checkpointed loop has ended (see objc_runtime.hpp). The first hit only records the mark:
// whatever the thread autoreleased before it (the loop's setup and its first iteration, a handful of objects) stays,
// as it would under objc4. Every later hit releases what was autoreleased since the previous one. A thread that does
// have a pool open is left alone: its pool pops will release the objects.
void autorelease_checkpoint_hit() {
    PoolTls& t = pool_tls();
    if (t.rv_handoff) t.flush_handoff();
    g_ckpt_hits.fetch_add(1, std::memory_order_relaxed);
    if (t.depth != 0) {
        if (g_ckpt_with_pool.fetch_add(1, std::memory_order_relaxed) == 0) {
            const ThreadLabel thread;
            CYP_LOGW(kTag, "Autorelease checkpoint: hit on thread %s with %u pool(s) open; nothing released there",
                     thread.text, t.depth);
        }
        return;
    }
    if (t.checkpoint_mark == PoolTls::kNoMark || t.objs.size() < t.checkpoint_mark) {
        if (t.checkpoint_mark == PoolTls::kNoMark) {
            const ThreadLabel thread;
            CYP_LOGI(kTag, "Autorelease checkpoint: first hit on thread %s (no pool open, %zu objects autoreleased "
                     "before it stay); from now on each hit releases what the thread autoreleased since the last",
                     thread.text, t.objs.size());
        }
        t.checkpoint_mark = t.objs.size();
        return;
    }
    const size_t n = t.objs.size() - t.checkpoint_mark;
    if (n) {
        t.drain_to(t.checkpoint_mark);
        g_ckpt_drained.fetch_add(n, std::memory_order_relaxed);
    }
}

ObjcObject* autorelease_object(ObjcObject* obj) {
    if (!is_valid_heap_objc_ptr(obj)) return obj;
    auto* hdr = reinterpret_cast<HostObjHeader*>(reinterpret_cast<uint8_t*>(obj) - sizeof(HostObjHeader));
    if (hdr->magic != kHostObjMagic) return obj;  // constant / static object: nothing to release
    ObjcClass* cls = hdr->cls;
    if (!cls || !cls->pool_managed.load(std::memory_order_relaxed) || !autorelease_enabled()) {
        if (cls) count_autorelease_ignored(cls);
        count_event(kStArIgnored, g_ar_ignored);
        return obj;
    }
    PoolTls& t = pool_tls();
    t.objs.push_back(obj);
    count_event(kStArAdded, g_ar_added);
    if (t.depth == 0) {
        // No pool on this thread: the object lives until the thread exits, as with objc4 (which logs "autoreleased
        // with no pool in place - just leaking"). Named once per thread so that a busy pool-less thread shows up.
        count_event(kStArNoPool, g_ar_no_pool);
        if (!t.warned && t.objs.size() >= 4096) {
            t.warned = true;
            CYP_LOGW(kTag, "Autorelease: this thread has released no pool for %zu autoreleased objects (latest "
                     "class %s): they stay alive until the thread exits", t.objs.size(), cls->name ? cls->name : "?");
        }
    }
    return obj;
}

// ARC return-value handshake: objc_runtime_handshake.inl
#include "objc_runtime_handshake.inl"

// super lookup, cyp_objc_msgSend asm: objc_runtime_super.inl
#include "objc_runtime_super.inl"

namespace {

// Apple ARM64 Mach-O internal ObjC ABI structs
struct RawObjcMethod {
    uint64_t name;   // const char*
    uint64_t types;  // const char*
    uint64_t imp;    // IMP
};

struct RawObjcMethodList {
    uint32_t entsize_and_flags;
    uint32_t count;
};

struct RawObjcClassRo {
    uint32_t flags;
    uint32_t instance_start;
    uint32_t instance_size;
    uint32_t reserved;
    uint64_t ivar_layout;
    uint64_t name;
    uint64_t base_methods;
    uint64_t base_protocols;
    uint64_t ivars;
    uint64_t weak_ivar_layout;
    uint64_t base_properties;
};

struct RawObjcClass {
    uint64_t isa;
    uint64_t superclass;
    uint64_t cache;
    uint64_t vtable;
    uint64_t data;  // pointer to class_ro_t (low bits are flags)
};

// Base NSObject methods
ObjcObject* ns_alloc(ObjcClass* cls, SEL) {
    ObjcClass* norm = normalize_class(cls);
    return alloc_object(norm, norm ? norm->instance_size : sizeof(ObjcObject));
}
ObjcObject* ns_init(ObjcObject* self, SEL) { return self; }
ObjcObject* ns_new(ObjcClass* cls, SEL s) { return ns_init(ns_alloc(cls, s), s); }
ObjcObject* ns_retain(ObjcObject* self, SEL) { retain_object(self); return self; }
void ns_release(ObjcObject* self, SEL) { release_object(self); }
ObjcObject* ns_autorelease(ObjcObject* self, SEL) { return autorelease_object(self); }

// NSAutoreleasePool: -init opens a pool on the calling thread, -release / -drain pop it (and free the object).
// The game's Metal backend creates and drains thousands of them per frame (metal-cpp NS::AutoreleasePool: +alloc,
// -init, -release through objc_msgSend). On the new paths (runtime audit O4) +alloc takes a drained object from the
// thread's free list (pool_object_alloc / pool_object_recycle) instead of calloc + free.
struct NSAutoreleasePoolObj : ObjcObject {
    void* token;
};
ObjcObject* nspool_alloc(ObjcClass* cls, SEL s) {
    if (!legacy() && g_pool_class && normalize_class(cls) == g_pool_class) return pool_object_alloc(g_pool_class);
    return ns_alloc(cls, s);  // legacy paths, or a subclass (its instance size may differ)
}
ObjcObject* nspool_init(NSAutoreleasePoolObj* self, SEL) {
    if (self) self->token = autorelease_pool_push();
    return self;
}
ObjcObject* nspool_new(ObjcClass* cls, SEL s) {
    return nspool_init(static_cast<NSAutoreleasePoolObj*>(nspool_alloc(cls, s)), s);
}
void nspool_drain(NSAutoreleasePoolObj* self, SEL) {
    if (!self) return;
    void* token = self->token;
    self->token = nullptr;
    autorelease_pool_pop(token);
    if (!legacy() && is_valid_heap_objc_ptr(self) && pool_object_recycle(self)) return;
    release_object(self);
}
void nspool_add_object(NSAutoreleasePoolObj*, SEL, ObjcObject* obj) { autorelease_object(obj); }
// -class and objc_opt_class: a class (or metaclass) object answers itself, like +[NSObject class] and objc4's
// objc_opt_class ("cls->isMetaClass() ? obj : cls"); an instance answers its isa. Before the runtime audit of
// 2026-11-30 both returned the isa for class receivers too, so [SomeClass class] gave the metaclass. A raw guest class pointer answers the host
// class it was registered as, which is what the rewritten __objc_classrefs hold.
ObjcClass* class_of(ObjcObject* self) {
    if (!self || !is_valid_heap_objc_ptr(self) || !self->isa) return nullptr;
    const ObjcClass* isa = normalize_class(self->isa);
    if (isa && isa->is_metaclass) return normalize_class(self);
    return self->isa;
}
ObjcClass* ns_class(ObjcObject* self, SEL) { return class_of(self); }
// -isKindOfClass: / objc_opt_isKindOfClass. The walk reads only the raw-class map and the superclass links, never a
// method table, so on the new paths (runtime audit O4) it takes no lock: normalize_class is lock-free and the links
// are read atomically (superclass_of). The legacy path took the exclusive g_objc_mtx, which every thread doing a type
// check contended for (and which never guarded the links anyway: register_macho_objc_metadata writes them without
// it). The depth limit matches the method lookups; a receiver that cannot be an object answers NO, as a message to it
// through objc_msgSend would.
bool ns_is_kind_of(ObjcObject* self, SEL, ObjcClass* cls) {
    if (!legacy()) {
        stat_add(kStKindOf);
        if (!self || !is_valid_heap_objc_ptr(self)) return false;
        const ObjcClass* target = normalize_class(cls);
        int depth = 0;
        for (const ObjcClass* c = normalize_class(self->isa); c != nullptr && depth < 64;
             c = normalize_class(superclass_of(c)), ++depth) {
            if (c == target) return true;
        }
        return false;
    }
    std::lock_guard lock(g_objc_mtx);
    ObjcClass* target = normalize_class(cls);
    for (ObjcClass* c = self ? normalize_class(self->isa) : nullptr; c; c = normalize_class(c->superclass)) {
        if (c == target) return true;
    }
    return false;
}
bool ns_responds_to(ObjcObject* self, SEL, SEL target) {
    if (!self || !target) return false;
    std::lock_guard lock(g_objc_mtx);
    for (ObjcClass* c = normalize_class(self->isa); c; c = normalize_class(c->superclass)) {
        if (c->methods.count(target)) return true;
    }
    return false;
}
// -[NSObject methodSignatureForSelector:]: nil, which is Foundation's answer for a selector the receiver does not
// implement (callers probe optional API with it before building an NSInvocation). Host methods carry no type
// encodings, so an implemented selector has no NSMethodSignature either: that case is logged as a gap, once per
// class + selector, because the caller will then treat the method as missing.
void* ns_method_signature(ObjcObject* self, SEL, SEL target) {
    const bool responds = ns_responds_to(self, nullptr, target);
    const char* cls_name = (self && self->isa && self->isa->name) ? self->isa->name : "<nil>";
    static std::mutex s_mtx;
    static std::unordered_set<std::string> s_logged;
    const std::string key = std::string(cls_name) + "::" + (target ? target : "<null>");
    std::lock_guard lock(s_mtx);
    if (s_logged.insert(key).second) {
        if (responds) {
            CYP_LOGW(kTag, "[%s methodSignatureForSelector:%s] -> nil: implemented, but NSMethodSignature is not "
                     "supported (the caller sees the method as missing)", cls_name, target ? target : "<null>");
        } else {
            CYP_LOGI(kTag, "[%s methodSignatureForSelector:%s] -> nil (not implemented)", cls_name,
                     target ? target : "<null>");
        }
    }
    return nullptr;
}

// Runtime C API
void* rt_objc_alloc(ObjcClass* cls) {
    ObjcClass* norm = normalize_class(cls);
    // objc4's objc_alloc sends +alloc when the class overrides it, as NSAutoreleasePool does here (nspool_alloc).
    if (norm && norm == g_pool_class && !legacy()) return pool_object_alloc(norm);
    return alloc_object(norm, norm ? norm->instance_size : sizeof(ObjcObject));
}
void* rt_objc_alloc_init(ObjcClass* cls) {
    static const SEL s_init = register_selector("init");
    void* obj = rt_objc_alloc(cls);
    return cyp_objc_msgSend(obj, s_init);
}
void* rt_objc_retain(void* obj) {
    retain_object(static_cast<ObjcObject*>(obj));
    return obj;
}
void rt_objc_release(void* obj) { release_object(static_cast<ObjcObject*>(obj)); }
// The return-value pair: on the legacy paths it is not elided (the callee's reference goes to the pool, the caller
// takes its own; same net result, a pool pop later). On the new paths (runtime audit O10) objc4's handshake: when the
// caller carries the `mov x29, x29` marker, the callee's reference is handed over and both halves are skipped (see
// autorelease_return_value for where that applies). For classes that are not pool-managed autorelease_object does
// nothing and the pair leaves one reference for ever, as before 0.1.96, on both paths.
void* rt_objc_autorelease(void* obj) { return autorelease_object(static_cast<ObjcObject*>(obj)); }
// The game reaches this through its __stubs (adrp / ldr / br x16), which keep x30: our return address is the one the
// game's method would have returned to, i.e. the caller's return point when the method tail-called us.
void* rt_objc_autoreleaseReturnValue(void* obj) {
    if (legacy()) return autorelease_object(static_cast<ObjcObject*>(obj));
    return autorelease_return_value(static_cast<ObjcObject*>(obj), __builtin_return_address(0));
}
void* rt_objc_retainAutoreleasedReturnValue(void* obj) {
    if (!legacy() && take_return_value(static_cast<ObjcObject*>(obj))) return obj;
    return rt_objc_retain(obj);
}
// Not imported by the 2.5 game binary (only objc_retainAutoreleasedReturnValue is); provided with objc4's semantics so
// that the handshake is complete. claim = retain-or-take (no marker needed in objc4 since macOS 13); unsafeClaim =
// the caller keeps nothing: a handed-over reference is released at once, otherwise the object stays in its pool.
void* rt_objc_claimAutoreleasedReturnValue(void* obj) { return rt_objc_retainAutoreleasedReturnValue(obj); }
void* rt_objc_unsafeClaimAutoreleasedReturnValue(void* obj) {
    if (!legacy() && take_return_value(static_cast<ObjcObject*>(obj))) release_object(static_cast<ObjcObject*>(obj));
    return obj;
}
void* rt_objc_retainAutorelease(void* obj) {
    rt_objc_retain(obj);
    return autorelease_object(static_cast<ObjcObject*>(obj));
}
void* rt_objc_autoreleasePoolPush() { return autorelease_pool_push(); }
void rt_objc_autoreleasePoolPop(void* token) { autorelease_pool_pop(token); }
void rt_objc_storeStrong(void** location, void* obj) {
    void* prev = *location;
    if (obj != prev) {
        rt_objc_retain(obj);
        *location = obj;
        rt_objc_release(prev);
    }
}
ObjcClass* rt_objc_opt_class(void* obj) { return class_of(static_cast<ObjcObject*>(obj)); }
bool rt_objc_opt_isKindOfClass(void* obj, ObjcClass* cls) {
    return ns_is_kind_of(static_cast<ObjcObject*>(obj), nullptr, cls);
}
bool rt_objc_opt_respondsToSelector(void* obj, SEL sel) {
    return ns_responds_to(static_cast<ObjcObject*>(obj), nullptr, sel);
}
void* rt_objc_getAssociatedObject(void* obj, const void* key) {
    std::lock_guard lock(g_objc_mtx);
    auto oit = g_assoc_objects.find(obj);
    if (oit == g_assoc_objects.end()) return nullptr;
    auto kit = oit->second.find(key);
    return (kit != oit->second.end()) ? kit->second : nullptr;
}
void rt_objc_setAssociatedObject(void* obj, const void* key, void* value, uintptr_t /*policy*/) {
    std::lock_guard lock(g_objc_mtx);
    if (value) g_assoc_objects[obj][key] = value;
    else g_assoc_objects[obj].erase(key);
}
void rt_objc_copyStruct(void* dest, const void* src, ptrdiff_t size, bool /*atomic*/, bool /*hasStrong*/) {
    if (dest && src && size > 0) std::memcpy(dest, src, static_cast<size_t>(size));
}
// Compiler-synthesized accessors of `atomic` / non-trivial ObjC properties (objc4 objc-accessors.mm).
// Before 0.1.20 getProperty returned nil and the setters did nothing: every such property of the game's
// own classes read as nil (e.g. -[GameApplicationDelegate connectedControllers], so the controller was
// never assigned to a player). Atomic slots are guarded by address-striped locks like objc4's PropertyLocks.
std::mutex& property_lock(const void* slot) {
    static std::mutex s_locks[64];
    return s_locks[(reinterpret_cast<uintptr_t>(slot) >> 4) & 63];
}
void* rt_objc_getProperty(void* self, SEL /*cmd*/, ptrdiff_t offset, bool atomic) {
    if (!self) return nullptr;
    void** slot = reinterpret_cast<void**>(static_cast<uint8_t*>(self) + offset);
    if (!atomic) return *slot;
    std::lock_guard lock(property_lock(slot));
    return *slot;  // +0 (no autorelease pools here; objc4 returns retain+autorelease, net +0)
}
void set_property_impl(void* self, ptrdiff_t offset, void* new_value, bool atomic) {
    if (!self) return;
    void** slot = reinterpret_cast<void**>(static_cast<uint8_t*>(self) + offset);
    rt_objc_retain(new_value);
    void* old = nullptr;
    if (atomic) {
        std::lock_guard lock(property_lock(slot));
        old = *slot;
        *slot = new_value;
    } else {
        old = *slot;
        *slot = new_value;
    }
    rt_objc_release(old);
}
void rt_objc_setProperty_atomic(void* self, SEL /*cmd*/, void* new_value, ptrdiff_t offset) {
    set_property_impl(self, offset, new_value, true);
}
void rt_objc_setProperty_nonatomic(void* self, SEL /*cmd*/, void* new_value, ptrdiff_t offset) {
    set_property_impl(self, offset, new_value, false);
}
void* rt_objc_getProtocol(const char* /*name*/) { return nullptr; }
// Called by fast enumeration when the collection's mutation counter changed under it. Foundation raises
// NSGenericException ("Collection was mutated while being enumerated"); nothing here can catch that, so this logs the
// collection and the guest call site, then aborts.
void rt_objc_enumerationMutation(void* obj) {
    const bool valid = is_valid_heap_objc_ptr(obj) && static_cast<ObjcObject*>(obj)->isa;
    const ObjcClass* cls = valid ? normalize_class(static_cast<ObjcObject*>(obj)->isa) : nullptr;
    void* caller = __builtin_return_address(0);
    const ThreadLabel thread;
    CYP_LOGE(kTag, "objc_enumerationMutation: collection %p (%s) was mutated while being enumerated; called from %p "
             "(game vm 0x%llx), thread %s. Aborting (Foundation raises NSGenericException here).", obj,
             (cls && cls->name) ? cls->name : "?", caller, static_cast<unsigned long long>(game_vm_of(caller)),
             thread.text);
    std::abort();
}
// objc4 forwards both to libc++abi: with ___objc_personality_v0 = __gxx_personality_v0 (register_objc_runtime) the
// exception that reaches an @catch / @finally landing pad is a C++ exception and must be begun and ended as one.
void* rt_objc_begin_catch(void* exc) { return __cxa_begin_catch(exc); }
void rt_objc_end_catch() { __cxa_end_catch(); }

}  // namespace

void load_raw_method_list(ObjcClass* target, uint64_t base_methods_addr) {
    if (!target || !base_methods_addr) return;
    const auto* mlist = reinterpret_cast<const RawObjcMethodList*>(base_methods_addr);
    bool is_small = (mlist->entsize_and_flags & 0x80000000u) != 0;
    uint32_t entsize = mlist->entsize_and_flags & 0xFFFFu;
    const uint8_t* ptr = reinterpret_cast<const uint8_t*>(mlist) + sizeof(RawObjcMethodList);
    if (!is_small && entsize >= sizeof(RawObjcMethod)) {
        for (uint32_t m = 0; m < mlist->count; ++m) {
            const auto* meth = reinterpret_cast<const RawObjcMethod*>(ptr + m * entsize);
            if (meth->name && meth->imp) {
                register_method(target, reinterpret_cast<const char*>(meth->name),
                                reinterpret_cast<IMP>(meth->imp));
            }
        }
    } else if (is_small && entsize == 12) {
        for (uint32_t m = 0; m < mlist->count; ++m) {
            const int32_t* offs = reinterpret_cast<const int32_t*>(ptr + m * 12);
            const int8_t* base = reinterpret_cast<const int8_t*>(offs);
            const char* const* mname_ptr = reinterpret_cast<const char* const*>(base + offs[0]);
            const void* imp = reinterpret_cast<const void*>(base + 8 + offs[2]);
            if (mname_ptr && *mname_ptr && imp) {
                register_method(target, *mname_ptr, const_cast<void*>(imp));
            }
        }
    }
}

namespace {
// Arms the autorelease checkpoint (objc_runtime.hpp) in the game's frame-generation present thread, vm 0x103a96518.
// Its loop (0x103a965d8..0x103a969dc) runs twice per queued frame: -nextDrawable, -commandBuffer, encodeWaitForEvent,
// -blitCommandEncoder + copy + endEncoding, encodeSignalEvent, presentDrawable[:afterMinimumDuration:], commit. All of
// it is plain objc_msgSend (metal-cpp style, no ARC) and no pool is ever pushed, so each presented frame left a
// drawable, a command buffer and a blit encoder in the thread's pool-less autorelease list for good (~5000 of each
// after a few minutes of frame generation, audit 2026-11-30). At 0x103a969bc the iteration has committed both
// command buffers and calls std::mutex::lock (the frames-in-flight counter): the checkpoint fires there. The words
// around the call are compared first; a different game build leaves it disarmed.
void arm_fg_present_checkpoint(const loader::LoadedImage& img) {
    constexpr uint64_t kWindowVm = 0x103a969a8;
    constexpr uint64_t kReturnVm = 0x103a969c0;  // after `bl std::mutex::lock` at 0x103a969bc
    static constexpr uint32_t kExpected[] = {
        0xf9401be0,  // ldr  x0, [sp, #0x30]
        0xb4000400,  // cbz  x0, 0x103a96a2c
        0x3940e3e8,  // ldrb w8, [sp, #0x38]
        0x7100051f,  // cmp  w8, #0x1
        0x540002a0,  // b.eq 0x103a96a0c
        0x94604762,  // bl   0x1052a8744 (stub: std::__1::mutex::lock)
        0x3900e3f9,  // strb w25, [sp, #0x38]
        0xb9411668,  // ldr  w8, [x19, #0x114]
        0x71000508,  // subs w8, w8, #0x1
        0xb9011668,  // str  w8, [x19, #0x114]
    };
    const auto* first = static_cast<const uint8_t*>(img.vm_to_host(kWindowVm));
    const auto* last = static_cast<const uint8_t*>(img.vm_to_host(kWindowVm + sizeof(kExpected) - 1));
    if (!first || !last || std::memcmp(first, kExpected, sizeof(kExpected)) != 0) {
        CYP_LOGW(kTag, "Autorelease checkpoint NOT armed: the code at vm 0x%llx is not the frame-generation present "
                 "loop this runtime knows (different game build?). Its drawables / command buffers / blit encoders "
                 "will stay alive (the pool-less autorelease warning names that thread).",
                 static_cast<unsigned long long>(kWindowVm));
        return;
    }
    const auto ra = reinterpret_cast<uintptr_t>(img.vm_to_host(kReturnVm));
    g_autorelease_checkpoint_ra.store(ra, std::memory_order_release);
    CYP_LOGI(kTag, "Autorelease checkpoint armed: frame-generation present thread, std::mutex::lock returning to vm "
             "0x%llx (host %p); its pool-less autoreleases are released once per loop iteration",
             static_cast<unsigned long long>(kReturnVm), reinterpret_cast<void*>(ra));
}
}  // namespace

void register_macho_objc_metadata(const loader::LoadedImage& img) {
    if (img.parsed.header.filetype == macho::kMhExecute) {
        g_main_slide.store(img.slide, std::memory_order_relaxed);
        g_main_span_end.store(img.span_start + img.span_size, std::memory_order_relaxed);
        g_main_span_start.store(img.span_start, std::memory_order_relaxed);
        arm_fg_present_checkpoint(img);
    }

    // Intern all __objc_selrefs pointers so selector comparisons work
    for (const char* seg_name : {"__DATA", "__DATA_CONST"}) {
        if (const auto* sec = img.parsed.find_section(seg_name, "__objc_selrefs")) {
            auto** refs = reinterpret_cast<const char**>(img.vm_to_host(sec->addr));
            size_t cnt = sec->size / sizeof(char*);
            for (size_t i = 0; i < cnt; ++i) {
                if (refs[i]) refs[i] = register_selector(refs[i]);
            }
        }
    }

    // Pass 1: register all guest classes from __objc_classlist and record raw -> host ObjcClass* mapping
    struct PendingClass {
        RawObjcClass* raw;
        const RawObjcClassRo* ro;
        ObjcClass* host;
    };
    std::vector<PendingClass> pending;

    for (const char* seg_name : {"__DATA_CONST", "__DATA"}) {
        if (const auto* sec = img.parsed.find_section(seg_name, "__objc_classlist")) {
            auto** raw_classes = reinterpret_cast<RawObjcClass**>(img.vm_to_host(sec->addr));
            size_t cnt = sec->size / sizeof(RawObjcClass*);
            for (size_t i = 0; i < cnt; ++i) {
                RawObjcClass* rc = raw_classes[i];
                if (!rc) continue;
                auto* ro = reinterpret_cast<const RawObjcClassRo*>(rc->data & ~0x7ULL);
                if (!ro || !ro->name) continue;
                const char* cname = reinterpret_cast<const char*>(ro->name);
                ObjcClass* registered = register_class(cname, g_ns_object_class,
                                                       std::max<size_t>(ro->instance_size, sizeof(ObjcObject)));
                {
                    // Both views of the map change together (normalize_class reads the lock-free one on the new
                    // paths, g_raw_class_map on the legacy paths).
                    std::unique_lock lock(g_raw_mtx);
                    g_raw_class_map[rc] = registered;
                    raw_map_set_locked(rc, registered);
                    if (rc->isa && registered->isa) {
                        g_raw_class_map[reinterpret_cast<const void*>(rc->isa)] = registered->isa;
                        raw_map_set_locked(reinterpret_cast<const void*>(rc->isa), registered->isa);
                    }
                }
                pending.push_back({rc, ro, registered});
            }
        }
    }

    // Pass 2: link superclasses (including guest-to-guest) & load instance + class methods
    for (const auto& pc : pending) {
        ObjcClass* super_cls = g_ns_object_class;
        if (pc.raw->superclass) {
            super_cls = normalize_class(reinterpret_cast<void*>(pc.raw->superclass));
        }
        // Atomic stores: isKindOfClass reads the links without a lock on the new paths (superclass_of).
        __atomic_store_n(&pc.host->superclass, super_cls, __ATOMIC_RELEASE);
        if (pc.host->isa && super_cls && super_cls->isa) {
            __atomic_store_n(&pc.host->isa->superclass, super_cls->isa, __ATOMIC_RELEASE);
        }
        load_raw_method_list(pc.host, pc.ro->base_methods);
        if (pc.raw->isa && pc.host->isa) {
            const auto* meta_rc = reinterpret_cast<const RawObjcClass*>(pc.raw->isa);
            const auto* meta_ro = reinterpret_cast<const RawObjcClassRo*>(meta_rc->data & ~0x7ULL);
            if (meta_ro) {
                load_raw_method_list(pc.host->isa, meta_ro->base_methods);
            }
        }
        CYP_LOGI(kTag, "Registered guest ObjC class: %s (inst=%u)", pc.host->name, pc.ro->instance_size);
    }
    // Superclass links changed outside the method tables: cached lookups through these classes may be stale.
    imp_cache_invalidate();

    // Pass 3: rewrite __objc_classrefs and __objc_superrefs from RawObjcClass* to host ObjcClass*
    for (const char* seg_name : {"__DATA", "__DATA_CONST"}) {
        for (const char* sec_name : {"__objc_classrefs", "__objc_superrefs"}) {
            if (const auto* sec = img.parsed.find_section(seg_name, sec_name)) {
                auto** refs = reinterpret_cast<void**>(img.vm_to_host(sec->addr));
                size_t cnt = sec->size / sizeof(void*);
                for (size_t i = 0; i < cnt; ++i) {
                    if (refs[i]) {
                        refs[i] = normalize_class(refs[i]);
                    }
                }
            }
        }
    }
}

namespace {
void log_paths_mode(const char* source) {
    if (legacy()) {
        CYP_LOGI(kTag, "ObjC runtime paths: LEGACY (%s): shared_mutex normalize_class, shared object / autorelease "
                 "counters, calloc'ed NSAutoreleasePool objects, isKindOfClass and objc_msgSendSuper2 under the runtime "
                 "mutex, no return-value handshake", source);
    } else {
        CYP_LOGI(kTag, "ObjC runtime paths: new (%s): lock-free normalize_class, per-thread object / autorelease "
                 "counters, NSAutoreleasePool free list, isKindOfClass without the mutex, objc_msgSendSuper2 cache, "
                 "return-value handshake (mov x29,x29)", source);
    }
}
}  // namespace

void set_legacy_paths(bool legacy_on) {
    g_legacy_paths.on.store(legacy_on, std::memory_order_relaxed);
    g_legacy_paths_set.store(true, std::memory_order_relaxed);
    log_paths_mode("set_legacy_paths");
}

bool legacy_paths() { return legacy(); }

void register_objc_runtime(loader::SymbolResolver& resolver) {
    if (!g_ns_object_class) {
        g_ns_object_meta = new ObjcClass();
        g_ns_object_meta->name = "NSObject";
        g_ns_object_meta->is_metaclass = true;
        g_ns_object_meta->isa = g_ns_object_meta;

        g_ns_object_class = new ObjcClass();
        g_ns_object_class->name = "NSObject";
        g_ns_object_class->isa = g_ns_object_meta;
        g_ns_object_meta->superclass = g_ns_object_class;
        g_ns_object_meta->stats_index = g_next_stats_index.fetch_add(1, std::memory_order_relaxed);
        g_ns_object_class->stats_index = g_next_stats_index.fetch_add(1, std::memory_order_relaxed);

        {
            std::lock_guard lock(g_objc_mtx);
            g_classes["NSObject"] = g_ns_object_class;
        }

        register_class_method(g_ns_object_class, "alloc", reinterpret_cast<IMP>(&ns_alloc));
        register_class_method(g_ns_object_class, "new", reinterpret_cast<IMP>(&ns_new));
        register_method(g_ns_object_class, "init", reinterpret_cast<IMP>(&ns_init));
        register_method(g_ns_object_class, "retain", reinterpret_cast<IMP>(&ns_retain));
        register_method(g_ns_object_class, "release", reinterpret_cast<IMP>(&ns_release));
        register_method(g_ns_object_class, "autorelease", reinterpret_cast<IMP>(&ns_autorelease));
        register_method(g_ns_object_class, "class", reinterpret_cast<IMP>(&ns_class));
        register_method(g_ns_object_class, "isKindOfClass:", reinterpret_cast<IMP>(&ns_is_kind_of));
        register_method(g_ns_object_class, "respondsToSelector:", reinterpret_cast<IMP>(&ns_responds_to));
        register_method(g_ns_object_class, "methodSignatureForSelector:", reinterpret_cast<IMP>(&ns_method_signature));

        // The game's Metal backend brackets its work with NSAutoreleasePool objects (metal-cpp NS::AutoreleasePool).
        ObjcClass* pool_cls = register_class("NSAutoreleasePool", g_ns_object_class, sizeof(NSAutoreleasePoolObj));
        g_pool_class = pool_cls;
        // Own +alloc (it was NSObject's) for the per-thread free list of pool objects; on the legacy paths it
        // forwards to ns_alloc.
        register_class_method(pool_cls, "alloc", reinterpret_cast<IMP>(&nspool_alloc));
        register_class_method(pool_cls, "new", reinterpret_cast<IMP>(&nspool_new));
        register_method(pool_cls, "init", reinterpret_cast<IMP>(&nspool_init));
        register_method(pool_cls, "drain", reinterpret_cast<IMP>(&nspool_drain));
        register_method(pool_cls, "release", reinterpret_cast<IMP>(&nspool_drain));
        register_method(pool_cls, "addObject:", reinterpret_cast<IMP>(&nspool_add_object));
    }

    auto reg = [&](const char* name, auto ptr) {
        resolver.register_host_library_symbol("libobjc.A.dylib", name, reinterpret_cast<void*>(ptr));
    };

    reg("_OBJC_CLASS_$_NSObject", g_ns_object_class);
    reg("_OBJC_METACLASS_$_NSObject", g_ns_object_meta);
    reg("__objc_empty_cache", g_empty_cache);
    reg("_objc_msgSend", &cyp_objc_msgSend);
    reg("_objc_msgSendSuper2", &cyp_objc_msgSendSuper2);
    reg("_objc_alloc", &rt_objc_alloc);
    reg("_objc_alloc_init", &rt_objc_alloc_init);
    reg("_objc_retain", &rt_objc_retain);
    reg("_objc_release", &rt_objc_release);
    reg("_objc_autorelease", &rt_objc_autorelease);
    reg("_objc_autoreleaseReturnValue", &rt_objc_autoreleaseReturnValue);
    reg("_objc_retainAutoreleasedReturnValue", &rt_objc_retainAutoreleasedReturnValue);
    reg("_objc_claimAutoreleasedReturnValue", &rt_objc_claimAutoreleasedReturnValue);
    reg("_objc_unsafeClaimAutoreleasedReturnValue", &rt_objc_unsafeClaimAutoreleasedReturnValue);
    reg("_objc_retainAutorelease", &rt_objc_retainAutorelease);
    reg("_objc_autoreleasePoolPush", &rt_objc_autoreleasePoolPush);
    reg("_objc_autoreleasePoolPop", &rt_objc_autoreleasePoolPop);
    reg("_objc_storeStrong", &rt_objc_storeStrong);
    reg("_objc_opt_class", &rt_objc_opt_class);
    reg("_objc_opt_isKindOfClass", &rt_objc_opt_isKindOfClass);
    reg("_objc_opt_respondsToSelector", &rt_objc_opt_respondsToSelector);
    reg("_sel_registerName", &register_selector);
    reg("_objc_lookUpClass", &rt_lookup_class_logged);
    reg("_objc_getClass", &rt_lookup_class_logged);
    reg("_objc_getRequiredClass", &rt_lookup_class_logged);
    reg("_objc_getProtocol", &rt_objc_getProtocol);
    reg("_objc_getProperty", &rt_objc_getProperty);
    reg("_objc_setProperty_atomic", &rt_objc_setProperty_atomic);
    reg("_objc_setProperty_nonatomic", &rt_objc_setProperty_nonatomic);
    reg("_objc_getAssociatedObject", &rt_objc_getAssociatedObject);
    reg("_objc_setAssociatedObject", &rt_objc_setAssociatedObject);
    reg("_objc_copyStruct", &rt_objc_copyStruct);
    reg("_objc_enumerationMutation", &rt_objc_enumerationMutation);
    reg("_objc_begin_catch", &rt_objc_begin_catch);
    reg("_objc_end_catch", &rt_objc_end_catch);
    // objc4's __objc_personality_v0 is a forwarder to __gxx_personality_v0 (ObjC exceptions are C++ exceptions whose
    // @catch type is an objc_ehtype_t). In this game only the Wwise AVAudioEngine sink (20 functions at vm
    // 0x100498240..0x10049adcc) uses it: ARC cleanups and four @catch sites. Before the runtime audit of
    // 2026-11-30 it returned 0 (_URC_NO_REASON), which libunwind's search phase turns into _URC_FATAL_PHASE1_ERROR:
    // any exception unwinding through one of those frames ended in std::terminate. OBJC_EHTYPE_$_NSException carries a
    // real host type_info vtable (frameworks_ext.cpp), so its can_catch() answers "no" to every C++ exception, as
    // objc4's does.
    reg("___objc_personality_v0", &__gxx_personality_v0);

    if (!g_legacy_paths_set.load(std::memory_order_relaxed)) log_paths_mode("default; set_legacy_paths not called");
}

}  // namespace cyport::objc
