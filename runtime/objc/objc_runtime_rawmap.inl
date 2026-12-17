// objc_runtime.cpp, part: lock-free raw guest->host class map, stats, IMP cache.
// Included verbatim by objc_runtime.cpp at its original position: one translation unit,
// so everything above the include is visible here.

// --- Raw guest class -> host class without a lock (runtime audit O4) ---
// normalize_class runs on every alloc, -class, isKindOfClass and slow lookup. Under g_raw_mtx each call did two atomic
// read-modify-writes on the shared_mutex's one cache line, which every game thread shares (about 6000
// NSAutoreleasePool alloc + release pairs per frame alone, each normalizing twice). The map only changes while an
// image's ObjC metadata is registered, so it is mirrored into an open-addressing table that readers probe without a
// lock, like the objc_msgSend cache: a slot is filled once (value first, then the key with a release store; a key that
// is set again only gets a new value), a grown table is a fresh copy published with a release store, and replaced
// tables are never freed (a reader may still be probing one; with doubling growth they add up to less than the live
// table). Writers hold g_raw_mtx exclusively and update g_raw_class_map in the same critical section, so the legacy
// path (which keeps reading the std::unordered_map) and this table always agree.
constexpr uint64_t kRawMapMinCapacity = 1024;
struct RawMapEntry {
    std::atomic<uintptr_t> key;  // raw class / metaclass pointer, 0 = empty slot
    std::atomic<ObjcClass*> value;
};
struct RawMap {
    uint64_t mask;   // capacity - 1 (a power of two)
    uint64_t shift;  // 64 - log2(capacity)
    uint64_t count;  // filled slots (written under g_raw_mtx only)
    RawMapEntry entries[1];
};
std::atomic<RawMap*> g_raw_map{nullptr};
std::vector<RawMap*> g_raw_map_retired;  // replaced tables, kept alive for readers (written under g_raw_mtx)

uint64_t raw_map_slot(const RawMap* m, uintptr_t key) { return ((key >> 3) * kImpHashMul) >> m->shift; }

void raw_map_put(RawMap* m, uintptr_t key, ObjcClass* value) {
    for (uint64_t i = raw_map_slot(m, key);; i = (i + 1) & m->mask) {
        RawMapEntry& e = m->entries[i];
        const uintptr_t k = e.key.load(std::memory_order_relaxed);
        if (k == key) {
            e.value.store(value, std::memory_order_release);
            return;
        }
        if (k == 0) {
            e.value.store(value, std::memory_order_relaxed);
            e.key.store(key, std::memory_order_release);
            ++m->count;
            return;
        }
    }
}

// Caller holds g_raw_mtx exclusively (and writes g_raw_class_map in the same critical section).
void raw_map_set_locked(const void* raw, ObjcClass* host) {
    const auto key = reinterpret_cast<uintptr_t>(raw);
    if (key == 0) return;
    RawMap* m = g_raw_map.load(std::memory_order_relaxed);
    if (!m || (m->count + 1) * 2 > m->mask + 1) {
        // Grow (or create) at load factor 1/2, so a probe always meets an empty slot quickly.
        const uint64_t cap = m ? (m->mask + 1) * 2 : kRawMapMinCapacity;
        uint32_t bits = 0;
        while ((1ULL << bits) < cap) ++bits;
        auto* n = static_cast<RawMap*>(
            std::calloc(1, offsetof(RawMap, entries) + sizeof(RawMapEntry) * (1ULL << bits)));
        if (!n) {
            // A missing entry would silently turn a guest class into a bogus host class: stop here, as alloc_object does.
            CYP_LOGE(kTag, "calloc failed for the raw class map (%llu slots)", static_cast<unsigned long long>(cap));
            std::abort();
        }
        n->mask = (1ULL << bits) - 1;
        n->shift = 64 - bits;
        if (m) {
            for (uint64_t i = 0; i <= m->mask; ++i) {
                const uintptr_t k = m->entries[i].key.load(std::memory_order_relaxed);
                if (k) raw_map_put(n, k, m->entries[i].value.load(std::memory_order_relaxed));
            }
            g_raw_map_retired.push_back(m);
        }
        g_raw_map.store(n, std::memory_order_release);
        m = n;
    }
    raw_map_put(m, key, host);
}

