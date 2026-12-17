// The args ring (StageArgs / setBytes data read by recorded draws and dispatches) is a list of chunks.
// It used to wrap onto itself unconditionally, overwriting argument tables of work still queued on the
// GPU (frames stay in flight for 0.2-10 s here): shaders then read garbage buffer addresses. A chunk the
// cursor leaves is reused only once its RetireTicket is ready; otherwise another chunk is allocated.
//
// Blocks (R3, docs/runtime-audit.md, 2026-11-30): with ~4900 StageArgs tables and set*Bytes copies a frame, one
// g_bindless_mtx round per allocation was the busiest lock of the recording threads. A recording target (a command
// buffer, or a parallel sub-encoder's recording state) now takes a block of kArgsBlockMin .. kArgsBlockMax bytes from
// the cursor under the lock and fills it without one (CypMTLCommandBuffer::args_*). The command buffer holds a
// reference on every chunk its targets took blocks from (ArgsChunk::open) until it has its submission number; a chunk
// with references is neither reused nor freed, and its RetireTicket is only consulted once they are gone, so the
// ticket's submission target covers every command buffer that wrote into it. legacy_record_paths: one allocation per
// lock round as before, without references.
constexpr size_t kArgsMaxChunks = 16;  // 16 x 16 MiB
constexpr size_t kArgsSpareChunks = 2;  // idle chunks kept for the next burst before the surplus is freed
constexpr uint64_t kArgsTrimIdleFrames = 64;  // presents a chunk must have been out of use before it may be freed
constexpr VkDeviceSize kArgsBlockMin = 16ULL * 1024;   // first block of a recording target
constexpr VkDeviceSize kArgsBlockMax = 256ULL * 1024;  // blocks double up to this size
void unregister_buffer_range(uint64_t base, uint64_t released_frame);  // with the resource lifetime code below
struct ArgsChunk {
    vk::VkAllocatedBuffer buf{};
    RetireTicket ticket{};
    bool retired = false;
    uint32_t open = 0;  // command buffers with blocks in this chunk that do not have their submission number yet
    // Self-check (2026-12-05, Adreno 830 DEVICE_LOST hunt): the highest submission number of a command buffer that
    // took a block here, and copies made without a reference since the cursor last came here. Checked at reuse
    // against the GPU's completed submission, independently of the retire ticket (args_ring_check_reuse).
    uint64_t max_seq = 0;
    uint64_t unreferenced = 0;
};
// Args ring self-check counters, for the periodic "Args ring check" line (args_ring_check_stats).
std::atomic<uint64_t> g_args_reuses{0};          // chunk reuses checked
std::atomic<uint64_t> g_args_reuse_races{0};     // reuses while a command buffer that wrote into the chunk was not done
std::atomic<uint64_t> g_args_unref_copies{0};    // copies without a reference (their command buffer is not tracked)
std::atomic<uint64_t> g_args_delay_frames{0};    // cyport_args_ring_delay: extra presents before a chunk is reused
std::vector<ArgsChunk> g_args_chunks CYP_GUARDED_BY(g_bindless_mtx);  // [0] is g_args_ring
size_t g_args_cur CYP_GUARDED_BY(g_bindless_mtx) = 0;

// A chunk the cursor left may be reused (or freed) once no command buffer holds a reference on it and its ticket is
// ready. The reference count is checked first: the ticket fixes its submission target on its first ready check.
bool args_chunk_idle_locked(ArgsChunk& c) CYP_REQUIRES(g_bindless_mtx) {
    if (!(c.retired && c.open == 0 && retire_ticket_ready(c.ticket))) return false;
    // A/B for the Adreno 830 hunt: keep a retired chunk out of use for N more presents (cyport_args_ring_delay).
    const uint64_t delay = g_args_delay_frames.load(std::memory_order_relaxed);
    return delay == 0 || g_present_count.load(std::memory_order_relaxed) >= c.ticket.present + delay;
}

