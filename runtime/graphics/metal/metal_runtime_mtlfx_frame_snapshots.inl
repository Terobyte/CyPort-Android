namespace fg_snap {

// Images replaced by larger ones go to the deferred release four frames later (caller holds g_mtx).
void bury_locked(vk::VkAllocatedImage& img, VkImageView& view) {
    if (img.image != VK_NULL_HANDLE) g_retired.push_back({img, view, g_epoch.load(std::memory_order_relaxed)});
    img = {};
    view = VK_NULL_HANDLE;
}

void sweep_locked() {
    const uint64_t e = g_epoch.load(std::memory_order_relaxed);
    for (size_t i = 0; i < g_retired.size();) {
        if (g_retired[i].epoch + 4 <= e) {
            fgen::release_image(g_retired[i].img, g_retired[i].view);
            g_retired[i] = g_retired.back();
            g_retired.pop_back();
        } else {
            ++i;
        }
    }
}

// The ring slot's images, at least w x h (grow only: dynamic resolution changes the content, not the textures).
bool ensure_slot_locked(Slot& s, uint32_t w, uint32_t h) {
    if (s.depth.image != VK_NULL_HANDLE && s.mv.image != VK_NULL_HANDLE && s.w >= w && s.h >= h) return true;
    const uint32_t nw = std::max(w, s.w), nh = std::max(h, s.h);
    bury_locked(s.depth, s.depth_view);
    bury_locked(s.mv, s.mv_view);
    s.w = s.h = 0;
    s.seq = 0;
    const VkImageUsageFlags u = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    if (!fgen::make_image(nw, nh, VK_FORMAT_R32_SFLOAT, u, s.depth, &s.depth_view, "depth snapshot")) return false;
    if (!fgen::make_image(nw, nh, VK_FORMAT_R32_UINT, u, s.mv, &s.mv_view, "motion snapshot")) {
        bury_locked(s.depth, s.depth_view);
        return false;
    }
    s.w = nw;
    s.h = nh;
    CYP_LOGI(kTag, "Game frame generation: depth / motion snapshot images %ux%u (ring of %d)", nw, nh, kRing);
    return true;
}

// Copies `depth` (and `motion`) into the next ring slot, in `cb` (caller holds g_mtx and no RecGuard).
// mx / my: motion value -> content UV.
bool record_locked(CypMTLCommandBuffer* cb, CypMTLTexture* depth, CypMTLTexture* motion, uint32_t cw, uint32_t ch,
                   float mx, float my, bool reversed, const void* owner, uint64_t index) {
    static std::atomic<uint32_t> s_err{0};
    auto fail = [&](const char* why) {
        game_fg::g_snap_failed.fetch_add(1, std::memory_order_relaxed);
        if (s_err.fetch_add(1, std::memory_order_relaxed) < 8) {
            CYP_LOGW(kTag, "Game frame generation: no depth / motion snapshot (%s): the live textures are read", why);
        }
        return false;
    };
    if (!cb || cb->cmd == VK_NULL_HANDLE) return fail("no command buffer");
    if (!depth || depth->array_view == VK_NULL_HANDLE || depth->width == 0 || depth->height == 0) {
        return fail("the depth texture has no sampling view");
    }
    const bool has_mv = motion && motion != depth && motion->array_view != VK_NULL_HANDLE && motion->width > 0 &&
                        motion->height > 0;
    if (!fgen::ensure()) return fail("pipelines unavailable");
    sweep_locked();
    const uint32_t dw = static_cast<uint32_t>(depth->width), dh = static_cast<uint32_t>(depth->height);
    cw = std::clamp<uint32_t>(cw, 1, dw);
    ch = std::clamp<uint32_t>(ch, 1, dh);
    Slot& s = g_ring[(g_seq + 1) % kRing];
    if (!ensure_slot_locked(s, cw, ch)) return fail("snapshot images unavailable");

    fgen::Push pc;
    pc.p[0] = static_cast<float>(cw);
    pc.p[1] = static_cast<float>(ch);
    pc.p[2] = has_mv ? static_cast<float>(motion->width) / static_cast<float>(dw) : 1.0f;
    pc.p[3] = has_mv ? static_cast<float>(motion->height) / static_cast<float>(dh) : 1.0f;
    pc.p[4] = mx;
    pc.p[5] = my;
    pc.p[6] = has_mv ? 1.0f : 0.0f;
    CypMTLTexture* mtex = has_mv ? motion : depth;
    const uint32_t bind[4] = {0, 1, 4, 5};
    const VkDescriptorImageInfo ii[4] = {
        {g_fi_nearest, depth->array_view, tex_home_layout(depth)},
        {g_fi_nearest, mtex->array_view, tex_home_layout(mtex)},
        {VK_NULL_HANDLE, s.depth_view, VK_IMAGE_LAYOUT_GENERAL},
        {VK_NULL_HANDLE, s.mv_view, VK_IMAGE_LAYOUT_GENERAL},
    };
    const VkDescriptorSet set = fgen::write_set(fgen::kSnap, bind, ii, 4);
    {
        RecGuard rg(cb);
        flush_compute_writes_locked(cb);
        VkCommandBuffer cmd = cb->cmd;
        interp_to_home(cmd, depth);
        if (has_mv) interp_to_home(cmd, motion);
        // The slot's old contents go (the interpolator three frames ago read them last); the frame's depth / motion
        // writes before the reads.
        VkImageMemoryBarrier ib[2]{};
        vk::VkAllocatedImage* imgs[2] = {&s.depth, &s.mv};
        for (int i = 0; i < 2; ++i) {
            ib[i].sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
            ib[i].srcAccessMask = VK_ACCESS_SHADER_READ_BIT;
            ib[i].dstAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
            ib[i].oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            ib[i].newLayout = VK_IMAGE_LAYOUT_GENERAL;
            ib[i].srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            ib[i].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            ib[i].image = imgs[i]->image;
            ib[i].subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            imgs[i]->current_layout = VK_IMAGE_LAYOUT_GENERAL;
        }
        VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        mb.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT |
                           VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
        mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        vkCmdPipelineBarrier(cmd,
                             VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT |
                                 VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
                                 VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
                                 VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                             VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &mb, 0, nullptr, 2, ib);
        fgen::dispatch(cmd, fgen::kSnap, set, pc, cw, ch);
        cb->compute_desc_bound = false;
        cb->compute_finish_pending = true;
    }
    s.cw = cw;
    s.ch = ch;
    s.has_mv = has_mv;
    s.reversed = reversed;
    s.seq = ++g_seq;
    s.epoch = g_epoch.load(std::memory_order_relaxed);
    s.taken_ns = mono_now_ns();
    s.owner = owner;
    s.index = index;
    game_fg::g_snap_taken.fetch_add(1, std::memory_order_relaxed);
    if (has_mv) game_fg::g_snap_taken_mv.fetch_add(1, std::memory_order_relaxed);
    return true;
}

void from_scaler(const CypMTLFXScaler* s, CypMTLCommandBuffer* cb) {
    if (!s || !s->temporal || !s->depth || !active()) return;
    const uint32_t dw = static_cast<uint32_t>(s->depth->width), dh = static_cast<uint32_t>(s->depth->height);
    const uint32_t cw = static_cast<uint32_t>(s->content_w ? s->content_w : (s->desc.in_w ? s->desc.in_w : dw));
    const uint32_t ch = static_cast<uint32_t>(s->content_h ? s->content_h : (s->desc.in_h ? s->desc.in_h : dh));
    // The upscaler's convention (mtlfx_upscale.comp): previous position = (pixel + motion * motionVectorScale) /
    // content size, so motion * scale / content is the offset in content UV.
    const float mx = cw ? s->mv_scale_x / static_cast<float>(cw) : 0.0f;
    const float my = ch ? s->mv_scale_y / static_cast<float>(ch) : 0.0f;
    std::lock_guard lk(g_mtx);
    // s->encodes: the number this encode gets (counted after the snapshot, metal_runtime_mtlfx.inl encode).
    if (record_locked(cb, s->depth, s->motion, cw, ch, mx, my, s->depth_reversed, s, s->encodes)) {
        g_scaler_ns = mono_now_ns();
    }
}

// When MetalFX Upscaler is off (FSR 2.1 / XeSS / TAA / no upscaler), snapshots this frame's depth and the RG16Float
// motion-vector texture captured from the velocity render pass (0x15eab19c) right at the start of interpolate_encode.
void from_interpolator(const CypMTLFXFrameInterpolator* f, CypMTLCommandBuffer* cb, uint64_t n) {
    if (!f || !f->depth || (f->desc.scaler && f->desc.scaler->temporal)) return;
    CypMTLTexture* depth = f->depth;
    const uint32_t dw = static_cast<uint32_t>(depth->width), dh = static_cast<uint32_t>(depth->height);
    if (dw == 0 || dh == 0) return;
    std::lock_guard lk(g_mtx);
    CypMTLTexture* motion =
        (f->motion && f->motion != depth && f->motion->array_view != VK_NULL_HANDLE) ? f->motion : nullptr;
    if (!motion && g_vel_motion && g_vel_motion != depth && g_vel_motion->array_view != VK_NULL_HANDLE &&
        g_vel_motion->width == depth->width && g_vel_motion->height == depth->height) {
        motion = g_vel_motion;
    }
    uint32_t cw = g_vel_cw.load(std::memory_order_relaxed);
    uint32_t ch = g_vel_ch.load(std::memory_order_relaxed);
    if (cw == 0 || cw > dw || ch == 0 || ch > dh) {
        cw = static_cast<uint32_t>(f->desc.in_w && f->desc.in_w <= dw ? f->desc.in_w : dw);
        ch = static_cast<uint32_t>(f->desc.in_h && f->desc.in_h <= dh ? f->desc.in_h : dh);
    }
    // The RG16Float velocity texture 0x15eab19c stores motion in content UV units (ApplyMetalFXTemporalScaler sets
    // mv_scale = (cw, ch), ApplyMetalFXFrameInterpolation sets mv_scale = (dw, dh), so mx = my = 1.0f).
    const float mx = (f->mv_scale_x < 0.0f) ? -1.0f : 1.0f;
    const float my = (f->mv_scale_y < 0.0f) ? -1.0f : 1.0f;
    record_locked(cb, depth, motion, cw, ch, mx, my, f->depth_reversed, f, n);
}

// A render pass writes `color` (render thread, no RecGuard held).
void tag_color(CypMTLCommandBuffer* cb, VkImage color) {
    const int64_t now = mono_now_ns();
    const uint64_t epoch = g_epoch.load(std::memory_order_relaxed);
    std::lock_guard lk(g_mtx);
    Tag* t = nullptr;
    for (Tag& x : g_tags) {
        if (x.color == color) t = &x;
    }
    if (!t) {
        t = &g_tags[0];
        for (Tag& x : g_tags) {
            if (x.color == VK_NULL_HANDLE || x.epoch < t->epoch) t = &x;
        }
        *t = Tag{};
        t->color = color;
    }
    if (g_scaler_ns != 0 && now - g_scaler_ns < 250'000'000) {
        // The upscaler gave this frame's snapshot: the colour belongs to it.
        t->seq = g_seq;
        t->epoch = epoch;
        return;
    }
    // No upscaler: a snapshot of the interpolator's depth, once per frame and colour.
    if (t->seq != 0 && t->epoch == epoch) return;
    if (!g_fi_depth) return;
    if (record_locked(cb, g_fi_depth, nullptr, static_cast<uint32_t>(g_fi_depth->width),
                      static_cast<uint32_t>(g_fi_depth->height), 0.0f, 0.0f, g_fi_reversed, nullptr, 0)) {
        t->seq = g_seq;
        t->epoch = epoch;
    }
}

// The interpolator's encode (present thread), before anything else of the frame generation.
void register_interp(const CypMTLFXFrameInterpolator* f) {
    g_watch[0].store(f->color ? reinterpret_cast<uint64_t>(f->color->vk_img.image) : 0, std::memory_order_relaxed);
    g_watch[1].store(f->prev_color ? reinterpret_cast<uint64_t>(f->prev_color->vk_img.image) : 0,
                     std::memory_order_relaxed);
    g_on.store(true, std::memory_order_relaxed);
    g_epoch.fetch_add(1, std::memory_order_relaxed);
    std::lock_guard lk(g_mtx);
    hold(g_fi_depth, f->depth && f->depth->array_view != VK_NULL_HANDLE ? f->depth : nullptr);
    g_fi_reversed = f->depth_reversed;
}

struct View {
    VkImageView depth = VK_NULL_HANDLE, mv = VK_NULL_HANDLE;
    uint32_t w = 0, h = 0, cw = 0, ch = 0;
    bool has_mv = false, reversed = true;
    bool tagged = false;  // the snapshot of the interpolator's own frame (else the newest one)
    uint64_t index = 0;   // its scaler encode
};

void fill(const Slot& s, View& v) {
    v.depth = s.depth_view;
    v.mv = s.mv_view;
    v.w = s.w;
    v.h = s.h;
    v.cw = s.cw;
    v.ch = s.ch;
    v.has_mv = s.has_mv;
    v.reversed = s.reversed;
    v.index = s.index;
}

// The snapshot for interpolator encode `n` of `f` with colour `color` (present thread); False when there is none from
// the last 250 ms.
bool lookup(const CypMTLFXFrameInterpolator* f, uint64_t n, VkImage color, View& v) {
    const int64_t now = mono_now_ns();
    std::lock_guard lk(g_mtx);
    auto fresh = [now](const Slot& s) { return s.seq != 0 && now - s.taken_ns <= 250'000'000; };
    const Slot* found = nullptr;
    bool own = false;
    const CypMTLFXScaler* sc = f->desc.scaler;
    const void* want_owner = (sc && sc->temporal) ? static_cast<const void*>(sc) : static_cast<const void*>(f);
    // Disassembly of 0x10439dac0..0x103a96fec proves MTLFXTemporalScaler::encodeToCommandBuffer: (or from_interpolator
    // when scaler is none, e.g. FSR 2.1 / XeSS) always runs earlier in the same frame on the same render thread before
    // lookup. Therefore the current frame's snapshot is always the newest unconsumed snapshot from `want_owner`.
    for (const Slot& s : g_ring) {
        if (!fresh(s) || s.owner != want_owner) continue;
        if (s.seq > g_consumed_seq && (!found || s.seq > found->seq)) found = &s;
    }
    if (found) {
        g_consumed_seq = found->seq;
        own = true;
        game_fg::g_pair_offset.store(static_cast<int>(static_cast<int64_t>(found->index) - static_cast<int64_t>(n)),
                                     std::memory_order_relaxed);
    } else {
        for (const Tag& t : g_tags) {
            if (t.color != color || t.seq == 0) continue;
            const Slot& s = g_ring[t.seq % kRing];
            if (s.seq == t.seq && fresh(s)) {
                found = &s;
                own = true;
            }
            break;
        }
    }
    if (!found && g_seq != 0 && g_ring[g_seq % kRing].seq == g_seq) found = &g_ring[g_seq % kRing];
    if (!found || !fresh(*found)) return false;
    fill(*found, v);
    v.tagged = own;
    (own ? game_fg::g_snap_hit : game_fg::g_snap_miss).fetch_add(1, std::memory_order_relaxed);
    return true;
}

}  // namespace fg_snap