// Host class of a raw guest class / metaclass pointer; nullptr when `p` is none (a host class, an object, nil).
ObjcClass* raw_map_find(const void* p) {
    const RawMap* m = g_raw_map.load(std::memory_order_acquire);
    if (!m || !p) return nullptr;
    const auto key = reinterpret_cast<uintptr_t>(p);
    for (uint64_t i = raw_map_slot(m, key);; i = (i + 1) & m->mask) {
        const RawMapEntry& e = m->entries[i];
        const uintptr_t k = e.key.load(std::memory_order_acquire);
        if (k == key) return e.value.load(std::memory_order_acquire);
        if (k == 0) return nullptr;
    }
}

ObjcClass* normalize_class(void* ptr) {
    if (!ptr) return nullptr;
    if (!legacy()) {
        ObjcClass* host = raw_map_find(ptr);
        return host ? host : static_cast<ObjcClass*>(ptr);
    }
    std::shared_lock lock(g_raw_mtx);
    auto it = g_raw_class_map.find(ptr);
    if (it != g_raw_class_map.end()) return it->second;
    return static_cast<ObjcClass*>(ptr);
}

// Superclass link read without g_objc_mtx (isKindOfClass on the new paths). The links are written only while an
// image's metadata is registered (register_macho_objc_metadata stores them with release), never torn on AArch64.
ObjcClass* superclass_of(const ObjcClass* c) { return __atomic_load_n(&c->superclass, __ATOMIC_ACQUIRE); }

// --- Per-thread statistics (runtime audit O4) ---
// The object and autorelease counters were shared atomics: every alloc and release did two read-modify-writes on its
// class's cache line (ObjcClass::live / created: the same line for every NSAutoreleasePool of every thread), every
// pool push, autorelease and pool release one more on a g_ar_* counter. On the new paths each thread adds to its own
// block instead (still an atomic add, but on a line no other thread writes, so it costs a few cycles and no cache-line
// transfer) and log_object_stats sums the blocks. Blocks are never freed: they stay on g_stats_all, which the logger
// walks without a lock, and the block of an exited thread goes to the next new thread, which keeps adding to the same
// totals. An update that arrives after the owner gave its block back (a later thread-exit destructor releasing an
// object) is still an atomic add, so two writers on one block lose nothing.
enum StatId : unsigned {
    kStArAdded,       // autoreleases that went into a pool (g_ar_added on the legacy paths)
    kStArReleased,    // objects released by pool pops / checkpoint (g_ar_released)
    kStArNoPool,      // autoreleases on a thread with no pool open (g_ar_no_pool)
    kStArPushes,      // pools pushed (g_ar_pushes)
    kStArIgnored,     // autoreleases ignored, class not pool-managed (g_ar_ignored)
    kStPoolReused,    // NSAutoreleasePool objects taken from the thread's free list
    kStPoolFresh,     // NSAutoreleasePool objects calloc'ed (free list empty)
    kStSuperHits,     // objc_msgSendSuper2 lookups answered by g_super_cache
    kStSuperMisses,   // objc_msgSendSuper2 lookups under g_objc_mtx
    kStKindOf,        // -isKindOfClass: / objc_opt_isKindOfClass on the lock-free path
    kStRvElided,      // objc_retainAutoreleasedReturnValue / claim took the callee's reference: no pool, no retain
    kStRvNotManaged,  // objc_autoreleaseReturnValue of a class that is not pool-managed (no hand-off, see below)
    kStRvOutside,     // objc_autoreleaseReturnValue returning outside the game image (our C++ called the method)
    kStRvNoMarker,    // objc_autoreleaseReturnValue whose caller has no `mov x29, x29` after the call
    kStRvStale,       // a hand-off that the next call did not claim (given to the pool instead)
    kStCount
};
struct ClassStats {
    std::atomic<int64_t> live{0};
    std::atomic<uint64_t> created{0};
    std::atomic<uint64_t> ignored{0};
};
constexpr uint32_t kClassStatsChunk = 128;   // classes per chunk (3 KiB, allocated when the thread first counts one)
constexpr uint32_t kClassStatsChunks = 128;  // index limit 16384; a class past it keeps its shared atomics
// Cache-line aligned, like the blocks: two threads' allocations never share a line.
struct alignas(64) ClassStatsChunk {
    ClassStats c[kClassStatsChunk];
};
struct alignas(64) ThreadStats {
    std::atomic<uint64_t> n[kStCount]{};
    std::atomic<ClassStatsChunk*> chunks[kClassStatsChunks]{};
    ThreadStats* next_all = nullptr;   // registry link, set before the block is published on g_stats_all
    ThreadStats* next_free = nullptr;  // free-list link (g_stats_mtx)
};
std::atomic<ThreadStats*> g_stats_all{nullptr};
std::mutex g_stats_mtx;               // the free list below
ThreadStats* g_stats_free = nullptr;  // blocks of exited threads
std::atomic<uint32_t> g_next_stats_index{1};  // next ObjcClass::stats_index (0 = none)
thread_local ThreadStats* t_stats = nullptr;  // trivially destructible: still valid during thread-exit destructors