// Caller holds g_bindless_mtx; `c` is about to be written again. Independent of the retire ticket: every command
// buffer that took a block in it must have completed on the GPU. A failure means queued work reads argument tables
// that are being overwritten (garbage buffer addresses in shaders: a GPU fault on some drivers).
void args_ring_check_reuse(ArgsChunk& c, size_t index, bool forced) CYP_REQUIRES(g_bindless_mtx) {
    g_args_reuses.fetch_add(1, std::memory_order_relaxed);
    const uint64_t done = g_completed_seq.load(std::memory_order_acquire);
    if (c.max_seq > done) {
        const uint64_t n = g_args_reuse_races.fetch_add(1, std::memory_order_relaxed) + 1;
        if (n <= 16 || (n & (n - 1)) == 0) {
            CYP_LOGE(kTag, "ARGS RING RACE (x%llu): chunk %zu is reused while command buffer #%llu that wrote into it "
                     "has not completed (GPU completed #%llu, last submitted #%llu, ticket target #%llu, %s)",
                     static_cast<unsigned long long>(n), index, static_cast<unsigned long long>(c.max_seq),
                     static_cast<unsigned long long>(done),
                     static_cast<unsigned long long>(g_last_submitted_seq.load(std::memory_order_relaxed)),
                     static_cast<unsigned long long>(c.ticket.seq_target),
                     forced ? "forced: every chunk was in flight" : "the ticket said ready");
        }
    }
    c.max_seq = 0;
    c.unreferenced = 0;
}

// Caller holds g_bindless_mtx. Moves the cursor to a chunk the GPU no longer reads. False (cursor unchanged) only when
// every other chunk still has blocks of unnumbered command buffers in it and no chunk can be added.
bool args_ring_next_chunk() CYP_REQUIRES(g_bindless_mtx) {
    if (g_args_chunks.empty()) g_args_chunks.push_back({g_args_ring, {}, false, 0});
    g_args_chunks[g_args_cur].ticket = make_retire_ticket();
    g_args_chunks[g_args_cur].retired = true;
    size_t pick = SIZE_MAX;
    bool forced = false;
    for (size_t i = 0; i < g_args_chunks.size(); ++i) {
        if (i != g_args_cur && args_chunk_idle_locked(g_args_chunks[i])) {
            pick = i;
            break;
        }
    }
    if (pick == SIZE_MAX && g_args_chunks.size() < kArgsMaxChunks) {
        ArgsChunk c;
        if (g_vk->create_buffer(kArgsRingBytes,
                                VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT |
                                    VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,
                                VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, c.buf) &&
            c.buf.mapped && c.buf.device_address) {
            register_buffer_range(c.buf.device_address, c.buf.size,
                                  "args-ring chunk " + std::to_string(g_args_chunks.size()));
            g_args_chunks.push_back(c);
            pick = g_args_chunks.size() - 1;
            CYP_LOGI(kTag, "Args ring grew to %zu chunks (%llu MiB): earlier chunks are still in flight on the GPU",
                     g_args_chunks.size(), static_cast<unsigned long long>(g_args_chunks.size() * (kArgsRingBytes >> 20)));
        } else {
            g_vk->destroy_buffer(c.buf);
        }
    }
    if (pick == SIZE_MAX) {
        // Out of chunks: reuse the one retired longest ago (its data may still be read by queued work). Never one
        // with blocks of unnumbered command buffers: those are being filled right now, so overlapping them would
        // corrupt tables that are still being recorded, not only ones queued on the GPU.
        uint64_t oldest = UINT64_MAX;
        for (size_t i = 0; i < g_args_chunks.size(); ++i) {
            if (i != g_args_cur && g_args_chunks[i].open == 0 && g_args_chunks[i].ticket.submits < oldest) {
                oldest = g_args_chunks[i].ticket.submits;
                pick = i;
            }
        }
        if (pick == SIZE_MAX && g_args_chunks[g_args_cur].open == 0) pick = g_args_cur;
        static std::atomic<uint32_t> s_warn{0};
        const uint32_t n = s_warn.fetch_add(1, std::memory_order_relaxed);
        if (n < 8 || (n & (n - 1)) == 0) {
            CYP_LOGW(kTag, "Args ring: all %zu chunks in flight (x%u): %s", g_args_chunks.size(), n + 1,
                     pick != SIZE_MAX ? "IN-FLIGHT DATA MAY BE OVERWRITTEN"
                                      : "every chunk is being recorded into, the allocation FAILS (null arguments)");
        }
        if (pick == SIZE_MAX) {
            g_args_chunks[g_args_cur].retired = false;  // still the cursor's chunk (full)
            return false;
        }
        forced = true;
    }
    args_ring_check_reuse(g_args_chunks[pick], pick, forced);  // a new chunk passes (max_seq 0)
    g_args_chunks[pick].retired = false;
    g_args_cur = pick;
    g_args_ring_cursor = 0;

    // Trim. Chunks are added while the GPU is far behind (loading, pipeline compiles: log 222855 reached 11 chunks,
    // 176 MiB, although a frame fills about a quarter of one) and then stayed for the rest of the run. A chunk whose
    // ticket is ready is read by nothing any more: beyond kArgsSpareChunks of them, one is freed per chunk change.
    // Never chunk 0 (g_args_ring, the bindless set-up refers to it) and never the one just picked.
    // A candidate must also have been idle for kArgsTrimIdleFrames presents: alloc_args_ring copies into its chunk
    // after dropping the lock, and a freed chunk (unlike a reused one) would fault a writer that was still on it
    // (blocks are covered by ArgsChunk::open; the delay is for the legacy path's unreferenced copies).
    const uint64_t presents = g_present_count.load(std::memory_order_relaxed);
    size_t ready = 0, victim = SIZE_MAX;
    for (size_t i = 1; i < g_args_chunks.size(); ++i) {
        if (i != g_args_cur && args_chunk_idle_locked(g_args_chunks[i]) &&
            presents >= g_args_chunks[i].ticket.present + kArgsTrimIdleFrames) {
            ++ready;
            victim = i;
        }
    }
    if (ready > kArgsSpareChunks && victim != SIZE_MAX) {
        unregister_buffer_range(g_args_chunks[victim].buf.device_address, g_present_count.load(std::memory_order_relaxed));
        g_vk->destroy_buffer(g_args_chunks[victim].buf);
        g_args_chunks.erase(g_args_chunks.begin() + static_cast<ptrdiff_t>(victim));
        if (g_args_cur > victim) --g_args_cur;
        static std::atomic<uint32_t> s_trims{0};
        const uint32_t n = s_trims.fetch_add(1, std::memory_order_relaxed) + 1;
        if (n <= 4 || (n & (n - 1)) == 0) {
            CYP_LOGI(kTag, "Args ring trimmed to %zu chunks (%llu MiB): the GPU caught up (x%u)", g_args_chunks.size(),
                     static_cast<unsigned long long>(g_args_chunks.size() * (kArgsRingBytes >> 20)), n);
        }
    }
    return true;
}

