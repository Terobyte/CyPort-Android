// metal_runtime.cpp, part: Resource lifetime, MTLDevice / MTLBuffer / MTLTexture.
// Deferred release of buffers, textures and views, bindless slots, framebuffer cache purges, MTLDevice and
// MTLBuffer methods (new_mtl_buffer), MTLTexture and MTLTextureDescriptor.
// Included by metal_runtime.cpp inside its anonymous namespace, at this point of the file: one translation unit,
// so everything above in metal_runtime.cpp and its earlier parts is visible here (docs/runtime-audit.md,
// phase 5: split without changing the compiled code).

// --- Resource lifetime ----------------------------------------------------------------------------
// MTLBuffer / MTLTexture wrappers used to free only their host struct when the game released them:
// every VkBuffer / VkImage / VkDeviceMemory leaked, and texture gpuResourceIDs (= bindless slots) grew
// without bound, so after 8192 textures+views new ones aliased old slots (shaders mask the slot index).
// Now the wrappers' dtors queue their Vulkan objects here; reap_released_resources() destroys them once
// their RetireTicket is ready and returns texture slots (re-pointed at the fallback descriptors) to a
// free list. Views copy each other's VkImage/VkImageView handles, so an image and EVERY view created on
// it are destroyed together, when the last texture referencing the image is released.
struct ImageOwner {
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkDeviceSize alloc_bytes = 0;  // size of `memory`, returned to VkContext's statistics with it
    uint64_t suballoc = 0;         // VkAllocatedImage::suballoc: a range of the GPU allocator's blocks (phase 3 M1)
    uint32_t refs = 0;
    uint8_t kind = 0;              // g_img_bytes_by_kind index: 1 render target, 2 texture; 0 = not counted there
    std::vector<VkImageView> views;
    // For the memory census (log_memory_census): what the game asked for.
    uint32_t w = 0, h = 0, layers = 0, mips = 0, samples = 0, fmt = 0, usage = 0, type = 0;
    uint64_t created_frame = 0;
};
// "GPU memory: images" split by what the game made them for (the log line's "render targets ... textures ..."):
// [1] textures with MTLTextureUsageRenderTarget (G-buffer, shadow maps, post-processing targets), [2] the rest -
// the game's streamed textures, which its texture quality and the launcher's "Memory for the game" (mip floor,
// cp2077_memory_budget.cpp) shrink. Only images whose memory VkContext counts (dedicated or the allocator's blocks;
// MTLHeap-placed ones are in the heap figure). The dimension cannot come from the Vulkan usage: dev_new_texture gives
// attachment usage to every format that can be one.
std::atomic<uint64_t> g_img_bytes_by_kind[3]{};
std::atomic<uint64_t> g_img_count_by_kind[3]{};
struct DeferredRelease {
    RetireTicket ticket{};
    vk::VkAllocatedBuffer buf{};
    VkAccelerationStructureKHR accel = VK_NULL_HANDLE;  // lives in `buf` (metal_runtime_raytracing.inl)
    VkImage image = VK_NULL_HANDLE;
    ImageOwner owner{};
    uint32_t slot = UINT32_MAX;
    std::vector<VkPipeline> pipelines;  // of a released render / compute PSO (its variants included)
};
std::mutex g_release_mtx;  // guards everything below
std::unordered_map<VkImage, ImageOwner> g_image_owners;
std::vector<DeferredRelease> g_releases;
std::vector<uint64_t> g_free_tex_ids;
std::atomic<uint64_t> g_next_tex_id{0x10000002ULL};
std::atomic<uint64_t> g_stat_freed_buffers{0}, g_stat_freed_buffer_bytes{0}, g_stat_freed_images{0},
    g_stat_recycled_slots{0}, g_stat_pipelines_retired{0};

// The VkPipelines of a PSO the game released: destroyed once command buffers that may use them are done (until
// 0.1.187 they were leaked; docs/optimization-audit-5.md, Ch5).
void retire_pipelines(std::vector<VkPipeline> pipes) {
    std::erase(pipes, VK_NULL_HANDLE);
    std::sort(pipes.begin(), pipes.end());
    pipes.erase(std::unique(pipes.begin(), pipes.end()), pipes.end());
    if (pipes.empty()) return;
    DeferredRelease d;
    d.ticket = make_retire_ticket();
    d.pipelines = std::move(pipes);
    std::lock_guard lock(g_release_mtx);
    g_releases.push_back(std::move(d));
}

uint64_t alloc_texture_id() {
    {
        std::lock_guard lock(g_release_mtx);
        if (!g_free_tex_ids.empty()) {
            const uint64_t id = g_free_tex_ids.back();
            g_free_tex_ids.pop_back();
            return id;
        }
    }
    return g_next_tex_id.fetch_add(1, std::memory_order_relaxed);
}

// A new image (refs = 1, owned by `tex`) and the views created with it.
void image_owner_create(CypMTLTexture* tex, std::initializer_list<VkImageView> views) {
    if (!tex || tex->vk_img.image == VK_NULL_HANDLE) return;
    std::lock_guard lock(g_release_mtx);
    ImageOwner& o = g_image_owners[tex->vk_img.image];
    o.memory = tex->vk_img.memory;
    o.alloc_bytes = tex->vk_img.alloc_bytes;
    o.suballoc = tex->vk_img.suballoc;
    o.refs = 1;
    o.kind = 0;
    o.w = static_cast<uint32_t>(tex->width);
    o.h = static_cast<uint32_t>(tex->height);
    o.layers = static_cast<uint32_t>(std::max<uint64_t>(tex->depth, 1) * std::max<uint64_t>(tex->array_length, 1));
    o.mips = static_cast<uint32_t>(tex->mipmap_level_count);
    o.samples = static_cast<uint32_t>(tex->sample_count);
    o.fmt = static_cast<uint32_t>(tex->mtl_pixel_format);
    o.usage = static_cast<uint32_t>(tex->usage);
    o.type = static_cast<uint32_t>(tex->texture_type);
    o.created_frame = g_present_count.load(std::memory_order_relaxed);
    if (o.alloc_bytes != 0 && (o.memory != VK_NULL_HANDLE || o.suballoc != 0)) {
        o.kind = (tex->usage & 0x4 /* MTLTextureUsageRenderTarget */) ? 1 : 2;
        g_img_bytes_by_kind[o.kind].fetch_add(o.alloc_bytes, std::memory_order_relaxed);
        g_img_count_by_kind[o.kind].fetch_add(1, std::memory_order_relaxed);
    }
    for (VkImageView v : views) {
        if (v != VK_NULL_HANDLE) o.views.push_back(v);
    }
    tex->own_mask |= kTexOwnImageRef;
}