void note_thread_stats_attached();  // defined with PoolTls: its destructor gives the block back at thread exit

ThreadStats* attach_thread_stats() {
    ThreadStats* s = nullptr;
    {
        std::lock_guard lock(g_stats_mtx);
        s = g_stats_free;
        if (s) {
            g_stats_free = s->next_free;
            s->next_free = nullptr;
        }
    }
    if (!s) {
        s = new ThreadStats();
        ThreadStats* head = g_stats_all.load(std::memory_order_relaxed);
        do {
            s->next_all = head;
        } while (!g_stats_all.compare_exchange_weak(head, s, std::memory_order_release, std::memory_order_relaxed));
    }
    t_stats = s;
    note_thread_stats_attached();
    return s;
}

// Thread exit: the block goes to the free list. t_stats keeps pointing at it (see above: late adds stay exact).
void detach_thread_stats() {
    ThreadStats* s = t_stats;
    if (!s) return;
    std::lock_guard lock(g_stats_mtx);
    s->next_free = g_stats_free;
    g_stats_free = s;
}

inline ThreadStats* thread_stats() {
    ThreadStats* s = t_stats;
    return s ? s : attach_thread_stats();
}
inline void stat_add(StatId id, uint64_t v = 1) { thread_stats()->n[id].fetch_add(v, std::memory_order_relaxed); }
// The shared counter on the legacy paths, the thread's block otherwise.
inline void count_event(StatId id, std::atomic<uint64_t>& shared, uint64_t v = 1) {
    if (legacy()) {
        shared.fetch_add(v, std::memory_order_relaxed);
    } else {
        stat_add(id, v);
    }
}
uint64_t stat_total(StatId id) {
    uint64_t sum = 0;
    for (const ThreadStats* s = g_stats_all.load(std::memory_order_acquire); s; s = s->next_all) {
        sum += s->n[id].load(std::memory_order_relaxed);
    }
    return sum;
}

// The calling thread's counters of `cls`, nullptr when the class has no index (it then uses its shared atomics).
ClassStats* class_stats(const ObjcClass* cls) {
    const uint32_t idx = cls->stats_index;
    if (idx == 0 || idx >= kClassStatsChunk * kClassStatsChunks) return nullptr;
    std::atomic<ClassStatsChunk*>& slot = thread_stats()->chunks[idx / kClassStatsChunk];
    ClassStatsChunk* chunk = slot.load(std::memory_order_acquire);
    if (!chunk) {
        // Normally only the owner writes here; the CAS covers a late writer on a block handed to a new thread.
        auto* fresh = new ClassStatsChunk();
        if (slot.compare_exchange_strong(chunk, fresh, std::memory_order_acq_rel, std::memory_order_acquire)) {
            chunk = fresh;
        } else {
            delete fresh;
        }
    }
    return &chunk->c[idx % kClassStatsChunk];
}

void count_object_created(ObjcClass* cls) {
    if (!legacy()) {
        if (ClassStats* cs = class_stats(cls)) {
            cs->live.fetch_add(1, std::memory_order_relaxed);
            cs->created.fetch_add(1, std::memory_order_relaxed);
            return;
        }
    }
    cls->live.fetch_add(1, std::memory_order_relaxed);
    cls->created.fetch_add(1, std::memory_order_relaxed);
}
void count_object_freed(ObjcClass* cls) {
    if (!legacy()) {
        if (ClassStats* cs = class_stats(cls)) {
            cs->live.fetch_sub(1, std::memory_order_relaxed);
            return;
        }
    }
    cls->live.fetch_sub(1, std::memory_order_relaxed);
}
void count_autorelease_ignored(ObjcClass* cls) {
    if (!legacy()) {
        if (ClassStats* cs = class_stats(cls)) {
            cs->ignored.fetch_add(1, std::memory_order_relaxed);
            return;
        }
    }
    cls->autorelease_ignored.fetch_add(1, std::memory_order_relaxed);
}

uint64_t imp_slot(const ImpCache* c, uintptr_t isa, uintptr_t sel) {
    return ((isa ^ (sel << 7)) * kImpHashMul) >> c->shift;
}