// Bytes reserved at the cursor (args_ring_reserve_locked). The chunk's fields are copied out: g_args_chunks may
// reallocate once the lock is dropped.
struct ArgsSpan {
    VkBuffer buffer = VK_NULL_HANDLE;
    uint8_t* host = nullptr;
    uint64_t bda = 0;  // device address of the chunk
    VkDeviceSize off = 0;
};
bool args_ring_reserve_locked(VkDeviceSize bytes, ArgsSpan& out) CYP_REQUIRES(g_bindless_mtx) {
    if (g_args_chunks.empty()) g_args_chunks.push_back({g_args_ring, {}, false, 0});
    if (g_args_ring_cursor + bytes > g_args_chunks[g_args_cur].buf.size && !args_ring_next_chunk()) return false;
    const vk::VkAllocatedBuffer& c = g_args_chunks[g_args_cur].buf;
    out.buffer = c.buffer;
    out.host = static_cast<uint8_t*>(c.mapped);
    out.bda = c.device_address;
    out.off = g_args_ring_cursor;
    g_args_ring_cursor += bytes;
    return true;
}

// A new block for recording target `target` of command buffer `owner` (R3). False: no block (the owner's reference
// list is full, or it was committed meanwhile, or the ring is exhausted): the caller allocates directly.
bool args_take_block(CypMTLCommandBuffer* target, CypMTLCommandBuffer* owner, VkDeviceSize need)
    CYP_EXCLUDES(g_bindless_mtx) {
    hot_add(kHotArgsLocks);
    const VkDeviceSize want = std::max(target->args_next ? target->args_next : kArgsBlockMin, need);
    std::lock_guard lock(g_bindless_mtx);
    // `committed` is set before args_release_refs takes this lock: a reference added after the release would never be
    // dropped (a command buffer still encoding while it is committed breaks Metal's rules; the copy is then unreferenced,
    // as all were before).
    if (owner->committed || owner->args_ref_n >= CypMTLCommandBuffer::kArgsRefs) return false;
    ArgsSpan s;
    if (!args_ring_reserve_locked(want, s)) return false;
    bool listed = false;
    for (uint32_t i = 0; i < owner->args_ref_n; ++i) listed = listed || owner->args_refs[i] == s.buffer;
    if (!listed) {
        owner->args_refs[owner->args_ref_n++] = s.buffer;
        ++g_args_chunks[g_args_cur].open;
    }
    hot_add(kHotArgsBlocks);
    target->args_host = s.host;
    target->args_bda = s.bda;
    target->args_buf = s.buffer;
    target->args_off = s.off;
    target->args_end = s.off + want;
    target->args_next = std::min(want * 2, kArgsBlockMax);
    return true;
}