// Where the reprojection reads depth: a snapshot (R32F, GENERAL) or the game's live texture.
struct DepthSrc {
    VkImageView view = VK_NULL_HANDLE;
    VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED;
    CypMTLTexture* live = nullptr;  // the game's texture (brought to its home layout first); null for a snapshot
    float uv_scale[2] = {1.0f, 1.0f};  // content region / texture size (the content sits top-left)
};

DepthSrc depth_source(const CypMTLFXFrameInterpolator* f, const fg_snap::View* sv) {
    DepthSrc d;
    if (sv && sv->depth != VK_NULL_HANDLE && sv->w && sv->h) {
        d.view = sv->depth;
        d.layout = VK_IMAGE_LAYOUT_GENERAL;
        d.uv_scale[0] = static_cast<float>(sv->cw) / static_cast<float>(sv->w);
        d.uv_scale[1] = static_cast<float>(sv->ch) / static_cast<float>(sv->h);
        return d;
    }
    CypMTLTexture* t = f->depth;
    if (!t || t->array_view == VK_NULL_HANDLE) return d;
    d.view = t->array_view;
    d.layout = tex_home_layout(t);
    d.live = t;
    // With the MetalFX upscaler the depth is its render-size input: dynamic resolution renders into its top-left.
    const CypMTLFXScaler* s = f->desc.scaler;
    if (s && s->depth == t && t->width && t->height) {
        const uint64_t cw = s->content_w ? s->content_w : (s->desc.in_w ? s->desc.in_w : t->width);
        const uint64_t ch = s->content_h ? s->content_h : (s->desc.in_h ? s->desc.in_h : t->height);
        d.uv_scale[0] = std::clamp(static_cast<float>(cw) / static_cast<float>(t->width), 0.01f, 1.0f);
        d.uv_scale[1] = std::clamp(static_cast<float>(ch) / static_cast<float>(t->height), 0.01f, 1.0f);
    }
    return d;
}