ImpCache* new_imp_cache(uint64_t capacity) {
    uint32_t bits = 0;
    while ((1ULL << bits) < capacity) ++bits;
    const size_t bytes = offsetof(ImpCache, entries) + sizeof(ImpCacheEntry) * (1ULL << bits);
    auto* c = static_cast<ImpCache*>(std::calloc(1, bytes));
    if (!c) return nullptr;
    c->mask = (1ULL << bits) - 1;
    c->shift = 64 - bits;
    c->mul = kImpHashMul;
    c->count = 0;
    return c;
}

// Caller holds g_imp_cache_mtx.
void imp_cache_put_locked(ImpCache* c, uintptr_t isa, uintptr_t sel, uintptr_t imp) {
    for (uint64_t i = imp_slot(c, isa, sel);; i = (i + 1) & c->mask) {
        ImpCacheEntry& e = c->entries[i];
        const uintptr_t k = e.isa.load(std::memory_order_relaxed);
        if (k == 0) {
            e.sel.store(sel, std::memory_order_relaxed);
            e.imp.store(imp, std::memory_order_relaxed);
            e.isa.store(isa, std::memory_order_release);
            ++c->count;
            return;
        }
        if (k == isa && e.sel.load(std::memory_order_relaxed) == sel) return;  // raced with another inserter
    }
}

// `epoch` is g_imp_epoch read before the lookup that produced `imp`: a method registered (or classes linked) while
// that lookup ran bumps the epoch, and the possibly stale result is then not cached. `table` is cyp_objc_imp_cache or
// g_super_cache.
void imp_cache_insert_into(std::atomic<ImpCache*>& table, uint64_t min_capacity, uintptr_t isa, uintptr_t sel,
                           uintptr_t imp, uint64_t epoch) {
    if (isa == 0 || sel == 0 || imp == 0) return;
    std::lock_guard lock(g_imp_cache_mtx);
    if (g_imp_epoch.load(std::memory_order_relaxed) != epoch) return;
    ImpCache* c = table.load(std::memory_order_relaxed);
    if (!c || (c->count + 1) * 2 > c->mask + 1) {
        // Grow (or create): keep the load factor <= 1/2, so a probe always meets an empty slot quickly.
        const uint64_t cap = c ? (c->mask + 1) * 2 : min_capacity;
        ImpCache* n = new_imp_cache(cap);
        if (!n) return;
        if (c) {
            for (uint64_t i = 0; i <= c->mask; ++i) {
                const uintptr_t k = c->entries[i].isa.load(std::memory_order_relaxed);
                if (k) {
                    imp_cache_put_locked(n, k, c->entries[i].sel.load(std::memory_order_relaxed),
                                         c->entries[i].imp.load(std::memory_order_relaxed));
                }
            }
            g_imp_cache_retired.push_back(c);
        }
        table.store(n, std::memory_order_release);
        c = n;
    }
    imp_cache_put_locked(c, isa, sel, imp);
}

void imp_cache_insert(uintptr_t isa, uintptr_t sel, uintptr_t imp, uint64_t epoch) {
    imp_cache_insert_into(cyp_objc_imp_cache, kImpCacheMinCapacity, isa, sel, imp, epoch);
}

// The C++ twin of the probe in cyp_objc_msgSend: the cached IMP of (key, sel), 0 on a miss. Lock-free; entries are
// published before their key (release), which is read with acquire.
uintptr_t imp_cache_probe(const ImpCache* c, uintptr_t key, uintptr_t sel) {
    for (uint64_t i = imp_slot(c, key, sel);; i = (i + 1) & c->mask) {
        const ImpCacheEntry& e = c->entries[i];
        const uintptr_t k = e.isa.load(std::memory_order_acquire);
        if (k == 0) return 0;
        if (k == key && e.sel.load(std::memory_order_relaxed) == sel) return e.imp.load(std::memory_order_relaxed);
    }
}

// Method tables or class links changed: every cached lookup may be stale (objc_msgSend and objc_msgSendSuper2 alike).
void imp_cache_invalidate() {
    std::lock_guard lock(g_imp_cache_mtx);
    g_imp_epoch.fetch_add(1, std::memory_order_relaxed);
    ImpCache* c = cyp_objc_imp_cache.exchange(nullptr, std::memory_order_acq_rel);
    if (c) {
        g_imp_cache_retired.push_back(c);
        g_imp_invalidations.fetch_add(1, std::memory_order_relaxed);
    }
    if (ImpCache* s = g_super_cache.exchange(nullptr, std::memory_order_acq_rel)) g_imp_cache_retired.push_back(s);
}

// The IMP that unimplemented selectors resolve to (cyp_objc_unimplemented_sel, cached like any IMP).
IMP unimplemented_imp() { return reinterpret_cast<IMP>(&cyp_objc_unimplemented_sel); }

}  // namespace
