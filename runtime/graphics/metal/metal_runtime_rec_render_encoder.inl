// metal_runtime.cpp, part: Render passes and the render command encoder.
// Render pass setup and cache, encoder state setters, raster state, vertex buffers, draw push constants.
// Included by metal_runtime.cpp inside its anonymous namespace, at this point of the file: one translation unit,
// so everything above in metal_runtime.cpp and its earlier parts is visible here (docs/runtime-audit.md,
// phase 5: split without changing the compiled code).

void flush_compute_writes_locked(CypMTLCommandBuffer* cb) CYP_REQUIRES_SHARED(g_vk_cmd_mtx);
void upload_run_close_locked(CypMTLCommandBuffer* cb) CYP_REQUIRES_SHARED(g_vk_cmd_mtx);

// Game frame generation (metal_runtime_mtlfx.inl, fg_snap; 0.1.201): a render pass that writes one of the game
// interpolator's HUD-free colour textures ties that colour to the newest depth / motion snapshot (taken at the MetalFX
// upscaler's encode, or here from the interpolator's depth when there is no upscaler). fg_snap_on(): the game's frame
// generation is running; fg_snap_watched(): `img` is one of its colour textures; fg_snap_tag(): no RecGuard held (it
// may record a snapshot and takes one itself then).
bool fg_snap_on();
bool fg_snap_watched(VkImage img);
void fg_snap_tag(CypMTLCommandBuffer* cb, VkImage color);
void fg_snap_note_velocity(CypMTLTexture* depth, CypMTLTexture* motion);
void fg_snap_note_velocity_viewport(uint32_t cw, uint32_t ch);

// Per-attachment list of one render pass (at most kMaxColorAttachments colours + one depth/stencil attachment), with the
// few std::vector operations cb_render_encoder_impl uses, on the stack.
template <typename T>
struct PassAttList {
    static constexpr size_t kCap = kMaxColorAttachments + 1;
    std::array<T, kCap> items{};
    size_t n = 0;
    void push_back(const T& x) {
        if (n < kCap) items[n++] = x;
    }
    size_t size() const { return n; }
    bool empty() const { return n == 0; }
    T* data() { return items.data(); }
    const T* data() const { return items.data(); }
    T& operator[](size_t i) { return items[i]; }
    const T& operator[](size_t i) const { return items[i]; }
    T* begin() { return items.data(); }
    T* end() { return items.data() + n; }
    const T* begin() const { return items.data(); }
    const T* end() const { return items.data() + n; }
};

