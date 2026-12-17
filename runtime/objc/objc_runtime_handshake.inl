// objc_runtime.cpp, part: ARC return-value handshake.
// Included verbatim by objc_runtime.cpp at its original position: one translation unit,
// so everything above the include is visible here.

// --- Return-value handshake (runtime audit O10) ---
// ARC code that keeps a returned object emits `bl <call>; mov x29, x29; bl objc_retainAutoreleasedReturnValue`, and a
// method returning an object at +0 ends with `b objc_autoreleaseReturnValue`. objc4 elides the pair: when the
// instruction at objc_autoreleaseReturnValue's return address (the caller's return point, since the callee
// tail-called it) is that marker, the object is not autoreleased but handed over in TLS at +1, and
// objc_retainAutoreleasedReturnValue takes it instead of retaining. The marker means the very next thing the caller
// does is that call with the same object in x0, so the hand-off cannot leak; still, it is claimed only for the same
// object, and an unclaimed one goes to the pool at the next claim, pool pop, checkpoint or thread exit.
// It is applied only where it is valid and changes nothing but the pool round trip:
//  - the return address must lie in the game image (and is read only then). A game method called from our C++
//    (cyp_objc_msgSend from a framework shim) returns into our code, which never claims.
//  - only for instances of pool-managed classes. For the others autorelease_object is a counted no-op, so the
//    retain in objc_retainAutoreleasedReturnValue left one reference for ever; a hand-off would let the game's
//    release free an object that host code may still hold without a retain (ObjcClass::pool_managed).
// Our own framework methods never call objc_autoreleaseReturnValue (they autorelease in C++), so this only touches
// methods implemented in the game binary.
// Measured in the 2.5 macOS binary (work/cp2077_bin, scan of __text): 66 `mov x29, x29` markers, every one followed by
// `bl objc_retainAutoreleasedReturnValue`; one `b objc_autoreleaseReturnValue` (vm 0x100499f34, a Wwise
// AVAudioEngine sink function returning an AVAudioFormat, 4 of the marker call sites call it). AVAudioFormat is not
// pool-managed, so in this build the hand-off is not expected to fire; the "ObjC paths" log line counts every case.
namespace {
constexpr uint32_t kArcReturnMarker = 0xAA1D03FD;  // mov x29, x29

ObjcObject* autorelease_return_value(ObjcObject* obj, const void* ra) {
    if (!is_valid_heap_objc_ptr(obj)) return obj;
    HostObjHeader* hdr = header_of(obj);
    if (hdr->magic != kHostObjMagic) return obj;  // constant / static object: autorelease_object ignores it too
    ObjcClass* cls = hdr->cls;
    if (!cls || !cls->pool_managed.load(std::memory_order_relaxed) || !autorelease_enabled()) {
        stat_add(kStRvNotManaged);
        return autorelease_object(obj);
    }
    const auto ra_u = reinterpret_cast<uintptr_t>(ra);
    if (game_vm_of(ra) == 0 || (ra_u & 3) != 0) {
        stat_add(kStRvOutside);
        return autorelease_object(obj);
    }
    uint32_t insn = 0;
    std::memcpy(&insn, ra, sizeof(insn));  // __TEXT of the game image is mapped r-x
    if (insn != kArcReturnMarker) {
        stat_add(kStRvNoMarker);
        return autorelease_object(obj);
    }
    PoolTls& t = pool_tls();
    if (t.rv_handoff) t.flush_handoff();
    t.rv_handoff = obj;
    return obj;
}

// objc_retainAutoreleasedReturnValue / objc_claimAutoreleasedReturnValue / objc_unsafeClaimAutoreleasedReturnValue:
// true when `obj` is the object handed over at +1 (that reference is now the caller's). A different pending object
// was not claimed by its caller: it goes to the pool as objc_autoreleaseReturnValue would have put it.
bool take_return_value(ObjcObject* obj) {
    PoolTls& t = pool_tls();
    ObjcObject* h = t.rv_handoff;
    if (!h) return false;
    if (h == obj) {
        t.rv_handoff = nullptr;
        stat_add(kStRvElided);
        return true;
    }
    t.flush_handoff();
    return false;
}
}  // namespace