// A view texture `v` sharing an existing image: one more reference, plus the views created for it.
void image_owner_add_view(CypMTLTexture* v, std::initializer_list<VkImageView> views) {
    if (!v || v->vk_img.image == VK_NULL_HANDLE) return;
    std::lock_guard lock(g_release_mtx);
    auto it = g_image_owners.find(v->vk_img.image);
    if (it == g_image_owners.end()) return;  // image not tracked (e.g. swapchain): never released
    ++it->second.refs;
    for (VkImageView view : views) {
        if (view != VK_NULL_HANDLE) it->second.views.push_back(view);
    }
    v->own_mask |= kTexOwnImageRef;
}

void mtl_buffer_dtor(objc::ObjcObject* obj) {
    auto* b = static_cast<CypMTLBuffer*>(obj);
    stage0::resource_gone(b);
    if (b->vk_buf.buffer == VK_NULL_HANDLE) return;
    DeferredRelease d;
    d.ticket = make_retire_ticket();
    d.buf = b->vk_buf;
    std::lock_guard lock(g_release_mtx);
    g_releases.push_back(std::move(d));
}

void mtl_texture_dtor(objc::ObjcObject* obj) {
    auto* t = static_cast<CypMTLTexture*>(obj);
    stage0::resource_gone(t);
    if (t->storage) frame_probe::watch_remove(t);
    if ((t->own_mask & kTexOwnTbufBacking) && t->tbuf_backing) {
        // A texture buffer's reference on its backing MTLBuffer. Released before g_release_mtx is taken below: the
        // buffer's own dtor (mtl_buffer_dtor) takes it, and it defers the memory behind a RetireTicket of its own, so
        // GPU work still reading this texture keeps valid memory.
        CypMTLBuffer* b = t->tbuf_backing;
        t->tbuf_backing = nullptr;
        objc::release_object(b);
    }
    if (t->own_mask == 0) return;
    DeferredRelease d;
    d.ticket = make_retire_ticket();
    if ((t->own_mask & kTexOwnSlot) && t->gpu_id >= 0x10000001ULL &&
        t->gpu_id - 0x10000001ULL < kMaxBindlessTextures) {
        d.slot = static_cast<uint32_t>(t->gpu_id - 0x10000001ULL);
        std::lock_guard dlock(g_bindless_mtx);
        if (SlotDiag* sd = slot_diag_locked(t->gpu_id)) {
            sd->state = 2;
            sd->released_frame = g_present_count.load(std::memory_order_relaxed);
        }
    }
    std::lock_guard lock(g_release_mtx);
    if (t->own_mask & kTexOwnImageRef) {
        auto it = g_image_owners.find(t->vk_img.image);
        if (it != g_image_owners.end() && --it->second.refs == 0) {
            d.image = it->first;
            d.owner = std::move(it->second);
            g_image_owners.erase(it);
        }
    }
    if (d.slot != UINT32_MAX || d.image != VK_NULL_HANDLE) g_releases.push_back(std::move(d));
}

// Points every binding of `slot` back at the fallback descriptors (before its views are destroyed).
void reset_bindless_slot(uint32_t slot) {
    if (!g_bindless_ready.load(std::memory_order_acquire)) return;
    struct Spec {
        uint32_t binding;
        VkDescriptorType type;
        uint32_t count;
        VkImageView view;
    };
    const Spec specs[] = {
        {0, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, kMaxBindlessTextures, g_fallback_view},
        {2, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, g_max_bindless_storage, g_fallback_view},
        {3, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, g_max_bindless_extra, g_fallback_view3d},
        {4, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, g_max_bindless_extra, g_fallback_view_cube},
        {5, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, std::min(g_max_bindless_storage, g_max_bindless_extra), g_fallback_view3d},
        {6, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, g_max_bindless_depth, g_fallback_view_depth},
    };
    VkDescriptorImageInfo infos[6]{};
    VkWriteDescriptorSet w[6]{};
    uint32_t n = 0;
    for (const Spec& s : specs) {
        if (slot >= s.count || s.view == VK_NULL_HANDLE) continue;
        infos[n].imageView = s.view;
        infos[n].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
        w[n].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        w[n].dstSet = g_bindless_set;
        w[n].dstBinding = s.binding;
        w[n].dstArrayElement = slot;
        w[n].descriptorCount = 1;
        w[n].descriptorType = s.type;
        w[n].pImageInfo = &infos[n];
        ++n;
    }
    std::lock_guard lock(g_bindless_mtx);
    if (n) vkUpdateDescriptorSets(g_vk->device(), n, w, 0, nullptr);
    if (SlotDiag* d = slot_diag_locked(0x10000001ULL + slot)) {
        d->state = 3;
        d->depth_view = 0;
    }
    if (g_tbuf_table.mapped && slot < kMaxBindlessTextures) {
        std::memset(static_cast<uint8_t*>(g_tbuf_table.mapped) + sizeof(TexBufEntry) * slot, 0, sizeof(TexBufEntry));
    }
}