// parallel: root of a parallelRenderCommandEncoder. Its render pass is begun with SECONDARY_COMMAND_BUFFERS
// contents: the sub-encoders record into secondary command buffers, executed in creation order at its end.
// CYP_PROBE_SKIP (marker cyport_probe_skip, 2026-12-16): in AS-12 the 256x256 (8 passes/frame, 2 views) and 512x512
// (4 passes, 1 view) RGBA8 targets with 3 colours + depth are G-buffer views drawn with the main material shaders:
// ~2000 draws, 2.1 M vertices, 5.8-7.3 ms of GPU in every window (log cyport_20261216_065606). What they show is not
// known yet. off: never draw them (what disappears on screen says what they are). half: draw them every other frame
// and keep the old content (the decision is taken at the view's clearing pass and kept in the texture for its LOAD
// continuation passes; with 2 views into one texture per frame the second view's content is what both readers get on
// skipped frames). half512: half, only the 512x512 target (one view per frame: no such mix-up).
// A skipped pass returns before the Vulkan render pass begins: in_render_pass stays false, its draws are dropped.
namespace probe_skip {
int mode() {
    static const int m = [] {
        const char* e = std::getenv("CYP_PROBE_SKIP");
        if (!e || !*e) return 0;
        if (std::strcmp(e, "off") == 0) return 1;
        if (std::strcmp(e, "half") == 0) return 2;
        if (std::strcmp(e, "half512") == 0) return 3;
        if (std::strcmp(e, "off960") == 0) return 4;  // off + the 960x540 A2R10G10B10 G-buffer view (diagnostic)
        if (std::strcmp(e, "off960x") == 0) return 5;  // off960 + the rest of that view's 960x540 work (0.1.341)
        return 0;
    }();
    return m;
}
std::atomic<uint64_t> g_seen{0}, g_skipped{0};
// off960x: present count + 1 of the last frame whose 960x540 G-buffer view was skipped (0 = never). The other work of
// that view (lighting / composite passes and grid dispatches of exactly 960x540) is skipped only while it is recent:
// in a frame without that view nothing is touched.
std::atomic<uint64_t> g_v960_at1{0};
std::atomic<uint64_t> g_x_pass{0}, g_x_disp{0};
bool v960_recent() {
    const uint64_t a = g_v960_at1.load(std::memory_order_relaxed);
    return a != 0 && g_present_count.load(std::memory_order_relaxed) + 1 <= a + 2;
}
// The other render passes of the view: any non-swapchain pass whose extent is 960x540.
bool skip_x_pass(bool swap, VkExtent2D ext, const RtSignature& sig, uint32_t n_color) {
    if (mode() != 5 || swap || ext.width != 960 || ext.height != 540 || !v960_recent()) return false;
    const uint64_t n = g_x_pass.fetch_add(1, std::memory_order_relaxed) + 1;
    if (n <= 24 || (n & 0xFFFu) == 0) {
        CYP_LOGI(kTag, "probe_skip(off960x): pass #%llu skipped: 960x540 fmt0=%d n_color=%u ds=%d",
                 static_cast<unsigned long long>(n), static_cast<int>(sig.color[0]), n_color, static_cast<int>(sig.ds));
    }
    return true;
}
bool skip_pass(CypMTLRenderPassColorAttachment* const* catts, const RtSignature& sig, uint32_t n_color, bool has_ds,
               bool swap, VkExtent2D ext) {
    const int m = mode();
    if (m == 0 || swap || !has_ds || n_color < 3 || !catts[0] || !catts[0]->texture) return false;
    // off960 (diagnostic, 12-16): in the heavy part of AS-12 a second full scene view renders at 960x540 next to the
    // 853x480 main one (G-buffer A2R10G10B10 + 3 more, compute 03cb/5a84 twice per frame): a mirror? Skip its G-buffer.
    const bool v960 = (m == 4 || m == 5) && sig.color[0] == VK_FORMAT_A2R10G10B10_UNORM_PACK32 && ext.width == 960 && ext.height == 540;
    if (sig.color[0] != VK_FORMAT_R8G8B8A8_UNORM && !v960) return false;
    const bool s256 = ext.width == 256 && ext.height == 256;
    if (v960 || (m == 5 && sig.color[0] == VK_FORMAT_A2R10G10B10_UNORM_PACK32 && ext.width == 960 && ext.height == 540)) {
        g_v960_at1.store(g_present_count.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
    }
    const bool s512 = ext.width == 512 && ext.height == 512;
    if (!(s256 || s512 || v960) || (m == 3 && !s512)) return false;
    CypMTLTexture* t = catts[0]->texture;
    bool skip = true;
    if (m == 2 || m == 3) {
        if (catts[0]->load_action == 2) t->probe_skip = (g_present_count.load(std::memory_order_relaxed) & 1) ? 1 : 2;
        skip = t->probe_skip == 1;
    }
    const uint64_t n = g_seen.fetch_add(1, std::memory_order_relaxed) + 1;
    const uint64_t k = g_skipped.fetch_add(skip ? 1 : 0, std::memory_order_relaxed) + (skip ? 1 : 0);
    if (n <= 4 || (n & 0xFFFu) == 0) {
        CYP_LOGI(kTag, "probe_skip(%s): %llu passes seen, %llu skipped | last %ux%u load=%llu", m == 1 ? "off" : m == 2 ? "half" : m == 3 ? "half512" : m == 4 ? "off960" : "off960x",
                 static_cast<unsigned long long>(n), static_cast<unsigned long long>(k), ext.width, ext.height,
                 static_cast<unsigned long long>(catts[0]->load_action));
    }
    return skip;
}
}  // namespace probe_skip

void* cb_render_encoder_impl(CypMTLCommandBuffer* cb, CypMTLRenderPassDescriptor* rpd, bool parallel) {
    auto* enc = static_cast<CypMTLRenderCommandEncoder*>(objc::alloc_object(g_cls_render_enc, sizeof(CypMTLRenderCommandEncoder)));
    enc->cmd_buf = cb;
    enc->rec = cb;
    enc->raster = EncoderRasterState{};
    enc->active_sig = RtSignature{};
    enc->vs_args_dirty = true;
    enc->fs_args_dirty = true;
    if (!cb || cb->cmd == VK_NULL_HANDLE || !rpd || !g_vk) return enc;
    {
        // Recording mode, like the blit encoder's creation: the flush only touches `cb`. Until 0.1.95 this took the
        // lock exclusively, which stopped every recording thread once per render pass (~130 times per frame in log
        // 204307) on top of the section below (exclusive too until 2026-11-28).
        RecGuard rg(cb);
        flush_compute_writes_locked(cb);  // a compute encoder that was never ended
    }
    if (rpd->color_attachments && rpd->depth_attachment && rpd->depth_attachment->texture) {
        CypMTLTexture* dtex = rpd->depth_attachment->texture;
        for (uint32_t i = 0; i < kMaxColorAttachments; ++i) {
            auto* a = rpd->color_attachments->atts[i];
            CypMTLTexture* ctex = a ? a->texture : nullptr;
            if (ctex && ctex->mtl_pixel_format == 65 && ctex->width == dtex->width && ctex->height == dtex->height &&
                ctex->array_view != VK_NULL_HANDLE) {
                enc->is_velocity_pass = true;
                fg_snap_note_velocity(dtex, ctex);
                break;
            }
        }
    }
    if (fg_snap_on() && rpd->color_attachments) {
        // Before the pass begins (a dispatch cannot be recorded inside it): the pass writes the colour the game's frame
        // interpolator will get - tie it to this frame's depth / motion.
        for (uint32_t i = 0; i < kMaxColorAttachments; ++i) {
            auto* a = rpd->color_attachments->atts[i];
            if (a && a->texture && fg_snap_watched(a->texture->vk_img.image)) {
                fg_snap_tag(cb, a->texture->vk_img.image);
                break;
            }
        }
    }

    // --- Attachments: color slots 0..7 (holes allowed) + one depth/stencil attachment ---
    RtSignature sig;
    std::array<VkImageView, kMaxColorAttachments> cviews{};
    std::array<CypMTLRenderPassColorAttachment*, kMaxColorAttachments> catts{};
    VkExtent2D ext{0, 0};
    bool have_ext = false;
    auto add_extent = [&](VkExtent2D e) {
        if (!have_ext) {
            ext = e;
            have_ext = true;
        } else if (e.width != ext.width || e.height != ext.height) {
            static std::atomic<uint32_t> s_warn{0};
            if (s_warn.fetch_add(1, std::memory_order_relaxed) < 5) {
                CYP_LOGW(kTag, "Render pass attachments differ in size (%ux%u vs %ux%u): using the common area",
                         ext.width, ext.height, e.width, e.height);
            }
            ext.width = std::min(ext.width, e.width);
            ext.height = std::min(ext.height, e.height);
        }
    };
    auto usable = [](CypMTLTexture* tex, uint64_t depth_plane) -> bool {
        if (tex->vk_img.view == VK_NULL_HANDLE || tex->vk_img.width == 0 || tex->vk_img.height == 0) return false;
        // dev_new_texture gives attachment usage to every format that can be an attachment; an image without it has a
        // format the device cannot render to (BC and the like), and a framebuffer with it would be invalid.
        // vk_usage 0 = not made by dev_new_texture.
        const VkImageUsageFlags att = vk_format_is_depth(tex->vk_img.format) ? VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT
                                                                             : VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
        if (!tex->is_swapchain_image && tex->vk_usage != 0 && !(tex->vk_usage & att)) {
            static std::atomic<uint32_t> s_warn{0};
            if (s_warn.fetch_add(1, std::memory_order_relaxed) < 16) {
                CYP_LOGW(kTag, "Render pass attachment id=0x%llx %s(%llu) %ux%u (texture usage 0x%llx): VkFormat %d cannot "
                         "be an attachment on this device, attachment skipped",
                         static_cast<unsigned long long>(tex->gpu_id), mtl_pixel_format_name(tex->mtl_pixel_format),
                         static_cast<unsigned long long>(tex->mtl_pixel_format), tex->vk_img.width, tex->vk_img.height,
                         static_cast<unsigned long long>(tex->usage), static_cast<int>(tex->vk_img.format));
            }
            return false;
        }
        // Evidence for a stricter attachment-usage rule (docs/runtime-audit.md, M9): textures the game renders into
        // although it created them without MTLTextureUsageRenderTarget (0x4), once per pixel format and usage value.
        if (!tex->is_swapchain_image && tex->usage != 0 && !(tex->usage & 0x4)) {
            static std::mutex s_mtx;
            static std::unordered_set<uint64_t> s_seen;
            std::lock_guard lock(s_mtx);
            if (s_seen.size() < 64 && s_seen.insert((tex->mtl_pixel_format << 32) | (tex->usage & 0xFFFFFFFFULL)).second) {
                CYP_LOGW(kTag, "Render pass attachment id=0x%llx %s(%llu) %ux%u was created without RenderTarget usage "
                         "(0x%llx): rendered anyway", static_cast<unsigned long long>(tex->gpu_id),
                         mtl_pixel_format_name(tex->mtl_pixel_format), static_cast<unsigned long long>(tex->mtl_pixel_format),
                         tex->vk_img.width, tex->vk_img.height, static_cast<unsigned long long>(tex->usage));
            }
        }
        if (tex->vk_img.depth > 1) {
            // Rendering into a 3D slice needs a 2D view of a 2D_ARRAY_COMPATIBLE image (not implemented).
            static std::atomic<uint32_t> s_warn{0};
            if (s_warn.fetch_add(1, std::memory_order_relaxed) < 5) {
                CYP_LOGW(kTag, "Render pass into 3D texture id=0x%llx (%ux%ux%u, depthPlane %llu) skipped: unsupported",
                         static_cast<unsigned long long>(tex->gpu_id), tex->vk_img.width, tex->vk_img.height,
                         tex->vk_img.depth, static_cast<unsigned long long>(depth_plane));
            }
            return false;
        }
        return true;
    };
    CypMTLTexture* swap_tex = nullptr;
    for (uint32_t i = 0; i < kMaxColorAttachments; ++i) {
        auto* a = rpd->color_attachments ? rpd->color_attachments->atts[i] : nullptr;
        if (!a || !a->texture) continue;
        CypMTLTexture* tex = a->texture;
        if (!usable(tex, a->depth_plane)) continue;
        VkExtent2D e{};
        VkImageView v = render_target_view(tex, a->level, a->slice, e);
        if (v == VK_NULL_HANDLE) continue;
        sig.color[i] = tex->vk_img.format != VK_FORMAT_UNDEFINED ? tex->vk_img.format : g_vk->swapchain_format();
        cviews[i] = v;
        catts[i] = a;
        add_extent(e);
        if (tex->is_swapchain_image && !swap_tex) swap_tex = tex;
    }
    CypMTLRenderPassColorAttachment* da =
        (rpd->depth_attachment && rpd->depth_attachment->texture) ? rpd->depth_attachment : nullptr;
    CypMTLRenderPassColorAttachment* sa =
        (rpd->stencil_attachment && rpd->stencil_attachment->texture) ? rpd->stencil_attachment : nullptr;
    if (da && sa && sa->texture != da->texture) {
        static std::atomic<uint32_t> s_warn{0};
        if (s_warn.fetch_add(1, std::memory_order_relaxed) < 5) {
            CYP_LOGW(kTag, "Render pass with separate depth (id=0x%llx) and stencil (id=0x%llx) textures: Vulkan has one "
                     "depth/stencil attachment, stencil dropped",
                     static_cast<unsigned long long>(da->texture->gpu_id), static_cast<unsigned long long>(sa->texture->gpu_id));
        }
        sa = nullptr;
    }
    CypMTLRenderPassColorAttachment* dsa = da ? da : sa;
    CypMTLTexture* ds_tex = dsa ? dsa->texture : nullptr;
    VkImageView dsv = VK_NULL_HANDLE;
    if (ds_tex && usable(ds_tex, dsa->depth_plane)) {
        if (!vk_format_is_depth(ds_tex->vk_img.format)) {
            static std::atomic<uint32_t> s_warn{0};
            if (s_warn.fetch_add(1, std::memory_order_relaxed) < 5) {
                CYP_LOGW(kTag, "Depth/stencil attachment id=0x%llx has non-depth VkFormat %d: dropped",
                         static_cast<unsigned long long>(ds_tex->gpu_id), static_cast<int>(ds_tex->vk_img.format));
            }
        } else {
            VkExtent2D e{};
            dsv = render_target_view(ds_tex, dsa->level, dsa->slice, e);
            if (dsv != VK_NULL_HANDLE) {
                sig.ds = ds_tex->vk_img.format;
                add_extent(e);
            }
        }
    }
    if (!have_ext) {
        if (rpd->rt_width && rpd->rt_height) {
            static std::atomic<uint32_t> s_warn{0};
            if (s_warn.fetch_add(1, std::memory_order_relaxed) < 5) {
                CYP_LOGW(kTag, "Attachment-less render pass (%llux%llu) not implemented: draws skipped",
                         static_cast<unsigned long long>(rpd->rt_width), static_cast<unsigned long long>(rpd->rt_height));
            }
        }
        return enc;
    }
    const uint32_t n_color = sig.color_count();
    // Skinning statistics (skin_stats): G-buffer = depth + 3 or more colors, depth only = shadow maps / depth passes.
    enc->pass_kind = (dsv != VK_NULL_HANDLE && n_color >= 3) ? 1 : (dsv != VK_NULL_HANDLE && n_color == 0) ? 2 : 0;
    if (probe_skip::skip_pass(catts.data(), sig, n_color, dsv != VK_NULL_HANDLE, swap_tex != nullptr, ext)) return enc;
    if (probe_skip::skip_x_pass(swap_tex != nullptr, ext, sig, n_color)) return enc;

    enc->is_swapchain_pass = swap_tex != nullptr;
    if (swap_tex) {
        cb->swapchain_transitioned = true;
        g_swap_pass_count.fetch_add(1, std::memory_order_relaxed);
        uint64_t srp = g_swap_rp_log_count.fetch_add(1, std::memory_order_relaxed) + 1;
        if (srp <= 5 && catts[0]) {
            CYP_LOGI(kTag, "SWAP RenderPass #%llu: %ux%u fmt=%d load=%llu clear=(%.3f,%.3f,%.3f,%.3f)",
                     static_cast<unsigned long long>(srp), ext.width, ext.height, static_cast<int>(sig.color[0]),
                     static_cast<unsigned long long>(catts[0]->load_action), catts[0]->clear_color.r,
                     catts[0]->clear_color.g, catts[0]->clear_color.b, catts[0]->clear_color.a);
        }
    }
    uint64_t rp_num = g_rp_log_count.fetch_add(1, std::memory_order_relaxed) + 1;
    if (rp_num <= 5) {
        CYP_LOGI(kTag, "RenderPass #%llu: %ux%u colors=%u ds=%d swap=%d", static_cast<unsigned long long>(rp_num),
                 ext.width, ext.height, n_color, static_cast<int>(sig.ds), swap_tex ? 1 : 0);
    }

    // Recording mode (RecGuard: shared g_vk_cmd_mtx + this command buffer) since 2026-11-28
    // (docs/optimization-audit-7.md, 3.1): before, every render pass took the lock exclusively and stopped all other
    // recording threads (~130 times per frame). What other threads share is guarded on its own: the render pass /
    // framebuffer caches by g_rp_fb_mtx, the attachments' tracked layouts by atomic access (layout_now / set_layout).
    // Exclusive still for the frame probe (shared probe state) and for a pass into a swapchain image (its acquire
    // semaphore moves from the texture, which presentDrawable: and nextDrawable also touch, to this command buffer).
    const bool probe = frame_probe::active();
    RecOrExclusive lock(cb, probe || swap_tex != nullptr, probe ? kExRpProbe : kExRpSwapchain);
    if (probe) {
        HeldExclusively ex(lock);
        // Before the pass: what the attachments it loads hold (written by earlier compute/render work).
        enc->probe_pass = frame_probe::next_pass();
        char d[96];
        for (uint32_t i = 0; i < kMaxColorAttachments; ++i) {
            if (!catts[i] || sig.color[i] == VK_FORMAT_UNDEFINED) continue;
            CypMTLTexture* t = catts[i]->texture;
            const uint32_t mip = t->view_base_mip + static_cast<uint32_t>(catts[i]->level);
            const uint32_t layer = t->view_base_layer + static_cast<uint32_t>(catts[i]->slice);
            enc->probe_tex[enc->probe_n] = t;
            enc->probe_mip[enc->probe_n] = mip;
            enc->probe_layer[enc->probe_n++] = layer;
            if (catts[i]->load_action == 1) {
                std::snprintf(d, sizeof(d), "pass#%u color%u BEFORE (load) %ux%u", enc->probe_pass, i, ext.width, ext.height);
                frame_probe::record(cb, t, mip, layer, d);
            }
        }
        if (sig.ds != VK_FORMAT_UNDEFINED && ds_tex) {
            const uint32_t mip = ds_tex->view_base_mip + static_cast<uint32_t>(dsa->level);
            const uint32_t layer = ds_tex->view_base_layer + static_cast<uint32_t>(dsa->slice);
            enc->probe_tex[enc->probe_n] = ds_tex;
            enc->probe_mip[enc->probe_n] = mip;
            enc->probe_layer[enc->probe_n++] = layer;
            if (da && da->load_action == 1) {
                std::snprintf(d, sizeof(d), "pass#%u depth BEFORE (load) %ux%u", enc->probe_pass, ext.width, ext.height);
                frame_probe::record(cb, ds_tex, mip, layer, d);
            }
        }
    }
    liveness::on_pass(cb, enc, catts.data(), kMaxColorAttachments, da, sa, ext);
    if (swap_tex) {
        HeldExclusively ex(lock);
        ++cb->swap_passes;
        // The first command buffer writing the drawable must wait for vkAcquireNextImageKHR,
        // even when presentDrawable: is issued on a different command buffer.
        if (swap_tex->pending_acquire_sem != VK_NULL_HANDLE) {
            if (cb->acquire_sem == VK_NULL_HANDLE) {
                cb->acquire_sem = swap_tex->pending_acquire_sem;
                swap_tex->pending_acquire_sem = VK_NULL_HANDLE;
            } else if (cb->acquire_sem != swap_tex->pending_acquire_sem) {
                CYP_LOGW(kTag, "cmdbuf %p already waits on another acquire semaphore; drawable image %u "
                         "acquire wait deferred", static_cast<void*>(cb), swap_tex->swapchain_index);
            }
        }
    }

    // Fixed capacity (R10, 2026-11-30: these were four heap allocations per pass begin): n_color colours + depth/stencil.
    PassAttList<VkAttachmentDescription> ads;
    PassAttList<VkImageView> views;
    PassAttList<VkClearValue> clears;
    PassAttList<CypMTLTexture*> att_tex;  // per attachment, for the layout bookkeeping after the pass
    VkAttachmentReference crefs[kMaxColorAttachments];
    for (uint32_t i = 0; i < n_color; ++i) {
        crefs[i] = {VK_ATTACHMENT_UNUSED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
        if (sig.color[i] == VK_FORMAT_UNDEFINED) continue;
        auto* a = catts[i];
        CypMTLTexture* tex = a->texture;
        VkAttachmentDescription ad{};
        ad.format = sig.color[i];
        ad.samples = VK_SAMPLE_COUNT_1_BIT;
        // MTLLoadActionDontCare / MTLStoreActionDontCare map to DONT_CARE (Apple's tile GPUs discard too): on
        // Adreno that skips the GMEM load / resolve of the attachment for every bin. Unknown (4, set later through
        // setColorStoreAction:) and the resolve actions store.
        ad.loadOp = (a->load_action == 2)   ? VK_ATTACHMENT_LOAD_OP_CLEAR
                    : (a->load_action == 0) ? VK_ATTACHMENT_LOAD_OP_DONT_CARE
                                            : VK_ATTACHMENT_LOAD_OP_LOAD;
        ad.storeOp = (a->store_action == 0) ? VK_ATTACHMENT_STORE_OP_DONT_CARE : VK_ATTACHMENT_STORE_OP_STORE;
        ad.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        ad.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        const VkImageLayout cur = layout_now(tex->vk_img);
        ad.initialLayout = (ad.loadOp == VK_ATTACHMENT_LOAD_OP_LOAD && cur != VK_IMAGE_LAYOUT_UNDEFINED)
                               ? cur
                               : VK_IMAGE_LAYOUT_UNDEFINED;
        ad.finalLayout = tex_home_layout(tex);
        crefs[i].attachment = static_cast<uint32_t>(ads.size());
        ads.push_back(ad);
        views.push_back(cviews[i]);
        VkClearValue cv{};
        cv.color.float32[0] = static_cast<float>(a->clear_color.r);
        cv.color.float32[1] = static_cast<float>(a->clear_color.g);
        cv.color.float32[2] = static_cast<float>(a->clear_color.b);
        cv.color.float32[3] = static_cast<float>(a->clear_color.a);
        clears.push_back(cv);
        att_tex.push_back(tex);
    }
    VkAttachmentReference dref{VK_ATTACHMENT_UNUSED, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
    if (sig.ds != VK_FORMAT_UNDEFINED) {
        const bool has_d = vk_format_has_depth(sig.ds);
        const bool has_s = vk_format_has_stencil(sig.ds);
        VkAttachmentDescription ad{};
        ad.format = sig.ds;
        ad.samples = VK_SAMPLE_COUNT_1_BIT;
        // An aspect the pass does not name (stencil of a D32S8 texture bound only as depth, or the reverse) is
        // preserved; aspects the format lacks are don't-care.
        ad.loadOp = !has_d ? VK_ATTACHMENT_LOAD_OP_DONT_CARE : (da ? ds_load_op(da->load_action) : VK_ATTACHMENT_LOAD_OP_LOAD);
        ad.storeOp = !has_d ? VK_ATTACHMENT_STORE_OP_DONT_CARE : (da ? ds_store_op(da->store_action) : VK_ATTACHMENT_STORE_OP_STORE);
        ad.stencilLoadOp = !has_s ? VK_ATTACHMENT_LOAD_OP_DONT_CARE : (sa ? ds_load_op(sa->load_action) : VK_ATTACHMENT_LOAD_OP_LOAD);
        ad.stencilStoreOp = !has_s ? VK_ATTACHMENT_STORE_OP_DONT_CARE : (sa ? ds_store_op(sa->store_action) : VK_ATTACHMENT_STORE_OP_STORE);
        const bool loads = ad.loadOp == VK_ATTACHMENT_LOAD_OP_LOAD || ad.stencilLoadOp == VK_ATTACHMENT_LOAD_OP_LOAD;
        const VkImageLayout cur = layout_now(ds_tex->vk_img);
        ad.initialLayout = (loads && cur != VK_IMAGE_LAYOUT_UNDEFINED) ? cur : VK_IMAGE_LAYOUT_UNDEFINED;
        ad.finalLayout = tex_home_layout(ds_tex);
        dref.attachment = static_cast<uint32_t>(ads.size());
        ads.push_back(ad);
        views.push_back(dsv);
        VkClearValue cv{};
        cv.depthStencil.depth = static_cast<float>(da ? da->clear_depth : 1.0);
        cv.depthStencil.stencil = sa ? sa->clear_stencil : 0;
        clears.push_back(cv);
        att_tex.push_back(ds_tex);
    }

    VkSubpassDescription sub{};
    sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    sub.colorAttachmentCount = n_color;
    sub.pColorAttachments = n_color ? crefs : nullptr;
    sub.pDepthStencilAttachment = sig.ds != VK_FORMAT_UNDEFINED ? &dref : nullptr;
    // Explicit external dependencies: order this pass against earlier attachment writes / shader / transfer
    // work (and the swapchain acquire wait at COLOR_ATTACHMENT_OUTPUT), and make its attachment writes
    // visible to later sampling, loads and copies. The implicit defaults (TOP/BOTTOM, no access)
    // do not cover pass->pass LOAD chains or render-to-texture->sample.
    constexpr VkPipelineStageFlags kDsStages =
        VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
    VkSubpassDependency deps[3]{};
    deps[2] = kSplitSelfDep;  // used only with g_split_wait (barriers between indexed draw chunks)
    deps[0].srcSubpass = VK_SUBPASS_EXTERNAL;
    deps[0].dstSubpass = 0;
    // Vertex shaders write too (storage buffers): an earlier pass's vertex-shader writes are a source, and data
    // written before the pass may be read here as vertices, indices, indirect arguments or uniforms (until 0.1.214
    // neither was ordered; docs/runtime-audit.md, R7). The masks are the same for every pass, so the render pass cache
    // key (formats, load/store ops, layouts) still tells passes apart.
    deps[0].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT |
                           VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT |
                           VK_PIPELINE_STAGE_TRANSFER_BIT | kDsStages;
    deps[0].dstStageMask = VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT | VK_PIPELINE_STAGE_VERTEX_INPUT_BIT |
                           VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT |
                           VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | kDsStages;
    deps[0].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT |
                            VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    deps[0].dstAccessMask = VK_ACCESS_INDIRECT_COMMAND_READ_BIT | VK_ACCESS_INDEX_READ_BIT |
                            VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT | VK_ACCESS_UNIFORM_READ_BIT |
                            VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |
                            VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT |
                            VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    // EXPERIMENT cyport_rp_narrow_deps (core_state.inl, g_rp_narrow): directly after another game render pass of this
    // VkCommandBuffer with no memory-writing command recorded since its end and no shader writes in it, nothing this
    // pass could fetch as indirect arguments, indices or vertices was written since the previous pass began, whose
    // own deps[0] waited for every earlier write with these stages: drop them (no CP wait on Turnip).
    bool rp_narrowed = false;
    if (g_rp_narrow) {
        if (cb->rpn_cmd != VK_NULL_HANDLE && cb->rpn_cmd == cb->cmd) {
            bool writes = cb->rpn_prev_writes || heapmem::g_alias.load(std::memory_order_relaxed);
            if (rpn_gen_now(cb->cmd) != cb->rpn_gen) {
                g_rpn_kept_cmds.fetch_add(1, std::memory_order_relaxed);
            } else if (writes) {
                g_rpn_kept_writes.fetch_add(1, std::memory_order_relaxed);
            } else {
                rp_narrowed = true;
                g_rpn_narrowed.fetch_add(1, std::memory_order_relaxed);
                deps[0].dstStageMask &= ~(VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT | VK_PIPELINE_STAGE_VERTEX_INPUT_BIT);
                deps[0].dstAccessMask &= ~(VK_ACCESS_INDIRECT_COMMAND_READ_BIT | VK_ACCESS_INDEX_READ_BIT |
                                           VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT);
            }
        }
        cb->rpn_cmd = VK_NULL_HANDLE;
        // This pass's own writes: attachments that are textures over a buffer count as buffer writes.
        bool att_buf = false;
        for (CypMTLTexture* t : att_tex) att_buf |= t->tbuf_backing != nullptr || t->tbuf_vk != VK_NULL_HANDLE;
        cb->rpn_pass_writes.store(att_buf, std::memory_order_relaxed);
    }
    deps[1].srcSubpass = 0;
    deps[1].dstSubpass = VK_SUBPASS_EXTERNAL;
    deps[1].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | kDsStages;
    deps[1].dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT |
                           VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT |
                           VK_PIPELINE_STAGE_TRANSFER_BIT | kDsStages;
    deps[1].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT |
                            VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    deps[1].dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |
                            VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT |
                            VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;

    VkRenderPassCreateInfo rpci{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    rpci.attachmentCount = static_cast<uint32_t>(ads.size());
    rpci.pAttachments = ads.data();
    rpci.subpassCount = 1;
    rpci.pSubpasses = &sub;
    rpci.dependencyCount = g_split_wait ? 3u : 2u;
    rpci.pDependencies = deps;
    // Both regular render targets and swapchain targets use the render pass / framebuffer caches.
    // Swapchain framebuffers are purged from g_fb_cache in purge_swapchain_fb_cache_locked() before
    // swapchain recreation/teardown. A miss creates the object outside g_rp_fb_mtx; when another thread inserted the
    // same key meanwhile, its object is used and ours destroyed (nothing recorded it yet).
    // Key buffers are reused per thread (no heap allocation on a cache hit; a miss moves the key into the cache).
    thread_local std::vector<uint32_t> t_rp_key;
    thread_local std::vector<uint64_t> t_fb_key;
    std::vector<uint32_t>& rp_key = t_rp_key;
    rp_key.clear();
    rp_key.reserve(1 + n_color + ads.size() * 7);
    rp_key.push_back(n_color);
    for (uint32_t i = 0; i < n_color; ++i) rp_key.push_back(crefs[i].attachment);
    for (const auto& ad : ads) {
        rp_key.insert(rp_key.end(), {static_cast<uint32_t>(ad.format), static_cast<uint32_t>(ad.loadOp),
                                     static_cast<uint32_t>(ad.storeOp), static_cast<uint32_t>(ad.stencilLoadOp),
                                     static_cast<uint32_t>(ad.stencilStoreOp), static_cast<uint32_t>(ad.initialLayout),
                                     static_cast<uint32_t>(ad.finalLayout)});
    }
    if (rp_narrowed) rp_key.push_back(0x4E415252u);  // "NARR": its own VkRenderPass (other deps[0]); absent otherwise
    VkRenderPass rp = VK_NULL_HANDLE;
    {
        std::lock_guard rp_lock(g_rp_fb_mtx);
        if (auto it = g_rp_cache.find(rp_key); it != g_rp_cache.end()) rp = it->second;
    }
    if (rp == VK_NULL_HANDLE) {
        if (vkCreateRenderPass(g_vk->device(), &rpci, nullptr, &rp) != VK_SUCCESS || rp == VK_NULL_HANDLE) {
            CYP_LOGW(kTag, "vkCreateRenderPass failed (%u colors, ds=%d): pass skipped", n_color, static_cast<int>(sig.ds));
            return enc;
        }
        VkRenderPass lost = VK_NULL_HANDLE;
        {
            std::lock_guard rp_lock(g_rp_fb_mtx);
            auto [it, inserted] = g_rp_cache.emplace(std::move(rp_key), rp);
            if (!inserted) {
                lost = rp;
                rp = it->second;
            }
        }
        if (lost != VK_NULL_HANDLE) {
            vkDestroyRenderPass(g_vk->device(), lost, nullptr);
        } else {
            g_stat_rp_created.fetch_add(1, std::memory_order_relaxed);
        }
    }

    std::vector<uint64_t>& fb_key = t_fb_key;
    fb_key.clear();
    fb_key.reserve(3 + views.size());
    fb_key.push_back(reinterpret_cast<uint64_t>(rp));
    fb_key.push_back(ext.width);
    fb_key.push_back(ext.height);
    for (VkImageView v : views) fb_key.push_back(reinterpret_cast<uint64_t>(v));
    enc->active_fb = VK_NULL_HANDLE;
    {
        std::lock_guard fb_lock(g_rp_fb_mtx);
        if (auto it = g_fb_cache.find(fb_key); it != g_fb_cache.end()) {
            enc->active_fb = it->second;
            g_stat_rp_cache_hits.fetch_add(1, std::memory_order_relaxed);
        }
    }
    if (enc->active_fb == VK_NULL_HANDLE) {
        VkFramebufferCreateInfo fbci{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
        fbci.renderPass = rp;
        fbci.attachmentCount = static_cast<uint32_t>(views.size());
        fbci.pAttachments = views.data();
        fbci.width = ext.width;
        fbci.height = ext.height;
        fbci.layers = 1;
        if (vkCreateFramebuffer(g_vk->device(), &fbci, nullptr, &enc->active_fb) != VK_SUCCESS ||
            enc->active_fb == VK_NULL_HANDLE) {
            enc->active_fb = VK_NULL_HANDLE;
            CYP_LOGW(kTag, "vkCreateFramebuffer failed (%zu attachments, %ux%u): pass skipped", views.size(), ext.width,
                     ext.height);
            return enc;
        }
        VkFramebuffer lost = VK_NULL_HANDLE;
        {
            std::lock_guard fb_lock(g_rp_fb_mtx);
            auto [it, inserted] = g_fb_cache.emplace(std::move(fb_key), enc->active_fb);
            if (!inserted) {
                lost = enc->active_fb;
                enc->active_fb = it->second;
            }
        }
        if (lost != VK_NULL_HANDLE) {
            vkDestroyFramebuffer(g_vk->device(), lost, nullptr);
        } else {
            g_stat_fb_created.fetch_add(1, std::memory_order_relaxed);
        }
    }
    enc->active_render_pass = rp;
    enc->active_sig = sig;
    {
        uint64_t h = 1469598103934665603ULL ^ (static_cast<uint64_t>(ext.width) << 32 | ext.height);
        for (VkImageView v : views) h = (h ^ reinterpret_cast<uint64_t>(v)) * 1099511628211ULL;
        enc->att_hash = h;
        bool any_clear = false;
        uint64_t loads = 0, clears_n = 0, stores = 0;
        for (const auto& ad : ads) {
            const bool ld = ad.loadOp == VK_ATTACHMENT_LOAD_OP_LOAD || ad.stencilLoadOp == VK_ATTACHMENT_LOAD_OP_LOAD;
            const bool cl = ad.loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR || ad.stencilLoadOp == VK_ATTACHMENT_LOAD_OP_CLEAR;
            loads += ld;
            clears_n += cl;
            any_clear |= cl;
            stores += ad.storeOp == VK_ATTACHMENT_STORE_OP_STORE || ad.stencilStoreOp == VK_ATTACHMENT_STORE_OP_STORE;
        }
        g_stat_rp_begun.fetch_add(1, std::memory_order_relaxed);
        g_stat_rp_atts.fetch_add(ads.size(), std::memory_order_relaxed);
        g_stat_rp_att_load.fetch_add(loads, std::memory_order_relaxed);
        g_stat_rp_att_clear.fetch_add(clears_n, std::memory_order_relaxed);
        g_stat_rp_att_store.fetch_add(stores, std::memory_order_relaxed);
        if (cb->enc_since_rp == 0 && cb->last_rp_att_hash == h) {
            g_stat_rp_b2b_same.fetch_add(1, std::memory_order_relaxed);
            if (!any_clear) g_stat_rp_b2b_mergeable.fetch_add(1, std::memory_order_relaxed);
        }
        cb->enc_since_rp = 1;
    }
    for (size_t i = 0; i < att_tex.size(); ++i) set_layout(att_tex[i]->vk_img, ads[i].finalLayout);

    VkRenderPassBeginInfo rpbi{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    rpbi.renderPass = rp;
    rpbi.framebuffer = enc->active_fb;
    rpbi.renderArea = {{0, 0}, ext};
    rpbi.clearValueCount = static_cast<uint32_t>(clears.size());
    rpbi.pClearValues = clears.data();
    sync_test::full_barrier(cb->cmd, sync_test::kRpBegin);
    vkCmdBeginRenderPass(cb->cmd, &rpbi, parallel ? VK_SUBPASS_CONTENTS_SECONDARY_COMMAND_BUFFERS : VK_SUBPASS_CONTENTS_INLINE);
    enc->in_render_pass = true;
    if (enc->probe_pass || bc_wanted(cb)) {
        // Attachment summary for the GPU breadcrumb of this pass (PSO tags are appended by setRenderPipelineState).
        // Read only by the breadcrumb / frame probe at endEncoding, so unprofiled passes skip it.
        char rt_desc[200];
        CypMTLTexture* t0 = !att_tex.empty() ? att_tex[0] : nullptr;
        CypMTLRenderPassColorAttachment* a0 = n_color && catts[0] ? catts[0] : dsa;
        std::snprintf(rt_desc, sizeof(rt_desc), "[rt id=0x%llx fmt=%d %ux%u mip=%u/%u layer=%u/%u load=%llu n=%u ds=%d]",
                      static_cast<unsigned long long>(t0 ? t0->gpu_id : 0), static_cast<int>(ads[0].format), ext.width,
                      ext.height, t0 ? t0->view_base_mip + static_cast<uint32_t>(a0 ? a0->level : 0) : 0,
                      t0 ? t0->vk_img.mip_levels : 0,
                      t0 ? t0->view_base_layer + static_cast<uint32_t>(a0 ? a0->slice : 0) : 0,
                      t0 ? t0->vk_img.array_layers : 0, static_cast<unsigned long long>(a0 ? a0->load_action : 0),
                      n_color, static_cast<int>(sig.ds));
        std::lock_guard tlock(g_trace_mtx);
        g_pass_trace[enc] = rt_desc;
        enc->pass_traced.store(true, std::memory_order_release);
    }

    // Flip viewport Y (Vulkan 1.1+ negative height) so Metal top-left NDC matches Vulkan.
    VkViewport vp{0.0f, static_cast<float>(ext.height), static_cast<float>(ext.width),
                  -static_cast<float>(ext.height), 0.0f, 1.0f};
    VkRect2D sc{{0, 0}, ext};
    enc->cur_vp = vp;
    enc->cur_sc = sc;
    enc->ubo_pushed.valid = false;  // nothing of this encoder is in set kUboSet yet (command buffers are pooled)
    if (parallel) {
        // Only vkCmdExecuteCommands may follow in this subpass; sub-encoders set their own dynamic state.
        cb->raster_owner = nullptr;
        return enc;
    }
    vkCmdSetViewport(cb->cmd, 0, 1, &vp);
    vkCmdSetScissor(cb->cmd, 0, 1, &sc);
    cb->raster_owner = enc;
    return enc;
}
void* cb_render_encoder(CypMTLCommandBuffer* cb, objc::SEL, CypMTLRenderPassDescriptor* rpd) {
    return adopt_cb_transient(cb, static_cast<objc::ObjcObject*>(cb_render_encoder_impl(cb, rpd, false)));
}

#include "metal_runtime_rec_render_bindings.inl"
#include "metal_runtime_diag_bounds_cull.inl"