// --- The previous frame's colour of interpolation (0.1.205) ----------------------------------------------------------
// The game hands the interpolator its previous HUD-free colour texture, one of two it alternates between - the one the
// NEXT frame renders into. On a Mac the game's event waits keep that write behind the interpolator; the runtime runs
// command buffers in commit order and does not hold them back for those waits (EVENT ORDER lines), and the render
// thread is a frame ahead (log 213434), so the texture can already hold the next frame when the interpolator reads it.
// So every encode copies its current colour into one of two images of ours, and the next encode of the same
// interpolator reads that copy as its previous frame. Present thread only.
namespace fg_hist {
vk::VkAllocatedImage g_img[2]{};
VkImageView g_view[2]{VK_NULL_HANDLE, VK_NULL_HANDLE};
uint32_t g_w = 0, g_h = 0;
VkFormat g_fmt = VK_FORMAT_UNDEFINED;
uint64_t g_interp = 0;                              // interpolator id of the copies
uint64_t g_encode[2] = {~0ULL, ~0ULL};              // which of its encodes each copy holds

uint32_t width(const CypMTLTexture* t) { return std::max(1u, t->vk_img.width >> t->view_base_mip); }
uint32_t height(const CypMTLTexture* t) { return std::max(1u, t->vk_img.height >> t->view_base_mip); }

// Copies encode n's colour (recorded into cb after the generator; no RecGuard held).
void remember(const CypMTLFXFrameInterpolator* f, CypMTLCommandBuffer* cb, uint64_t n) {
    CypMTLTexture* cur = f->color;
    if (!cur || cur->vk_img.image == VK_NULL_HANDLE || cur->tbuf_vk != VK_NULL_HANDLE) return;
    const uint32_t w = width(cur), h = height(cur);
    const VkFormat fmt = cur->vk_img.format;
    if (g_img[0].image == VK_NULL_HANDLE || g_w != w || g_h != h || g_fmt != fmt) {
        std::lock_guard lk(fg_snap::g_mtx);  // the retired-image list
        for (int i = 0; i < 2; ++i) fg_snap::bury_locked(g_img[i], g_view[i]);
        g_w = g_h = 0;
        g_encode[0] = g_encode[1] = ~0ULL;
        const VkImageUsageFlags u = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        for (int i = 0; i < 2; ++i) {
            if (!fgen::make_image(w, h, fmt, u, g_img[i], &g_view[i], "previous colour")) {
                for (int j = 0; j < 2; ++j) fg_snap::bury_locked(g_img[j], g_view[j]);
                return;
            }
        }
        g_w = w;
        g_h = h;
        g_fmt = fmt;
    }
    const uint32_t i = static_cast<uint32_t>(n & 1);
    RecGuard rg(cb);
    flush_compute_writes_locked(cb);
    VkCommandBuffer cmd = cb->cmd;
    interp_to_home(cmd, cur);
    const VkImageLayout home = layout_now(cur->vk_img);
    cmd_transition_image(cmd, cur->vk_img.image, VK_IMAGE_ASPECT_COLOR_BIT, cur->vk_img.mip_levels,
                         cur->vk_img.array_layers, home, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    // The copy two encodes ago was last read by a generator pass; its contents go.
    VkImageMemoryBarrier ib{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    ib.srcAccessMask = VK_ACCESS_SHADER_READ_BIT;
    ib.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    ib.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    ib.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    ib.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    ib.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    ib.image = g_img[i].image;
    ib.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0,
                         nullptr, 1, &ib);
    VkImageCopy ic{};
    ic.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, cur->view_base_mip, cur->view_base_layer, 1};
    ic.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    ic.extent = {w, h, 1};
    vkCmdCopyImage(cmd, cur->vk_img.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, g_img[i].image,
                   VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &ic);
    ib.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    ib.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    ib.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    ib.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr, 0,
                         nullptr, 1, &ib);
    cmd_transition_image(cmd, cur->vk_img.image, VK_IMAGE_ASPECT_COLOR_BIT, cur->vk_img.mip_levels,
                         cur->vk_img.array_layers, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, home);
    g_img[i].current_layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    g_encode[i] = n;
    g_interp = f->id;
}
}  // namespace fg_hist