// Render pass / framebuffer caches for non-swapchain render targets (guarded by g_rp_fb_mtx, taken inside
// g_vk_cmd_mtx in either mode: render pass begin holds it shared since 2026-11-28). Each
// Metal render pass used to create and later destroy its own VkRenderPass + VkFramebuffer. Render
// passes depend only on attachment formats, load/store ops and layouts and live for the whole run;
// framebuffers are dropped when one of their views' images is released (reap_released_resources).
// Keys: render pass = color slot map + per-attachment {format, load/store ops, layouts}; framebuffer =
// {render pass, width, height, view...}.
struct VecKeyHash {
    template <typename T>
    size_t operator()(const std::vector<T>& v) const noexcept {
        uint64_t h = 0xcbf29ce484222325ULL ^ v.size();
        for (T x : v) h = (h ^ static_cast<uint64_t>(x)) * 0x100000001b3ULL;
        return static_cast<size_t>(h ^ (h >> 29));
    }
};
// Hashed (one lookup per Metal render pass, ~100 per frame; the ordered maps compared whole vectors log n times).
std::unordered_map<std::vector<uint32_t>, VkRenderPass, VecKeyHash> g_rp_cache;
std::unordered_map<std::vector<uint64_t>, VkFramebuffer, VecKeyHash> g_fb_cache;
std::mutex g_rp_fb_mtx;
constexpr size_t kFbKeyFirstView = 3;

// Destroys cached framebuffers that reference any of `views` (sorted). Released images (reap_released_resources) need
// no recording lock since 2026-11-30: a pass being begun right now names only live textures, whose images are not
// released, and the views are destroyed only after this purge, so no new entry can reuse their handles meanwhile.
// Swapchain views (purge_swapchain_fb_cache_locked) are still purged with g_vk_cmd_mtx held exclusively: render passes
// into the old swapchain images are recorded under it.
void purge_fb_cache_views(const std::vector<VkImageView>& views) {
    if (views.empty()) return;
    std::lock_guard fb_lock(g_rp_fb_mtx);
    if (g_fb_cache.empty()) return;
    auto uses_view = [&](const std::vector<uint64_t>& key) {
        for (size_t i = kFbKeyFirstView; i < key.size(); ++i) {
            if (std::binary_search(views.begin(), views.end(), reinterpret_cast<VkImageView>(key[i]))) return true;
        }
        return false;
    };
    for (auto it = g_fb_cache.begin(); it != g_fb_cache.end();) {
        if (uses_view(it->first)) {
            vkDestroyFramebuffer(g_vk->device(), it->second, nullptr);
            it = g_fb_cache.erase(it);
        } else {
            ++it;
        }
    }
}

void purge_swapchain_fb_cache_locked() CYP_REQUIRES(g_vk_cmd_mtx) {
    if (!g_vk) return;
    std::vector<VkImageView> views = g_vk->swapchain_views();
    if (views.empty()) return;
    std::sort(views.begin(), views.end());
    purge_fb_cache_views(views);
}

void unregister_buffer_range(uint64_t base, uint64_t released_frame) {
    std::lock_guard lock(g_buf_range_mtx);
    auto it = g_buf_ranges.find(base);
    if (it == g_buf_ranges.end()) return;
    FreedRange f{base, it->second.size, std::move(it->second.label), released_frame,
                 g_present_count.load(std::memory_order_relaxed)};
    g_buf_ranges.erase(it);
    g_buf_ranges_gen.fetch_add(1, std::memory_order_release);
    if (g_freed_ranges.size() < kFreedRangeHistory) {
        g_freed_ranges.push_back(std::move(f));
    } else {
        g_freed_ranges[g_freed_ranges_next] = std::move(f);
        g_freed_ranges_next = (g_freed_ranges_next + 1) % kFreedRangeHistory;
    }
}

// Destroys released resources whose GPU work has completed. Called by cb_commit after its locks are dropped (M4,
// since 2026-11-30; inside the exclusive commit in legacy lock mode, as up to then). It needs no recording lock: each
// ready entry is taken out under g_release_mtx by exactly one thread, the bindless slot reset has g_bindless_mtx, the
// render-target view cache g_rt_view_mtx, the framebuffer cache g_rp_fb_mtx (purge_fb_cache_views says why that is
// enough), heap and pool memory their own locks, and the zeroing of a texture-pool range goes through the init batch
// (g_init_mtx). Several threads may run it at once.
void reap_released_resources() CYP_EXCLUDES(g_init_mtx, g_submit_mtx) {
    if (!g_vk || g_vk->device() == VK_NULL_HANDLE) return;
    std::vector<DeferredRelease> ready;
    {
        std::lock_guard lock(g_release_mtx);
        size_t write = 0;
        for (size_t i = 0; i < g_releases.size(); ++i) {
            if (retire_ticket_ready(g_releases[i].ticket)) {
                ready.push_back(std::move(g_releases[i]));
            } else {
                if (write != i) g_releases[write] = std::move(g_releases[i]);
                ++write;
            }
        }
        g_releases.resize(write);
    }
    if (ready.empty()) return;
    VkDevice dev = g_vk->device();
    std::vector<uint64_t> freed_ids;
    for (DeferredRelease& d : ready) {
        for (VkPipeline p : d.pipelines) vkDestroyPipeline(dev, p, nullptr);
        if (!d.pipelines.empty()) g_stat_pipelines_retired.fetch_add(d.pipelines.size(), std::memory_order_relaxed);
        if (d.slot != UINT32_MAX) {
            reset_bindless_slot(d.slot);
            freed_ids.push_back(0x10000001ULL + d.slot);
        }
        if (d.image != VK_NULL_HANDLE) {
            {
                // Render-target views are cached per VkImage; the handle value may be reused.
                std::lock_guard lock(g_rt_view_mtx);
                auto it = g_rt_views.lower_bound(std::make_tuple(d.image, 0u, 0u, static_cast<VkFormat>(0)));
                while (it != g_rt_views.end() && std::get<0>(it->first) == d.image) {
                    d.owner.views.push_back(it->second);
                    it = g_rt_views.erase(it);
                }
            }
            std::sort(d.owner.views.begin(), d.owner.views.end());
            d.owner.views.erase(std::unique(d.owner.views.begin(), d.owner.views.end()), d.owner.views.end());
            purge_fb_cache_views(d.owner.views);  // framebuffers first: they reference the views
            for (VkImageView v : d.owner.views) vkDestroyImageView(dev, v, nullptr);
            // Through VkContext, so the bytes leave its memory statistics too. Up to 0.1.130 the image and its
            // memory were freed here directly and "GPU memory: images" (also -[MTLDevice currentAllocatedSize])
            // only ever grew: 7.3 GiB reported with 2.3 GiB really held (log 092729).
            vk::VkAllocatedImage gone{};
            gone.image = d.image;
            gone.memory = d.owner.memory;
            gone.alloc_bytes = d.owner.alloc_bytes;
            gone.suballoc = d.owner.suballoc;
            if (d.owner.kind != 0) {
                g_img_bytes_by_kind[d.owner.kind].fetch_sub(d.owner.alloc_bytes, std::memory_order_relaxed);
                g_img_count_by_kind[d.owner.kind].fetch_sub(1, std::memory_order_relaxed);
            }
            heapmem::Placed placed = heapmem::take(heapmem::handle_of(d.image));  // before the handle can be reused
            const texmem::Placed pooled = texmem::take(heapmem::handle_of(d.image));
            g_vk->destroy_image(gone);
            heapmem::give_back(placed);
            texmem::give_back_zeroed(pooled);  // zeroed in the init batch before anything can reuse it
            g_stat_freed_images.fetch_add(1, std::memory_order_relaxed);
        }
        if (d.accel != VK_NULL_HANDLE) vkDestroyAccelerationStructureKHR(dev, d.accel, nullptr);  // before its buffer
        if (d.buf.buffer != VK_NULL_HANDLE) {
            unregister_buffer_range(d.buf.device_address, d.ticket.present);
            g_stat_freed_buffer_bytes.fetch_add(d.buf.size, std::memory_order_relaxed);
            heapmem::Placed placed = heapmem::take(heapmem::handle_of(d.buf.buffer));
            g_vk->destroy_buffer(d.buf);
            heapmem::give_back(placed);
            g_stat_freed_buffers.fetch_add(1, std::memory_order_relaxed);
        }
    }
    if (!freed_ids.empty()) {
        g_stat_recycled_slots.fetch_add(freed_ids.size(), std::memory_order_relaxed);
        std::lock_guard lock(g_release_mtx);
        g_free_tex_ids.insert(g_free_tex_ids.end(), freed_ids.begin(), freed_ids.end());
    }
}