void log_object_stats(double secs, uint64_t frames) {
    struct Row {
        const char* name;
        int64_t live;
        uint64_t created, ignored;
    };
    static std::unordered_map<const ObjcClass*, std::pair<uint64_t, uint64_t>> s_prev;  // created, ignored
    static uint64_t s_added = 0, s_released = 0, s_no_pool = 0, s_pushes = 0;
    // Per-thread class counters (new paths) summed by stats_index; the shared atomics of the class (legacy paths, or
    // a class without an index) are added below, so a switch of the paths at any time keeps the totals right.
    struct ClassSum {
        int64_t live = 0;
        uint64_t created = 0, ignored = 0;
    };
    const uint32_t n_indices = std::min(g_next_stats_index.load(std::memory_order_relaxed),
                                        kClassStatsChunk * kClassStatsChunks);
    std::vector<ClassSum> sums(n_indices);
    for (const ThreadStats* s = g_stats_all.load(std::memory_order_acquire); s; s = s->next_all) {
        for (uint32_t c = 0; c < kClassStatsChunks && c * kClassStatsChunk < n_indices; ++c) {
            const ClassStatsChunk* chunk = s->chunks[c].load(std::memory_order_acquire);
            if (!chunk) continue;
            for (uint32_t j = 0; j < kClassStatsChunk && c * kClassStatsChunk + j < n_indices; ++j) {
                ClassSum& sum = sums[c * kClassStatsChunk + j];
                sum.live += chunk->c[j].live.load(std::memory_order_relaxed);
                sum.created += chunk->c[j].created.load(std::memory_order_relaxed);
                sum.ignored += chunk->c[j].ignored.load(std::memory_order_relaxed);
            }
        }
    }
    std::vector<Row> rows;
    int64_t total_live = 0;
    {
        std::lock_guard lock(g_objc_mtx);
        for (const auto& [name, cls] : g_classes) {
            const ClassSum per_thread = cls->stats_index < n_indices ? sums[cls->stats_index] : ClassSum{};
            const int64_t live = cls->live.load(std::memory_order_relaxed) + per_thread.live;
            const uint64_t created = cls->created.load(std::memory_order_relaxed) + per_thread.created;
            const uint64_t ignored = cls->autorelease_ignored.load(std::memory_order_relaxed) + per_thread.ignored;
            auto& prev = s_prev[cls];
            Row r{cls->name, live, created - prev.first, ignored - prev.second};
            prev = {created, ignored};
            total_live += live;
            if (live > 0 || r.created || r.ignored) rows.push_back(r);
        }
    }
    const double f = static_cast<double>(frames ? frames : 1);
    std::string by_live, by_ignored;
    char buf[160];
    std::sort(rows.begin(), rows.end(), [](const Row& a, const Row& b) { return a.live > b.live; });
    for (size_t i = 0; i < rows.size() && i < 10; ++i) {
        std::snprintf(buf, sizeof(buf), " %s=%lld(+%.1f/frame)", rows[i].name ? rows[i].name : "?",
                      static_cast<long long>(rows[i].live), static_cast<double>(rows[i].created) / f);
        by_live += buf;
    }
    std::sort(rows.begin(), rows.end(), [](const Row& a, const Row& b) { return a.ignored > b.ignored; });
    for (size_t i = 0; i < rows.size() && i < 6 && rows[i].ignored; ++i) {
        std::snprintf(buf, sizeof(buf), " %s=%.1f/frame", rows[i].name ? rows[i].name : "?",
                      static_cast<double>(rows[i].ignored) / f);
        by_ignored += buf;
    }
    const uint64_t added = g_ar_added.load(std::memory_order_relaxed) + stat_total(kStArAdded);
    const uint64_t released = g_ar_released.load(std::memory_order_relaxed) + stat_total(kStArReleased);
    const uint64_t no_pool = g_ar_no_pool.load(std::memory_order_relaxed) + stat_total(kStArNoPool);
    const uint64_t pushes = g_ar_pushes.load(std::memory_order_relaxed) + stat_total(kStArPushes);
    // Autorelease checkpoint of the frame-generation present thread: hits, objects it released (they are part of
    // "released by pools" too), hits on a thread that had a pool open.
    static uint64_t s_ckpt_hits = 0, s_ckpt_drained = 0;
    const uint64_t ckpt_hits = g_ckpt_hits.load(std::memory_order_relaxed);
    const uint64_t ckpt_drained = g_ckpt_drained.load(std::memory_order_relaxed);
    std::string ckpt;
    if (g_autorelease_checkpoint_ra.load(std::memory_order_relaxed) == 0) {
        ckpt = "not armed";
    } else {
        std::snprintf(buf, sizeof(buf), "%llu hits, %.1f/frame released, %llu hits with a pool open",
                      static_cast<unsigned long long>(ckpt_hits - s_ckpt_hits),
                      static_cast<double>(ckpt_drained - s_ckpt_drained) / f,
                      static_cast<unsigned long long>(g_ckpt_with_pool.load(std::memory_order_relaxed)));
        ckpt = buf;
    }
    CYP_LOGI(kTag, "ObjC objects %.1fs: %lld live | most live (created per frame):%s | autorelease%s: %.1f/frame "
             "added, %.1f/frame released by pools, %.1f pools/frame, %.1f/frame on threads without a pool, %llu "
             "waiting | frame-generation present checkpoint: %s | not pool-managed (autorelease ignored):%s",
             secs, static_cast<long long>(total_live), by_live.c_str(), autorelease_enabled() ? "" : " (OFF)",
             static_cast<double>(added - s_added) / f, static_cast<double>(released - s_released) / f,
             static_cast<double>(pushes - s_pushes) / f, static_cast<double>(no_pool - s_no_pool) / f,
             static_cast<unsigned long long>(added - released), ckpt.c_str(),
             by_ignored.empty() ? " none" : by_ignored.c_str());
    s_added = added;
    s_released = released;
    s_no_pool = no_pool;
    s_pushes = pushes;
    s_ckpt_hits = ckpt_hits;
    s_ckpt_drained = ckpt_drained;

    // Runtime audit O4 / O10 fast paths (counted on the new paths only; the legacy paths have no such counters).
    if (legacy()) {
        CYP_LOGI(kTag, "ObjC paths %.1fs: LEGACY (set_legacy_paths(true): shared_mutex normalize_class, shared "
                 "counters, calloc'ed NSAutoreleasePool objects, isKindOfClass and super sends under the runtime "
                 "mutex, no return-value handshake)", secs);
        return;
    }
    static uint64_t s_st[kStCount] = {};
    uint64_t d[kStCount];
    for (unsigned i = 0; i < kStCount; ++i) {
        const uint64_t now = stat_total(static_cast<StatId>(i));
        d[i] = now - s_st[i];
        s_st[i] = now;
    }
    auto pf = [&](StatId id) { return static_cast<double>(d[id]) / f; };
    CYP_LOGI(kTag, "ObjC paths %.1fs: new | NSAutoreleasePool objects %.1f/frame reused from the thread's free list, "
             "%.1f/frame allocated | super sends %.1f/frame from the cache, %.1f/frame looked up under the mutex | "
             "isKindOfClass %.1f/frame without the mutex | return-value handshake: %.1f/frame elided, pooled "
             "because: %.1f/frame class not pool-managed, %.1f/frame caller outside the game image, %.1f/frame no "
             "mov x29,x29 marker; %llu unclaimed hand-offs",
             secs, pf(kStPoolReused), pf(kStPoolFresh), pf(kStSuperHits), pf(kStSuperMisses), pf(kStKindOf),
             pf(kStRvElided), pf(kStRvNotManaged), pf(kStRvOutside), pf(kStRvNoMarker),
             static_cast<unsigned long long>(d[kStRvStale]));
}