// The previous colour an interpolating generator reads.
struct PrevSrc {
    VkImageView view = VK_NULL_HANDLE;  // null: none
    VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED;
    VkImage image = VK_NULL_HANDLE;
    CypMTLTexture* tex = nullptr;  // the game's texture (brought to its home layout first); null for our copy
    bool own = false;
};

// Our copy of encode n - 1's colour when there is one of the same size and format, else the game's texture.
PrevSrc prev_source(const CypMTLFXFrameInterpolator* f, uint64_t n, bool reset) {
    PrevSrc p;
    const CypMTLTexture* cur = f->color;
    const uint32_t i = static_cast<uint32_t>((n - 1) & 1);
    if (!reset && n > 0 && cur && fg_hist::g_interp == f->id && fg_hist::g_encode[i] == n - 1 &&
        fg_hist::g_w == fg_hist::width(cur) && fg_hist::g_h == fg_hist::height(cur) &&
        fg_hist::g_fmt == cur->vk_img.format && fg_hist::g_view[i] != VK_NULL_HANDLE) {
        p.view = fg_hist::g_view[i];
        p.layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        p.image = fg_hist::g_img[i].image;
        p.own = true;
        return p;
    }
    CypMTLTexture* t = f->prev_color;
    if (!t || t->array_view == VK_NULL_HANDLE || t == cur) return p;
    p.view = t->array_view;
    p.layout = tex_home_layout(t);
    p.image = t->vk_img.image;
    p.tex = t;
    return p;
}