// Does the driver keep its framebuffer compression (UBWC on Adreno) on this kind of image? Logged once per pixel format
// and usage class (storage / attachment / sampled only), from VK_EXT_image_compression_control's query. Storage usage
// is the usual reason a driver drops it; an uncompressed render target costs memory bandwidth on every pass.
void log_image_compression(VkImage img, VkFormat fmt, VkImageUsageFlags usage, VkImageAspectFlags aspect,
                           uint64_t mtl_fmt) {
    const PFN_vkGetImageSubresourceLayout2EXT get = g_vk ? g_vk->get_image_layout2() : nullptr;
    if (!get || img == VK_NULL_HANDLE) return;
    const uint32_t cls = (usage & VK_IMAGE_USAGE_STORAGE_BIT) ? 2u
                         : (usage & (VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT))
                             ? 1u : 0u;
    static std::mutex s_mtx;
    static std::unordered_set<uint64_t> s_seen;
    {
        std::lock_guard lock(s_mtx);
        if (!s_seen.insert((static_cast<uint64_t>(fmt) << 2) | cls).second) return;
    }
    VkImageCompressionPropertiesEXT cp{VK_STRUCTURE_TYPE_IMAGE_COMPRESSION_PROPERTIES_EXT};
    VkSubresourceLayout2EXT layout{VK_STRUCTURE_TYPE_SUBRESOURCE_LAYOUT_2_EXT};
    layout.pNext = &cp;
    VkImageSubresource2EXT sub{VK_STRUCTURE_TYPE_IMAGE_SUBRESOURCE_2_EXT};
    // Depth / stencil formats: one aspect per query.
    sub.imageSubresource.aspectMask = (aspect & VK_IMAGE_ASPECT_DEPTH_BIT) ? VK_IMAGE_ASPECT_DEPTH_BIT
                                      : (aspect & VK_IMAGE_ASPECT_STENCIL_BIT) ? VK_IMAGE_ASPECT_STENCIL_BIT
                                                                                : VK_IMAGE_ASPECT_COLOR_BIT;
    get(g_vk->device(), img, &sub, &layout);
    const char* what = cp.imageCompressionFlags == VK_IMAGE_COMPRESSION_DISABLED_EXT ? "NONE"
                       : (cp.imageCompressionFlags & VK_IMAGE_COMPRESSION_FIXED_RATE_EXPLICIT_EXT) ? "fixed-rate"
                       : (cp.imageCompressionFlags & VK_IMAGE_COMPRESSION_FIXED_RATE_DEFAULT_EXT) ? "fixed-rate"
                                                                                                    : "default (lossless)";
    static const char* const kCls[] = {"sampled only", "attachment", "storage"};
    if (cp.imageCompressionFlags == VK_IMAGE_COMPRESSION_DISABLED_EXT && cls != 0) {
        CYP_LOGW(kTag, "Image compression: %s (VkFormat %d), %s, usage 0x%x: NONE - the driver keeps it uncompressed",
                 mtl_pixel_format_name(mtl_fmt), static_cast<int>(fmt), kCls[cls], static_cast<unsigned>(usage));
    } else {
        CYP_LOGI(kTag, "Image compression: %s (VkFormat %d), %s, usage 0x%x: %s (flags 0x%x)",
                 mtl_pixel_format_name(mtl_fmt), static_cast<int>(fmt), kCls[cls], static_cast<unsigned>(usage), what,
                 static_cast<unsigned>(cp.imageCompressionFlags));
    }
}