// Slow path of cyp_objc_msgSend (cache miss, or a receiver the assembly probe does not handle).
extern "C" IMP cyp_objc_lookup_imp(ObjcObject* self, SEL op) {
    if (!is_valid_heap_objc_ptr(self) || !op) return unimplemented_imp();
    g_imp_slow_lookups.fetch_add(1, std::memory_order_relaxed);
    const uint64_t epoch = g_imp_epoch.load(std::memory_order_acquire);
    ObjcClass* cls = nullptr;
    if (!legacy()) {
        // A raw guest class object as receiver: class method of its host class.
        if (ObjcClass* host = raw_map_find(self)) cls = host->isa;
    } else {
        std::shared_lock lock(g_raw_mtx);
        if (auto it = g_raw_class_map.find(self); it != g_raw_class_map.end()) {
            cls = it->second->isa;  // a raw guest class object as receiver: class method of its host class
        }
    }
    // The cache is keyed by the receiver's isa, so a result is cacheable only when it follows from the isa alone. A
    // raw guest class receiver qualifies when its raw metaclass maps to the same host metaclass.
    const ObjcClass* isa_cls = self->isa ? normalize_class(self->isa) : nullptr;
    const bool cacheable = self->isa != nullptr && (!cls || cls == isa_cls);
    if (!cls) cls = const_cast<ObjcClass*>(isa_cls);
    IMP found = unimplemented_imp();
    {
        std::lock_guard lock(g_objc_mtx);
        int depth = 0;
        for (ObjcClass* cur = cls; cur != nullptr && depth < 64; cur = normalize_class(cur->superclass), ++depth) {
            if (auto it = cur->methods.find(std::string_view(op)); it != cur->methods.end()) {
                found = it->second;
                break;
            }
        }
    }
    if (cacheable) {
        imp_cache_insert(reinterpret_cast<uintptr_t>(self->isa), reinterpret_cast<uintptr_t>(op),
                         reinterpret_cast<uintptr_t>(found), epoch);
    }
    return found;
}