// Drops the references `cb` holds on args ring chunks (R3): after its submission number was assigned (so every
// chunk's retire ticket, fixed only once no reference is left, waits for this command buffer), or when it dies
// uncommitted. The unused tail of its own block goes back to the ring when nothing was reserved after it.
void args_release_refs(CypMTLCommandBuffer* cb) CYP_EXCLUDES(g_bindless_mtx) {
    // Read without the lock: at commit (or death) nothing records into `cb` or its sub-encoders any more.
    if (!cb || (cb->args_ref_n == 0 && cb->args_buf == VK_NULL_HANDLE)) return;
    hot_add(kHotArgsLocks);
    std::lock_guard lock(g_bindless_mtx);
    for (uint32_t i = 0; i < cb->args_ref_n; ++i) {
        for (ArgsChunk& c : g_args_chunks) {
            if (c.buf.buffer == cb->args_refs[i] && c.open > 0) {
                --c.open;
                c.max_seq = std::max<uint64_t>(c.max_seq, cb->submit_seq);  // 0 when it dies uncommitted
                break;
            }
        }
        cb->args_refs[i] = VK_NULL_HANDLE;
    }
    cb->args_ref_n = 0;
    if (cb->args_buf != VK_NULL_HANDLE && !g_args_chunks.empty() && g_args_chunks[g_args_cur].buf.buffer == cb->args_buf &&
        g_args_ring_cursor == cb->args_end) {
        g_args_ring_cursor = cb->args_off;
    }
    cb->args_host = nullptr;
    cb->args_bda = 0;
    cb->args_buf = VK_NULL_HANDLE;
    cb->args_off = cb->args_end = cb->args_next = 0;
}

// Copies `size` bytes into the args ring; returns their device address (0 = failed). `target` / `owner`: the recording
// target the data is for and its Metal command buffer (nullptr: a direct allocation, as with legacy_record_paths).
uint64_t alloc_args_ring(CypMTLCommandBuffer* target, CypMTLCommandBuffer* owner, const void* data, size_t size,
                         VkBuffer* out_buf = nullptr, VkDeviceSize* out_off = nullptr) {
    if (!data || size == 0 || !ensure_bindless_infra() || !g_args_ring.mapped) return 0;
    VkDeviceSize aligned = (static_cast<VkDeviceSize>(size) + 63ULL) & ~63ULL;
    if (aligned > kArgsRingBytes) return 0;
    ArgsSpan s;
    if (target && owner && !legacy_record_paths() &&
        (target->args_off + aligned <= target->args_end || args_take_block(target, owner, aligned))) {
        // The target's block: only the thread recording into the target touches it.
        s.buffer = target->args_buf;
        s.host = target->args_host;
        s.bda = target->args_bda;
        s.off = target->args_off;
        target->args_off += aligned;
    } else {
        // Only the reservation needs the lock: a chunk is reused only after its retire ticket completes, long
        // after this copy.
        hot_add(kHotArgsLocks);
        std::lock_guard lock(g_bindless_mtx);
        if (!args_ring_reserve_locked(aligned, s)) return 0;
        // A copy for a command buffer that holds no reference on the chunk: if that command buffer is numbered after
        // the chunk's ticket target, the chunk can be reused before it runs. Counted for the self-check line.
        ++g_args_chunks[g_args_cur].unreferenced;
        const uint64_t n = g_args_unref_copies.fetch_add(1, std::memory_order_relaxed) + 1;
        if (owner && !legacy_record_paths() && (n <= 4 || (n & (n - 1)) == 0)) {
            CYP_LOGW(kTag, "Args ring: copy of %zu bytes WITHOUT a chunk reference for a command buffer still being "
                     "recorded (x%llu; committed=%d, references %u of %u)", size, static_cast<unsigned long long>(n),
                     owner->committed ? 1 : 0, owner->args_ref_n, CypMTLCommandBuffer::kArgsRefs);
        }
    }
    std::memcpy(s.host + s.off, data, size);
    if (out_buf) *out_buf = s.buffer;
    if (out_off) *out_off = s.off;
    return s.bda + s.off;
}

// StageArgs tables are read by shaders WITHOUT the null-pointer guard (air_lower_memory.cpp emit_stage_args_load),
// so the push-constant address must never be 0: fall back to the zero-filled null buffer (all bindings
// read as nil / slot 0, the same result the guard produced before).
uint64_t alloc_stage_args(CypMTLCommandBuffer* target, CypMTLCommandBuffer* owner, const StageArgs* args) {
    hot_add(kHotStageArgsUploads);
    uint64_t bda = alloc_args_ring(target, owner, args, sizeof(StageArgs));
    if (bda) return bda;
    static std::atomic<bool> warned{false};
    if (!warned.exchange(true)) {
        CYP_LOGE(kTag, "StageArgs ring allocation failed; binding the null buffer (0x%llx) instead",
                 static_cast<unsigned long long>(g_null_bda));
    }
    return g_null_bda;
}