void vk_format_block_info(VkFormat fmt, uint32_t& out_block_bytes, uint32_t& out_block_dim) {
    out_block_dim = 1;
    // Covers every VkFormat the MTLPixelFormat table maps to (16-bit and integer formats used to fall into the
    // 4-byte default, giving wrong row pitches for their blits). Depth/stencil sizes are per copied aspect.
    switch (fmt) {
        case VK_FORMAT_R8_UNORM: case VK_FORMAT_R8_SNORM: case VK_FORMAT_R8_UINT: case VK_FORMAT_R8_SINT:
        case VK_FORMAT_R8_SRGB: case VK_FORMAT_S8_UINT:
            out_block_bytes = 1; return;
        case VK_FORMAT_R8G8_UNORM: case VK_FORMAT_R8G8_SNORM: case VK_FORMAT_R8G8_UINT: case VK_FORMAT_R8G8_SINT:
        case VK_FORMAT_R8G8_SRGB:
        case VK_FORMAT_R16_UNORM: case VK_FORMAT_R16_SNORM: case VK_FORMAT_R16_UINT: case VK_FORMAT_R16_SINT:
        case VK_FORMAT_R16_SFLOAT: case VK_FORMAT_D16_UNORM:
            out_block_bytes = 2; return;
        case VK_FORMAT_R8G8B8A8_UNORM: case VK_FORMAT_R8G8B8A8_SNORM: case VK_FORMAT_R8G8B8A8_UINT:
        case VK_FORMAT_R8G8B8A8_SINT: case VK_FORMAT_R8G8B8A8_SRGB:
        case VK_FORMAT_B8G8R8A8_UNORM: case VK_FORMAT_B8G8R8A8_SRGB:
        case VK_FORMAT_A2B10G10R10_UNORM_PACK32: case VK_FORMAT_A2B10G10R10_UINT_PACK32:
        case VK_FORMAT_A2R10G10B10_UNORM_PACK32:
        case VK_FORMAT_B10G11R11_UFLOAT_PACK32: case VK_FORMAT_E5B9G9R9_UFLOAT_PACK32:
        case VK_FORMAT_R16G16_UNORM: case VK_FORMAT_R16G16_SNORM: case VK_FORMAT_R16G16_UINT:
        case VK_FORMAT_R16G16_SINT: case VK_FORMAT_R16G16_SFLOAT:
        case VK_FORMAT_R32_UINT: case VK_FORMAT_R32_SINT: case VK_FORMAT_R32_SFLOAT:
        case VK_FORMAT_D32_SFLOAT: case VK_FORMAT_D24_UNORM_S8_UINT: case VK_FORMAT_D32_SFLOAT_S8_UINT:
            out_block_bytes = 4; return;
        case VK_FORMAT_R16G16B16A16_UNORM: case VK_FORMAT_R16G16B16A16_SNORM: case VK_FORMAT_R16G16B16A16_UINT:
        case VK_FORMAT_R16G16B16A16_SINT: case VK_FORMAT_R16G16B16A16_SFLOAT:
        case VK_FORMAT_R32G32_UINT: case VK_FORMAT_R32G32_SINT: case VK_FORMAT_R32G32_SFLOAT:
            out_block_bytes = 8; return;
        case VK_FORMAT_R32G32B32A32_UINT: case VK_FORMAT_R32G32B32A32_SINT: case VK_FORMAT_R32G32B32A32_SFLOAT:
            out_block_bytes = 16; return;
        case VK_FORMAT_BC1_RGBA_UNORM_BLOCK: case VK_FORMAT_BC1_RGBA_SRGB_BLOCK:
        case VK_FORMAT_BC4_UNORM_BLOCK: case VK_FORMAT_BC4_SNORM_BLOCK:
            out_block_dim = 4; out_block_bytes = 8; return;
        case VK_FORMAT_BC2_UNORM_BLOCK: case VK_FORMAT_BC2_SRGB_BLOCK:
        case VK_FORMAT_BC3_UNORM_BLOCK: case VK_FORMAT_BC3_SRGB_BLOCK:
        case VK_FORMAT_BC5_UNORM_BLOCK: case VK_FORMAT_BC5_SNORM_BLOCK:
        case VK_FORMAT_BC6H_UFLOAT_BLOCK: case VK_FORMAT_BC6H_SFLOAT_BLOCK:
        case VK_FORMAT_BC7_UNORM_BLOCK: case VK_FORMAT_BC7_SRGB_BLOCK:
            out_block_dim = 4; out_block_bytes = 16; return;
        default: {
            static std::atomic<uint32_t> s_warn{0};
            if (s_warn.fetch_add(1, std::memory_order_relaxed) < 8) {
                CYP_LOGW(kTag, "vk_format_block_info: VkFormat %d not in the table, assuming 4 bytes/texel",
                         static_cast<int>(fmt));
            }
            out_block_bytes = 4; return;
        }
    }
}

// --- ObjC Method IMPs ---

void* mtl_create_system_default_device() {
    if (!g_default_device && g_cls_device) {
        g_default_device = static_cast<CypMTLDevice*>(objc::alloc_object(g_cls_device, sizeof(CypMTLDevice)));
    }
    return g_default_device;
}

void* dev_new_command_queue(CypMTLDevice*, objc::SEL) {
    return objc::alloc_object(g_cls_queue, sizeof(CypMTLCommandQueue));
}

bool dev_supports_family(CypMTLDevice*, objc::SEL, int64_t family) {
    // Support Mac2 (2002), Common1..3 (3001..3003), Apple1..7 (1001..1007); reject Metal3 (5001) / Apple8+
    bool ok = (family >= 1001 && family <= 1007) || (family >= 2001 && family <= 2002) ||
              (family >= 3001 && family <= 3003);
    CYP_LOGI(kTag, "MTLDevice supportsFamily:%lld -> %d", static_cast<long long>(family), ok ? 1 : 0);
    return ok;
}

extern "C" uint64_t darwin_reported_memory_override();  // darwin_sysctl_env.cpp: launcher's "memory the game sees"
extern "C" void darwin_large_malloc_stats(uint64_t* count, uint64_t* bytes);  // darwin_crt.cpp: zero-filled mallocs
extern "C" void darwin_log_memory_owners();  // darwin_memory.cpp: "Memory by owner" line from /proc/self/smaps