// --- Generator 2: the game's motion vectors (shaders/mtlfx_fg_scatter.comp + mtlfx_fg_gather.comp) -------------------
// The motion field of the generated frame (one R32_UINT image, content size; present thread only). Two until 0.1.235:
// the second held the y words of the extrapolation mode's two-run scatter.
vk::VkAllocatedImage g_mv_field{};
VkImageView g_mv_field_view = VK_NULL_HANDLE;
uint32_t g_mv_field_w = 0, g_mv_field_h = 0;

// t: target = x + t * mv (game_fg::interpolation_back: how far back towards the previous frame, 0.5 = halfway).
// pv: the previous colour (none: the current frame's colour only). Returns nullptr when recorded, else why not
// (nothing recorded).
const char* interpolate_vectors(CypMTLFXFrameInterpolator* f, CypMTLCommandBuffer* cb, const fg_snap::View& sv, double t,
                                const PrevSrc& pv) {
    CypMTLTexture* cur = f->color;
    CypMTLTexture* out = f->output;
    const bool interp = pv.view != VK_NULL_HANDLE;
    if (!sv.has_mv || sv.mv == VK_NULL_HANDLE) return "no motion vectors in the snapshot";
    if (cur->array_view == VK_NULL_HANDLE) return "color texture has no sampling view";
    if (!out->storage || out->storage_view == VK_NULL_HANDLE) return "output is not a storage texture";
    if (interp && out->vk_img.image == pv.image) return "output is also an input";
    if (!fgen::ensure()) return "pipelines unavailable";
    if (g_mv_field.image == VK_NULL_HANDLE || g_mv_field_w < sv.cw || g_mv_field_h < sv.ch) {
        const uint32_t nw = std::max(sv.cw, g_mv_field_w), nh = std::max(sv.ch, g_mv_field_h);
        std::lock_guard lk(fg_snap::g_mtx);  // the retired-image list
        fg_snap::bury_locked(g_mv_field, g_mv_field_view);
        g_mv_field_w = g_mv_field_h = 0;
        const VkImageUsageFlags u = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        if (!fgen::make_image(nw, nh, VK_FORMAT_R32_UINT, u, g_mv_field, &g_mv_field_view, "motion field")) {
            fg_snap::bury_locked(g_mv_field, g_mv_field_view);
            return "motion field image unavailable";
        }
        g_mv_field_w = nw;
        g_mv_field_h = nh;
    }
    const uint32_t ow = std::max(1u, out->vk_img.width >> out->view_base_mip);
    const uint32_t oh = std::max(1u, out->vk_img.height >> out->view_base_mip);

    fgen::Push sp;
    sp.p[0] = static_cast<float>(sv.cw);
    sp.p[1] = static_cast<float>(sv.ch);
    sp.p[2] = static_cast<float>(t);
    sp.p[3] = sv.reversed ? 1.0f : 0.0f;
    fgen::Push gp;
    gp.p[0] = static_cast<float>(ow);
    gp.p[1] = static_cast<float>(oh);
    gp.p[2] = static_cast<float>(sv.cw);
    gp.p[3] = static_cast<float>(sv.ch);
    gp.p[4] = static_cast<float>(t);
    gp.p[5] = interp ? 1.0f : 0.0f;
    // Sampling an sRGB view decodes to linear: the store through the UNORM storage view encodes again.
    gp.p[6] = srgb_to_unorm(cur->vk_img.format) != cur->vk_img.format ? 1.0f : 0.0f;
    gp.p[7] = sv.reversed ? 1.0f : 0.0f;
    const uint32_t sbind[3] = {0, 1, 4};
    const VkDescriptorImageInfo sii[3] = {
        {g_fi_nearest, sv.depth, VK_IMAGE_LAYOUT_GENERAL},
        {g_fi_nearest, sv.mv, VK_IMAGE_LAYOUT_GENERAL},
        {VK_NULL_HANDLE, g_mv_field_view, VK_IMAGE_LAYOUT_GENERAL},
    };
    const uint32_t gbind[6] = {0, 1, 2, 3, 4, 6};
    const VkDescriptorImageInfo gii[6] = {
        {g_fi_nearest, sv.depth, VK_IMAGE_LAYOUT_GENERAL},
        {g_fi_nearest, sv.mv, VK_IMAGE_LAYOUT_GENERAL},
        {g_fi_linear, cur->array_view, tex_home_layout(cur)},
        interp ? VkDescriptorImageInfo{g_fi_linear, pv.view, pv.layout}
               : VkDescriptorImageInfo{g_fi_linear, cur->array_view, tex_home_layout(cur)},
        {VK_NULL_HANDLE, g_mv_field_view, VK_IMAGE_LAYOUT_GENERAL},
        {VK_NULL_HANDLE, out->storage_view, VK_IMAGE_LAYOUT_GENERAL},
    };
    const VkDescriptorSet sset = fgen::write_set(fgen::kScatter, sbind, sii, 3);
    const VkDescriptorSet gset = fgen::write_set(fgen::kGather, gbind, gii, 6);

    RecGuard rg(cb);
    flush_compute_writes_locked(cb);
    VkCommandBuffer cmd = cb->cmd;
    interp_to_home(cmd, cur);
    if (interp && pv.tex) interp_to_home(cmd, pv.tex);
    interp_to_home(cmd, out);
    // The field: what the previous frame's gather read goes; cleared to 0 (= nothing landed).
    VkImageMemoryBarrier fb{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    fb.srcAccessMask = VK_ACCESS_SHADER_READ_BIT;
    fb.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    fb.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    fb.newLayout = VK_IMAGE_LAYOUT_GENERAL;
    fb.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    fb.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    fb.image = g_mv_field.image;
    fb.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    g_mv_field.current_layout = VK_IMAGE_LAYOUT_GENERAL;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0,
                         nullptr, 1, &fb);
    const VkClearColorValue zero{};
    const VkImageSubresourceRange rng{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdClearColorImage(cmd, g_mv_field.image, VK_IMAGE_LAYOUT_GENERAL, &zero, 1, &rng);
    // The clears and the frame's earlier writes (colour, the snapshot) before the scatter; earlier reads of the output
    // (the previous generated frame's composite) before the gather writes it.
    VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    mb.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |
                       VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT |
                       VK_ACCESS_TRANSFER_READ_BIT;
    mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
    vkCmdPipelineBarrier(cmd,
                         VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT |
                             VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT |
                             VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                         VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
    fgen::dispatch(cmd, fgen::kScatter, sset, sp, sv.cw, sv.ch);
    VkMemoryBarrier mb2{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    mb2.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    mb2.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &mb2, 0,
                         nullptr, 0, nullptr);
    fgen::dispatch(cmd, fgen::kGather, gset, gp, ow, oh);
    cb->compute_desc_bound = false;
    cenc_finish_dispatch(cmd);
    if (bc_wanted(cb)) {
        char d[96];
        std::snprintf(d, sizeof(d), "MetalFX frame generation, motion vectors %ux%u->%ux%u", sv.cw, sv.ch, ow, oh);
        breadcrumb(cb, cmd, d);  // its own unit in the GPU profile
    }
    return nullptr;
}

