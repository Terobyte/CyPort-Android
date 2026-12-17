// GPU address ranges of every MTLBuffer (and runtime buffers), to explain VK_EXT_device_fault addresses.
std::mutex g_buf_range_mtx;
struct BufRange {
    uint64_t size = 0;
    std::string label;
    const void* mapped = nullptr;  // host mapping (MTLBuffer contents), for the fault-pointer scan
    // The MTLBuffer's Vulkan buffer (live while the range is registered): a Private buffer without a mapping is mapped
    // on demand (VkContext::map_lazily) when a DEVICE_LOST report reads its indices.
    vk::VkAllocatedBuffer* vkb = nullptr;
};
std::map<uint64_t, BufRange> g_buf_ranges;  // base -> range
// Bumped by every change of g_buf_ranges: read_gpu_qword_fast's per-thread range cache is valid while it is unchanged.
std::atomic<uint64_t> g_buf_ranges_gen{1};
// Ring of the most recently destroyed buffers (guarded by g_buf_range_mtx), for use-after-free diagnosis.
struct FreedRange {
    uint64_t base = 0, size = 0;
    std::string label;
    uint64_t released_frame = 0, destroyed_frame = 0;
};
constexpr size_t kFreedRangeHistory = 8192;
std::vector<FreedRange> g_freed_ranges;
size_t g_freed_ranges_next = 0;
void register_buffer_range(uint64_t base, uint64_t size, std::string label, const void* mapped = nullptr,
                           vk::VkAllocatedBuffer* vkb = nullptr) {
    if (!base || !size) return;
    // The translator's pointer guard (air_lower_memory.cpp) treats addresses >= wild_addr_limit_hi() << 32 as wild
    // (reads go to the null buffer).
    const uint64_t kMaxGuardedBda = static_cast<uint64_t>(wild_addr_limit_hi()) << 32;
    if (base + size > kMaxGuardedBda) {
        static std::atomic<uint32_t> s_warn{0};
        if (s_warn.fetch_add(1, std::memory_order_relaxed) < 5) {
            CYP_LOGE("CYP_MTL", "Buffer '%s' at 0x%llx (+%llu) is above the shader pointer guard limit 0x%llx: "
                     "shaders will read zeros from it (raise the limit: set_wild_addr_limit_hi)",
                     label.c_str(), static_cast<unsigned long long>(base), static_cast<unsigned long long>(size),
                     static_cast<unsigned long long>(kMaxGuardedBda));
        }
    }
    std::lock_guard lock(g_buf_range_mtx);
    g_buf_ranges[base] = {size, std::move(label), mapped, vkb};
    g_buf_ranges_gen.fetch_add(1, std::memory_order_release);
}
// Marker cyport_dump_ranges: every 1800th frame write the live buffer ranges (base size label) to
// game/logs/ranges_<frame>.txt, so kgsl page fault addresses in dmesg can be matched to buffers on the Mac.
// cyport_bisect (diagnostic): while the marker exists, 16 windows of 15 s; window w skips every draw / dispatch whose
// shader tag hash has bit w/2 equal to (w even ? 1 : 0). -1 = off. Faults per window (dmesg) name the shader bits.
std::atomic<int> g_bisect_window{-1};
std::atomic<uint64_t> g_draw_fence_count{0};
std::atomic<uint64_t> g_bisect_skipped{0};
// cyport_bisect: the marker starts the windows (create it when the fight starts); 16 windows of 15 s, then off.
void bisect_tick(uint64_t fnum) {
    static int64_t s_t0 = -1;
    static bool s_done = false;
    if (s_done || (fnum % 30) != 0) return;
    timespec mono{}, boot{};
    clock_gettime(CLOCK_MONOTONIC, &mono);
    clock_gettime(CLOCK_BOOTTIME, &boot);
    const int64_t now = static_cast<int64_t>(mono.tv_sec);
    if (s_t0 < 0) {
        struct stat st{};
        if (stat("/sdcard/cyport-android/cyport_bisect", &st) != 0) return;
        s_t0 = now;
    }
    const int w = static_cast<int>((now - s_t0) / 15);
    const int nw = w < 16 ? w : -1;
    if (nw != g_bisect_window.load(std::memory_order_relaxed)) {
        g_bisect_window.store(nw, std::memory_order_relaxed);
        CYP_LOGI("CYP_BISECT", "window %d (bit %d skip=%d) mono %ld.%03ld boot %ld.%03ld frame %llu skipped so far %llu",
                 nw, nw < 0 ? -1 : nw / 2, nw < 0 ? -1 : (nw % 2 == 0 ? 1 : 0), static_cast<long>(mono.tv_sec),
                 mono.tv_nsec / 1000000, static_cast<long>(boot.tv_sec), boot.tv_nsec / 1000000,
                 static_cast<unsigned long long>(fnum),
                 static_cast<unsigned long long>(g_bisect_skipped.load(std::memory_order_relaxed)));
        if (nw < 0) s_done = true;
    }
}