uint64_t dev_max_working_set(CypMTLDevice*, objc::SEL) {
    g_stat_q_working_set.fetch_add(1, std::memory_order_relaxed);  // "Memory queries" line (M5)
    constexpr uint64_t kCap = 3ULL * 1024 * 1024 * 1024;  // 3 GiB cap so heaps stay <= 850 MiB (< Adreno 1 GiB maxAlloc)
    // With a reduced machine size the GPU share shrinks with it (3/8 of it, as 3 GiB is of an 8 GiB machine); the same
    // rule for a phone with less RAM than that (a 6 GB phone gets ~2.1 GiB; 12 GB phones keep the 3 GiB cap).
    if (const uint64_t forced = darwin_reported_memory_override()) return std::min(kCap, forced / 8 * 3);
    if (const uint64_t ram = device::info().ram_bytes) return std::min(kCap, ram / 8 * 3);
    return kCap;
}

bool dev_has_unified_memory(CypMTLDevice*, objc::SEL) {
    return true;
}

// -[MTLDevice supportsRaytracing]: only on a Vulkan device created with ray queries (docs/raytracing.md).
bool dev_supports_raytracing(CypMTLDevice*, objc::SEL) {
    return g_vk && g_vk->supports_ray_query();
}

// "Apple M2 (CyPort-Android <GPU>)": an Apple chip name the game knows, with the phone's GPU from the Vulkan device
// (device_info.cpp: "Adreno 825" for "Adreno (TM) 825"). The game allows ray tracing only when the device name has
// neither "M1" nor "M2" in it (the chips without ray tracing hardware; disassembly in docs/raytracing.md, section 3):
// with ray queries on the name says M3, and an "M1" / "M2" inside the GPU name is split so it cannot match.
std::string device_name_text(bool rt) {
    std::string gpu = device::gpu_label();
    if (gpu.empty()) gpu = "GPU";
    for (const char* bad : {"M1", "M2"}) {
        for (size_t p = gpu.find(bad); p != std::string::npos; p = gpu.find(bad, p + 2)) gpu.insert(p + 1, "-");
    }
    return std::string(rt ? "Apple M3" : "Apple M2") + " (CyPort-Android " + gpu + ")";
}

void* dev_name(CypMTLDevice*, objc::SEL) {
    auto* cls = objc::lookup_class("NSString");
    const bool rt = dev_supports_raytracing(nullptr, nullptr);
    static const std::string s_plain = device_name_text(false);
    static const std::string s_rt = device_name_text(true);
    return objc::cyp_objc_msgSend(cls, objc::register_selector("stringWithUTF8String:"),
                                  rt ? s_rt.c_str() : s_plain.c_str());
}
// A stable id from the GPU model (0x1000825 for the Adreno 825, as before).
uint64_t dev_registry_id(CypMTLDevice*, objc::SEL) { return 0x1000000ULL | device::gpu_model_code(); }
// -[MTLDevice currentAllocatedSize]: what the device holds for this process. Until 0.1.104 this said 0, so an engine
// that compares it with recommendedMaxWorkingSetSize always saw an empty GPU and had no reason to trim.
uint64_t dev_cur_alloc(CypMTLDevice*, objc::SEL) {
    g_stat_q_cur_alloc.fetch_add(1, std::memory_order_relaxed);  // "Memory queries" line (M5)
    if (!g_vk) return 0;
    return g_vk->memory_stats().device_total();  // resources + the GPU allocator's free block space (M1)
}
// MTLDevice limits from the Vulkan device instead of the Adreno 825's values: never above what Apple GPUs report
// (the game is tuned for those: 1 GiB buffers here, 32 KiB threadgroup memory, 1024 threads), lower where the GPU
// is smaller (Adreno 6xx low tier: 16 KiB shared memory; maxComputeWorkgroupSubgroups * 64 with the wave pinned).
struct MtlDeviceLimits {
    uint64_t max_buffer = 1024ULL * 1024 * 1024;
    uint64_t tg_mem = 32768;
    MTLSize threads_tg{1024, 1024, 64};
};
const MtlDeviceLimits& mtl_device_limits() {
    static const MtlDeviceLimits lim = [] {
        MtlDeviceLimits l;
        if (!g_vk || g_vk->physical_device() == VK_NULL_HANDLE) return l;
        VkPhysicalDeviceMaintenance3Properties m3{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_3_PROPERTIES};
        VkPhysicalDeviceProperties2 p2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
        p2.pNext = &m3;
        vkGetPhysicalDeviceProperties2(g_vk->physical_device(), &p2);
        const VkPhysicalDeviceLimits& vl = p2.properties.limits;
        if (m3.maxMemoryAllocationSize) l.max_buffer = std::min<uint64_t>(l.max_buffer, m3.maxMemoryAllocationSize);
        if (vl.maxComputeSharedMemorySize) l.tg_mem = std::min<uint64_t>(l.tg_mem, vl.maxComputeSharedMemorySize);
        uint64_t inv = std::min<uint64_t>(1024, vl.maxComputeWorkGroupInvocations ? vl.maxComputeWorkGroupInvocations
                                                                                  : 1024);
        if (const uint32_t w64 = g_vk->wave64_max_invocations()) inv = std::min<uint64_t>(inv, w64);
        l.threads_tg.width = std::min<uint64_t>(inv, vl.maxComputeWorkGroupSize[0]);
        l.threads_tg.height = std::min<uint64_t>(inv, vl.maxComputeWorkGroupSize[1]);
        l.threads_tg.depth = std::min<uint64_t>(std::min<uint64_t>(64, inv), vl.maxComputeWorkGroupSize[2]);
        CYP_LOGI(kTag, "MTLDevice limits from the GPU: maxBufferLength %llu MiB, maxThreadgroupMemoryLength %llu, "
                 "maxThreadsPerThreadgroup %llux%llux%llu (maxMemoryAllocationSize %llu MiB, shared memory %u, "
                 "invocations %u)", static_cast<unsigned long long>(l.max_buffer >> 20),
                 static_cast<unsigned long long>(l.tg_mem), static_cast<unsigned long long>(l.threads_tg.width),
                 static_cast<unsigned long long>(l.threads_tg.height),
                 static_cast<unsigned long long>(l.threads_tg.depth),
                 static_cast<unsigned long long>(m3.maxMemoryAllocationSize >> 20), vl.maxComputeSharedMemorySize,
                 vl.maxComputeWorkGroupInvocations);
        return l;
    }();
    return lim;
}
uint64_t dev_max_buf_len(CypMTLDevice*, objc::SEL) { return mtl_device_limits().max_buffer; }
uint64_t dev_max_tg_mem(CypMTLDevice*, objc::SEL) { return mtl_device_limits().tg_mem; }
MTLSize dev_max_threads_tg(CypMTLDevice*, objc::SEL) { return mtl_device_limits().threads_tg; }
bool dev_ret_false(CypMTLDevice*, objc::SEL) { return false; }
bool dev_ret_true(CypMTLDevice*, objc::SEL) { return true; }
uint64_t dev_arg_buf_tier(CypMTLDevice*, objc::SEL) { return 1; }  // Tier 2 = 1
uint64_t dev_max_arg_samplers(CypMTLDevice*, objc::SEL) { return 64; }
uint64_t dev_rw_tex_tier(CypMTLDevice*, objc::SEL) { return 1; }
bool dev_supports_sample_count(CypMTLDevice*, objc::SEL, uint64_t sc) {
    return sc == 1 || sc == 2 || sc == 4;
}
bool dev_supports_feature_set(CypMTLDevice*, objc::SEL, uint64_t) { return true; }
uint64_t dev_min_align(CypMTLDevice*, objc::SEL, uint64_t) { return 256; }
void* dev_new_command_queue_max(CypMTLDevice* self, objc::SEL sel, uint64_t) {
    return dev_new_command_queue(self, sel);
}

void* mtl_copy_all_devices() {
    CYP_LOGI(kTag, "MTLCopyAllDevices() called");
    void* dev = mtl_create_system_default_device();
    auto* arr_cls = objc::lookup_class("NSMutableArray");
    void* arr = objc::cyp_objc_msgSend(arr_cls, objc::register_selector("array"));
    if (arr && dev) {
        objc::cyp_objc_msgSend(arr, objc::register_selector("addObject:"), dev);
    }
    return arr;
}

void* mtl_copy_all_devices_obs(void** observer, void*) {
    if (observer) *observer = reinterpret_cast<void*>(1);
    return mtl_copy_all_devices();
}

// Private buffers at least this large are zeroed by the GPU (init batch) instead of a CPU memset through the
// uncached mapping: the game never touches Private contents from the CPU, and the creating thread (often a
// streaming thread) no longer writes megabytes of zeros.
constexpr uint64_t kGpuZeroMinBytes = 1ULL << 20;

// Buffers at least this large name their callers in the game (label + a "Large buffer" log line).
constexpr uint64_t kBigBufferCallerBytes = 8ULL << 20;
// The game's own return addresses on the current stack, innermost first (up to 6), found by walking the frame-pointer
// chain (the Apple arm64 ABI keeps frame records; so does the NDK's arm64 code). The game is mapped at its link
// address (slide 0), so the numbers match the binary and work/cp2077_export_labels.tsv.
std::string game_callers() {
    constexpr uintptr_t kGameLo = 0x100000000ULL, kGameHi = 0x100000000ULL + (256ULL << 20);
    std::string out;
    auto fp = reinterpret_cast<uintptr_t>(__builtin_frame_address(0));
    int found = 0;
    for (int depth = 0; depth < 40 && fp != 0 && found < 6; ++depth) {
        if (fp & 0xF) break;
        const auto* rec = reinterpret_cast<const uintptr_t*>(fp);
        const uintptr_t next = rec[0];
        const uintptr_t lr = rec[1] & 0x0000FFFFFFFFFFFFULL;  // no pointer authentication in this build, mask anyway
        if (lr >= kGameLo && lr < kGameHi) {
            char one[24];
            std::snprintf(one, sizeof(one), "%s0x%llx", found ? "<" : "", static_cast<unsigned long long>(lr - 4));
            out += one;
            ++found;
        }
        if (next <= fp || next - fp > (4ULL << 20)) break;  // frames go up the stack, a few MiB at most
        fp = next;
    }
    return found ? out : "?";
}