void maybe_dump_buffer_ranges(uint64_t frame) {
    if (frame == 0 || (frame % 1800) != 0) return;
    struct stat st{};
    if (::stat("/sdcard/cyport-android/cyport_dump_ranges", &st) != 0) return;
    std::vector<std::pair<uint64_t, BufRange>> copy;
    {
        std::lock_guard lock(g_buf_range_mtx);
        copy.reserve(g_buf_ranges.size());
        for (const auto& [b, r] : g_buf_ranges) copy.emplace_back(b, BufRange{r.size, r.label, nullptr, nullptr});
    }
    char path[128];
    std::snprintf(path, sizeof(path), "/sdcard/cyport-android/game/logs/ranges_%llu.txt",
                  static_cast<unsigned long long>(frame));
    FILE* f = std::fopen(path, "w");
    if (!f) return;
    for (const auto& [b, r] : copy) {
        std::fprintf(f, "%llx %llx %s\n", static_cast<unsigned long long>(b), static_cast<unsigned long long>(r.size),
                     r.label.c_str());
    }
    std::fclose(f);
    CYP_LOGI("CYP_MTL", "Buffer ranges: %zu written to %s", copy.size(), path);
    // Experiment B: scan every host-mapped buffer for 8-byte-aligned qwords whose high word is 0x51 (the kgsl page
    // fault addresses). A hit means the CPU wrote the wild address into a buffer; no hits means the GPU builds it.
    std::snprintf(path, sizeof(path), "/sdcard/cyport-android/game/logs/ptrscan_%llu.txt",
                  static_cast<unsigned long long>(frame));
    FILE* g = std::fopen(path, "w");
    if (!g) return;
    size_t hits = 0, scanned_bufs = 0;
    uint64_t scanned_bytes = 0;
    {
        std::lock_guard lock(g_buf_range_mtx);
        for (const auto& [b, r] : g_buf_ranges) {
            if (!r.mapped || r.size < 8) continue;
            ++scanned_bufs;
            scanned_bytes += r.size;
            const auto* q = static_cast<const uint64_t*>(r.mapped);
            const size_t n = static_cast<size_t>(r.size / 8);
            for (size_t i = 0; i < n && hits < 400; ++i) {
                if ((q[i] >> 32) != 0x51) continue;
                ++hits;
                std::fprintf(g, "%s base=%llx off=%llx val=%016llx nb:", r.label.c_str(),
                             static_cast<unsigned long long>(b), static_cast<unsigned long long>(i * 8),
                             static_cast<unsigned long long>(q[i]));
                for (size_t j = (i >= 2 ? i - 2 : 0); j < std::min(n, i + 3); ++j)
                    if (j != i) std::fprintf(g, " %016llx", static_cast<unsigned long long>(q[j]));
                std::fprintf(g, "\n");
            }
        }
    }
    std::fprintf(g, "# scanned %zu mapped buffers, %llu bytes, %zu hits\n", scanned_bufs,
                 static_cast<unsigned long long>(scanned_bytes), hits);
    std::fclose(g);
    CYP_LOGI("CYP_MTL", "Pointer scan 0x51: %zu hits in %zu buffers -> %s", hits, scanned_bufs, path);
}
// "args=(x,y,z) in <buffer>": the threadgroup counts at a dispatchIndirect argument address, read through the
// buffer's host mapping (what the GPU reads, once the writing work has finished).
std::string describe_indirect_args(uint64_t addr) {
    std::lock_guard lock(g_buf_range_mtx);
    auto it = g_buf_ranges.upper_bound(addr);
    if (it == g_buf_ranges.begin()) return "args=(buffer gone)";
    --it;
    if (addr + 12 > it->first + it->second.size || !it->second.mapped) return "args=(buffer gone or unmapped)";
    uint32_t a[3];
    std::memcpy(a, static_cast<const uint8_t*>(it->second.mapped) + (addr - it->first), sizeof(a));
    char buf[96];
    std::snprintf(buf, sizeof(buf), "args=(%u,%u,%u)%s", a[0], a[1], a[2],
                  (a[0] > 65535 || a[1] > 65535 || a[2] > 65535) ? " EXCEEDS maxComputeWorkGroupCount" : "");
    return std::string(buf) + " in " + it->second.label + " +0x" + [&] {
        char o[24];
        std::snprintf(o, sizeof(o), "%llx", static_cast<unsigned long long>(addr - it->first));
        return std::string(o);
    }();
}
// Reads a qword at GPU address `addr` through the owning buffer's host mapping (false: unknown/unmapped).
bool read_gpu_qword(uint64_t addr, uint64_t& out, std::string* label = nullptr) {
    std::lock_guard lock(g_buf_range_mtx);
    auto it = g_buf_ranges.upper_bound(addr);
    if (it == g_buf_ranges.begin()) return false;
    --it;
    if (addr + 8 > it->first + it->second.size || !it->second.mapped) return false;
    std::memcpy(&out, static_cast<const uint8_t*>(it->second.mapped) + (addr - it->first), 8);
    if (label) *label = it->second.label;
    return true;
}
// read_gpu_qword for the per-draw pointer resolution (CYP_RESOLVE_PTRS): the last mapped ranges this thread hit are
// reused without the lock while no buffer was registered or destroyed since (g_buf_ranges_gen).
bool read_gpu_qword_fast(uint64_t addr, uint64_t& out) {
    struct Hit {
        uint64_t base = 0, end = 0, gen = 0;
        const uint8_t* mapped = nullptr;
    };
    thread_local Hit hits[4];
    thread_local uint32_t next = 0;
    const uint64_t gen = g_buf_ranges_gen.load(std::memory_order_acquire);
    for (const Hit& h : hits) {
        if (h.gen == gen && addr >= h.base && addr + 8 <= h.end) {
            std::memcpy(&out, h.mapped + (addr - h.base), 8);
            return true;
        }
    }
    std::lock_guard lock(g_buf_range_mtx);
    auto it = g_buf_ranges.upper_bound(addr);
    if (it == g_buf_ranges.begin()) return false;
    --it;
    if (addr + 8 > it->first + it->second.size || !it->second.mapped) return false;
    const auto* m = static_cast<const uint8_t*>(it->second.mapped);
    std::memcpy(&out, m + (addr - it->first), 8);
    hits[next++ & 3u] = {it->first, it->first + it->second.size, g_buf_ranges_gen.load(std::memory_order_relaxed), m};
    return true;
}
std::string describe_gpu_address(uint64_t addr) {
    std::lock_guard lock(g_buf_range_mtx);
    auto it = g_buf_ranges.upper_bound(addr);
    if (it == g_buf_ranges.begin()) return "?";
    --it;
    if (addr >= it->first + it->second.size) return "?";
    char o[48];
    std::snprintf(o, sizeof(o), " +0x%llx", static_cast<unsigned long long>(addr - it->first));
    return it->second.label + o;
}
// Per-draw breadcrumbs (dump_pass_draws): one buffer argument of the unfinished draw, at DEVICE_LOST time. Names the
// live buffer that starts at `base` (size, and whether `addr` lies past its end), else the live buffer holding `addr`,
// and every destroyed buffer that held `addr` (released / destroyed frame: a buffer destroyed while the draw was still
// queued means the GPU read freed memory).
std::string describe_draw_buffer(uint64_t base, uint64_t addr) {
    char o[192];
    std::snprintf(o, sizeof(o), "0x%llx (bound 0x%llx +0x%llx)", static_cast<unsigned long long>(addr),
                  static_cast<unsigned long long>(base), static_cast<unsigned long long>(addr - base));
    std::string s = o;
    std::lock_guard lock(g_buf_range_mtx);
    if (auto it = g_buf_ranges.find(base); it != g_buf_ranges.end()) {
        std::snprintf(o, sizeof(o), " | live %s, size 0x%llx%s", it->second.label.c_str(),
                      static_cast<unsigned long long>(it->second.size),
                      addr - base >= it->second.size ? " -> OFFSET PAST THE END" : "");
        s += o;
    } else {
        auto it2 = g_buf_ranges.upper_bound(addr);
        if (it2 != g_buf_ranges.begin() && addr < std::prev(it2)->first + std::prev(it2)->second.size) {
            --it2;
            std::snprintf(o, sizeof(o), " | bound base is no live buffer start; addr is inside live %s [0x%llx, +0x%llx)",
                          it2->second.label.c_str(), static_cast<unsigned long long>(it2->first),
                          static_cast<unsigned long long>(it2->second.size));
            s += o;
        } else {
            s += " | NOT IN ANY LIVE BUFFER";
        }
    }
    uint32_t freed = 0;
    for (const FreedRange& f : g_freed_ranges) {
        if (f.base == 0 || addr < f.base || addr >= f.base + f.size) continue;
        if (++freed > 3) continue;
        std::snprintf(o, sizeof(o), " | was in FREED %s [0x%llx, +0x%llx): released at frame %llu, destroyed at frame %llu",
                      f.label.c_str(), static_cast<unsigned long long>(f.base), static_cast<unsigned long long>(f.size),
                      static_cast<unsigned long long>(f.released_frame),
                      static_cast<unsigned long long>(f.destroyed_frame));
        s += o;
    }
    if (freed > 3) s += " | (" + std::to_string(freed - 3) + " more freed ranges held it)";
    return s;
}
// Per-draw breadcrumbs: the index range of an indexed draw against its index buffer, and the largest index (+ base
// vertex) when the buffer is host-mapped: a vertex-pulling shader reads vertex buffer + index * stride, so an index
// beyond the vertex data reads past the vertex buffer.
std::string describe_index_range(uint64_t ib_base, uint64_t ib_off, uint64_t count, uint32_t type_bytes,
                                 int64_t base_vertex) {
    char o[224];
    const uint64_t end = ib_off + count * type_bytes;
    std::lock_guard lock(g_buf_range_mtx);
    auto it = g_buf_ranges.find(ib_base);
    if (it == g_buf_ranges.end()) {
        std::snprintf(o, sizeof(o), "0x%llx +0x%llx, %llu x u%u: the index buffer is NOT A LIVE BUFFER any more",
                      static_cast<unsigned long long>(ib_base), static_cast<unsigned long long>(ib_off),
                      static_cast<unsigned long long>(count), type_bytes * 8);
        return o;
    }
    BufRange& r = it->second;
    if (!r.mapped && r.vkb && g_vk) r.mapped = g_vk->map_lazily(*r.vkb);  // Private: map on demand
    std::snprintf(o, sizeof(o), "0x%llx +0x%llx, %llu x u%u in live %s size 0x%llx%s", static_cast<unsigned long long>(ib_base),
                  static_cast<unsigned long long>(ib_off), static_cast<unsigned long long>(count), type_bytes * 8,
                  r.label.c_str(), static_cast<unsigned long long>(r.size), end > r.size ? " -> RANGE PAST THE END" : "");
    std::string s = o;
    if (!r.mapped || end > r.size || (type_bytes != 2 && type_bytes != 4)) {
        if (!r.mapped) s += " | indices not readable (GPU-only buffer)";
        return s;
    }
    uint32_t max_idx = 0;
    const auto* p = static_cast<const uint8_t*>(r.mapped) + ib_off;
    for (uint64_t i = 0; i < count; ++i) {
        uint32_t v = 0;
        if (type_bytes == 2) {
            uint16_t h;
            std::memcpy(&h, p + i * 2, 2);
            v = h;
        } else {
            std::memcpy(&v, p + i * 4, 4);
        }
        if (v != (type_bytes == 2 ? 0xFFFFu : 0xFFFFFFFFu)) max_idx = std::max(max_idx, v);  // restart index
    }
    std::snprintf(o, sizeof(o), " | largest index %u, + base vertex %lld = vertex %lld", max_idx,
                  static_cast<long long>(base_vertex), static_cast<long long>(max_idx) + base_vertex);
    s += o;
    return s;
}
// Returns true when addr is inside a known buffer.
bool describe_fault_address(uint64_t addr) {
    std::lock_guard lock(g_buf_range_mtx);
    auto it = g_buf_ranges.upper_bound(addr);
    if (it == g_buf_ranges.begin()) {
        CYP_LOGE("CYP_MTL", "  addr 0x%llx: below every known buffer", static_cast<unsigned long long>(addr));
        return false;
    }
    --it;
    const uint64_t base = it->first, size = it->second.size;
    if (addr < base + size) {
        CYP_LOGE("CYP_MTL", "  addr 0x%llx: INSIDE %s [0x%llx, +0x%llx) at +0x%llx", static_cast<unsigned long long>(addr),
                 it->second.label.c_str(), static_cast<unsigned long long>(base), static_cast<unsigned long long>(size),
                 static_cast<unsigned long long>(addr - base));
        return true;
    }
    auto next = std::next(it);
    CYP_LOGE("CYP_MTL", "  addr 0x%llx: 0x%llx bytes PAST END of %s [0x%llx, +0x%llx)%s",
             static_cast<unsigned long long>(addr), static_cast<unsigned long long>(addr - (base + size)),
             it->second.label.c_str(), static_cast<unsigned long long>(base), static_cast<unsigned long long>(size),
             next != g_buf_ranges.end() ? "" : " (last buffer)");
    // Use after free? The address may belong to a buffer the runtime already destroyed.
    bool freed_hit = false;
    for (const FreedRange& f : g_freed_ranges) {
        if (f.base == 0 || addr < f.base || addr >= f.base + f.size) continue;
        CYP_LOGE("CYP_MTL", "  addr 0x%llx: inside FREED %s [0x%llx, +0x%llx) at +0x%llx: released at frame %llu, "
                 "destroyed at frame %llu (USE AFTER FREE)", static_cast<unsigned long long>(addr), f.label.c_str(),
                 static_cast<unsigned long long>(f.base), static_cast<unsigned long long>(f.size),
                 static_cast<unsigned long long>(addr - f.base), static_cast<unsigned long long>(f.released_frame),
                 static_cast<unsigned long long>(f.destroyed_frame));
        freed_hit = true;
    }
    if (!freed_hit) {
        CYP_LOGE("CYP_MTL", "  addr 0x%llx: not in any of the last %zu destroyed buffers either (image memory, or a "
                 "pointer computed past a buffer)", static_cast<unsigned long long>(addr), g_freed_ranges.size());
    }
    return false;
}
// A faulting address outside every buffer is usually `pointer + field offset`, where the pointer was read
// from game memory (argument buffers / descriptor tables). Scans every host-mapped MTLBuffer for 64-bit values
// in [addr - 64 KiB, addr] and logs where they live plus the neighbouring qwords, so the bad pointer can be
// traced to the code that wrote it. Runs once, at device loss (~0.5 s for ~500 MiB).
void scan_buffers_for_fault_pointers(std::vector<uint64_t> addrs) {
    std::sort(addrs.begin(), addrs.end());
    addrs.erase(std::unique(addrs.begin(), addrs.end()), addrs.end());
    if (addrs.size() > 8) addrs.resize(8);
    if (addrs.empty()) return;
    constexpr uint64_t kWindow = 0x10000;
    const uint64_t lo_all = addrs.front() > kWindow ? addrs.front() - kWindow : 0, hi_all = addrs.back();
    std::vector<uint64_t> hit_addrs;  // GPU addresses of the hits, for name_draws_holding (after the lock)
    std::unique_lock lock(g_buf_range_mtx);
    uint32_t hits = 0;
    uint64_t scanned = 0;
    for (const auto& [base, r] : g_buf_ranges) {
        if (!r.mapped || r.size < 8) continue;
        const auto* q = static_cast<const uint64_t*>(r.mapped);
        const size_t n = static_cast<size_t>(r.size / 8);
        scanned += r.size;
        for (size_t i = 0; i < n && hits < 16; ++i) {
            const uint64_t v = q[i];
            if (v < lo_all || v > hi_all) continue;
            for (uint64_t a : addrs) {
                if (v <= a && a - v <= kWindow) {
                    auto qw = [&](ptrdiff_t k) -> unsigned long long {
                        const ptrdiff_t j = static_cast<ptrdiff_t>(i) + k;
                        return (j >= 0 && static_cast<size_t>(j) < n) ? q[j] : 0ULL;
                    };
                    CYP_LOGE("CYP_MTL",
                             "  bad pointer 0x%llx (fault 0x%llx = ptr+0x%llx) stored in %s [0x%llx] at +0x%llx; qwords "
                             "[-2..+2]: %llx %llx [%llx] %llx %llx",
                             static_cast<unsigned long long>(v), static_cast<unsigned long long>(a),
                             static_cast<unsigned long long>(a - v), r.label.c_str(), static_cast<unsigned long long>(base),
                             static_cast<unsigned long long>(i * 8), qw(-2), qw(-1), qw(0), qw(1), qw(2));
                    ++hits;
                    if (hit_addrs.size() < 8) hit_addrs.push_back(base + i * 8);
                    break;
                }
            }
        }
    }
    CYP_LOGE("CYP_MTL", "  fault-pointer scan: %u hit(s) in %llu MiB of mapped buffers%s", hits,
             static_cast<unsigned long long>(scanned >> 20),
             hits ? "" : " (the pointer was computed by a shader or lives in GPU-only memory)");
    lock.unlock();  // name_draws_holding takes g_draw_bc_mtx (dump_pass_draws nests g_buf_range_mtx inside it)
    if (!hit_addrs.empty() && g_draw_bc_info && g_draw_bc_record_only) {  // Mali only (no Adreno change)
        CYP_LOGE("CYP_MTL", "  draws given those bad pointers (newest per-draw records whose bound buffers hold them; "
                 "+offset = the argument-buffer field):");
        for (uint64_t h : hit_addrs) name_draws_holding(h);
    }
}