// `zero_from`: bytes below it are written by the caller right after creation (newBufferWithBytes:), so only the
// rest needs zeroing.
CypMTLBuffer* new_mtl_buffer(CypMTLDevice* dev, uint64_t len, uint64_t opts, uint64_t zero_from) {
    auto* buf = static_cast<CypMTLBuffer*>(objc::alloc_object(g_cls_buffer, sizeof(CypMTLBuffer)));
    buf->device = dev;
    buf->options = opts;
    const uint32_t storage = static_cast<uint32_t>((opts >> 4) & 0xF);  // MTLResourceStorageModeShift = 4
    const uint32_t wc = (opts & 0xF) == 1 ? 1u : 0u;                     // MTLResourceCPUCacheModeWriteCombined
    if (storage < 4) {
        g_stat_buf_opt_n[storage][wc].fetch_add(1, std::memory_order_relaxed);
        g_stat_buf_opt_bytes[storage][wc].fetch_add(len, std::memory_order_relaxed);
    }
    if (g_vk && g_vk->device() != VK_NULL_HANDLE) {
        // Shared / Managed with the default cache mode is the game's request for memory its CPU code reads at full
        // speed (ordinary cached memory on a Mac); where it only writes it asks for WriteCombined itself (5 buffers
        // against 431 default ones in log 225127). Up to 0.1.127 every buffer took the first host-visible type,
        // which on Turnip is write-combined, so each CPU read of such a buffer went to RAM past the caches. The
        // cached type asked for here is also coherent (no flush / invalidate calls); a driver without one gets the
        // old type back (create_buffer's fallback). "Memory types" in the log says which types exist. An A/B run of
        // 0.1.128 showed no measurable difference in frame time either way (docs/optimization-audit-3.md); the cached
        // type stays because it is what the game asked for.
        //
        // Private (phase 3 M2): device-local memory without a host mapping. The game never reads or writes Private
        // contents from the CPU (-contents of a Private buffer: 0 calls in log 010740), Metal returns nil for it, and
        // the mapping cost a vkMapMemory per buffer plus address space. newBufferWithBytes: (zero_from != 0) keeps a
        // mapping for its copy. The memory type is usually the same one (Turnip has no device-local-only type), so
        // the rare CPU reader in the runtime maps it on demand (VkContext::map_lazily).
        const bool host_access = storage != 2 || zero_from != 0 || g_legacy_private_mapped.load(std::memory_order_relaxed);
        VkMemoryPropertyFlags mem = host_access
                                        ? VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT
                                        : VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
        if (storage <= 1 && wc == 0) mem |= VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
        // From -[MTLHeap newBuffer...]: placed in the heap's memory (heapmem).
        const vk::MemoryPlacer placer{&heapmem::place, &heapmem::cancel, const_cast<void*>(heapmem::t_heap)};
        heapmem::t_over_alias = false;
        g_vk->create_buffer(
            len,
            VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT |
                VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
            mem,
            buf->vk_buf,
            heapmem::t_heap ? &placer : nullptr);
        // Metal: "newBufferWithLength:options: ... contents initialized to zero". Games rely on it for
        // counters / light lists; a reused Vulkan allocation may hold stale data. Not over a heap resource made
        // aliasable but still alive: the clear would land before GPU work that still uses it (heapmem).
        // An unmapped (Private, M2) buffer is zeroed on the GPU whatever its size.
        const bool gpu_zero = zero_from == 0 && buf->vk_buf.buffer != VK_NULL_HANDLE &&
                              (!buf->vk_buf.mapped || (storage == 2 && len >= kGpuZeroMinBytes));
        if ((buf->vk_buf.mapped || gpu_zero) && len > zero_from && !heapmem::t_over_alias) {
            if (gpu_zero) {
                // Ordered before every later submission by the init batch (see flush_init_locked). The buffer is not
                // published yet: the init batch's own lock is all it needs (g_vk_cmd_mtx exclusively until 2026-11-30).
                LegacyExclusive legacy(kExBufferZero);
                std::lock_guard init_lock(g_init_mtx);
                vkCmdFillBuffer(init_cmd_locked(), buf->vk_buf.buffer, 0, VK_WHOLE_SIZE, 0);
                g_stat_buf_gpu_zeroed.fetch_add(1, std::memory_order_relaxed);
            } else {
                std::memset(static_cast<uint8_t*>(buf->vk_buf.mapped) + zero_from, 0,
                            static_cast<size_t>(len - zero_from));
            }
        }
        std::string label = "MTLBuffer(len=" + std::to_string(len) + ")";
        if (len >= kBigBufferCallerBytes) {
            // Who in the game asks for this much (docs/memory-8gb.md): the game's return addresses on this stack.
            label += " from " + game_callers();
            CYP_LOGI(kTag, "Large buffer: %.1f MiB, storage mode %u%s, %s", static_cast<double>(len) / (1 << 20),
                     storage, wc ? " write-combined" : "", label.c_str());
        }
        register_buffer_range(buf->vk_buf.device_address, buf->vk_buf.size, std::move(label), buf->vk_buf.mapped,
                              &buf->vk_buf);
        objc::set_object_dtor(buf, &mtl_buffer_dtor);  // freed (deferred) when the game releases it
        if (buf->vk_buf.buffer != VK_NULL_HANDLE) {
            g_stat_new_buffers.fetch_add(1, std::memory_order_relaxed);
            g_stat_new_buffer_bytes.fetch_add(buf->vk_buf.size, std::memory_order_relaxed);
        }
    }
    return buf;
}

void* dev_new_buffer_len(CypMTLDevice* dev, objc::SEL, uint64_t len, uint64_t opts) {
    return new_mtl_buffer(dev, len, opts, 0);
}

void* dev_new_buffer_bytes(CypMTLDevice* self, objc::SEL, const void* bytes, uint64_t len, uint64_t opts) {
    auto* buf = new_mtl_buffer(self, len, opts, bytes ? len : 0);  // the copy below covers [0, len)
    if (buf && buf->vk_buf.mapped && bytes && len > 0) {
        std::memcpy(buf->vk_buf.mapped, bytes, static_cast<size_t>(len));
    }
    return buf;
}

void* buf_contents(CypMTLBuffer* self, objc::SEL) {
    if (!self) return nullptr;
    if (((self->options >> 4) & 0xF) == 2) {
        // Private: Metal returns nil (M2); the legacy switch returns the mapping as up to 0.1.226.
        const bool legacy = g_legacy_private_mapped.load(std::memory_order_relaxed);
        const uint64_t n = g_stat_q_private_contents.fetch_add(1, std::memory_order_relaxed) + 1;
        if (n <= 8 || (n & (n - 1)) == 0) {
            CYP_LOGW(kTag, "contents of a Private MTLBuffer #%llu (len=%llu, gpu 0x%llx, thread %d, caller %p): "
                     "returns %s", static_cast<unsigned long long>(n),
                     static_cast<unsigned long long>(self->vk_buf.size),
                     static_cast<unsigned long long>(self->vk_buf.device_address), static_cast<int>(gettid()),
                     __builtin_return_address(0), legacy ? "its mapping (legacy_private_mapped)" : "nil, as Metal");
        }
        if (!legacy) return nullptr;
    }
    return self->vk_buf.mapped;
}
uint64_t buf_length(CypMTLBuffer* self, objc::SEL) {
    return self ? self->vk_buf.size : 0;
}
// -[MTLResource allocatedSize]: the memory behind the buffer (its VkMemoryRequirements size), not its length.
uint64_t buf_allocated_size(CypMTLBuffer* self, objc::SEL) {
    if (!self) return 0;
    return self->vk_buf.alloc_bytes ? self->vk_buf.alloc_bytes : self->vk_buf.size;
}
uint64_t buf_gpu_address(CypMTLBuffer* self, objc::SEL) {
    return self ? self->vk_buf.device_address : 0;
}
void buf_did_modify(CypMTLBuffer*, objc::SEL, NSRange) {}

#include "metal_runtime_mem_texture_api.inl"
