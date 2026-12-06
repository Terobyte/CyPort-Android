// objc::alloc_object() returns calloc()'d memory, so C++ default member initializers of the wrapper
// structs never run (e.g. MTLRenderPipelineColorAttachmentDescriptor.writeMask stayed 0 and
// MTLRenderPipelineDescriptor.rasterizationEnabled stayed false -> nothing was ever rasterized).
// Default-construct T in place while preserving the ObjC header (isa).
template <typename T>
T* construct_defaults(T* self) {
    static_assert(std::is_base_of_v<objc::ObjcObject, T>);
    if (!self) return nullptr;
    const objc::ObjcObject hdr = *static_cast<objc::ObjcObject*>(self);
    new (self) T();
    *static_cast<objc::ObjcObject*>(self) = hdr;
    return self;
}

template <typename T>
T* alloc_with_defaults(objc::ObjcClass* cls) {
    return construct_defaults(static_cast<T*>(objc::alloc_object(cls, sizeof(T))));
}

// `init` for host-implemented descriptor classes: Metal defaults == our struct defaults.
template <typename T>
objc::IMP default_init_imp() {
    return reinterpret_cast<objc::IMP>(+[](T* self, objc::SEL) -> void* { return construct_defaults(self); });
}

// MTLColorWriteMask (R=8, G=4, B=2, A=1) -> VkColorComponentFlags (R=1, G=2, B=4, A=8).
VkColorComponentFlags mtl_write_mask_to_vk(uint64_t m) {
    VkColorComponentFlags out = 0;
    if (m & 0x8) out |= VK_COLOR_COMPONENT_R_BIT;
    if (m & 0x4) out |= VK_COLOR_COMPONENT_G_BIT;
    if (m & 0x2) out |= VK_COLOR_COMPONENT_B_BIT;
    if (m & 0x1) out |= VK_COLOR_COMPONENT_A_BIT;
    return out;
}

// --- Texture & TextureDescriptor ---
void* texdesc_2d(objc::ObjcClass*, objc::SEL, uint64_t fmt, uint64_t w, uint64_t h, bool mipmapped) {
    auto* d = alloc_with_defaults<CypMTLTextureDescriptor>(g_cls_tex_desc);
    d->texture_type = 2;
    d->pixel_format = fmt;
    d->width = w;
    d->height = h;
    d->depth = 1;
    d->mipmap_level_count = mipmapped ? 4 : 1;
    d->array_length = 1;
    d->sample_count = 1;
    d->usage = 1;
    d->allow_gpu_opt = true;
    return d;
}
void* texdesc_cube(objc::ObjcClass*, objc::SEL, uint64_t fmt, uint64_t size, bool mipmapped) {
    auto* d = static_cast<CypMTLTextureDescriptor*>(texdesc_2d(nullptr, nullptr, fmt, size, size, mipmapped));
    d->texture_type = 5;  // Cube
    return d;
}
void* texdesc_buf(objc::ObjcClass*, objc::SEL, uint64_t fmt, uint64_t width, uint64_t opts, uint64_t usage) {
    auto* d = static_cast<CypMTLTextureDescriptor*>(texdesc_2d(nullptr, nullptr, fmt, width, 1, false));
    d->texture_type = 9;  // TextureBuffer
    d->resource_options = opts;
    d->usage = usage;
    return d;
}
void texdesc_set_usage(CypMTLTextureDescriptor* d, objc::SEL, uint64_t u) { if (d) d->usage = u; }

// [MTLBuffer newTextureWithDescriptor:offset:bytesPerRow:] sets this around dev_new_texture() so a
// texture buffer aliases the given buffer memory instead of owning its own.
thread_local CypMTLBuffer* t_tbuf_backing = nullptr;
thread_local uint64_t t_tbuf_backing_off = 0;

void* dev_new_texture(CypMTLDevice* dev, objc::SEL, CypMTLTextureDescriptor* desc) {
    auto* tex = static_cast<CypMTLTexture*>(objc::alloc_object(g_cls_texture, sizeof(CypMTLTexture)));
    tex->device = dev;
    tex->gpu_id = alloc_texture_id();
    objc::set_object_dtor(tex, &mtl_texture_dtor);  // acts only on what own_mask marks as owned
    if (!desc) return tex;
    tex->mtl_pixel_format = desc->pixel_format;
    tex->texture_type = desc->texture_type;
    tex->width = desc->width ? desc->width : 1;
    tex->height = desc->height ? desc->height : 1;
    tex->depth = desc->depth ? desc->depth : 1;
    tex->mipmap_level_count = desc->mipmap_level_count ? desc->mipmap_level_count : 1;
    tex->array_length = desc->array_length ? desc->array_length : 1;
    tex->sample_count = desc->sample_count ? desc->sample_count : 1;
    tex->resource_options = desc->resource_options;
    tex->usage = desc->usage;
    if (((desc->resource_options >> 4) & 0xF) == 3) {
        // MTLStorageModeMemoryless: on Apple's tile GPUs the texture lives only in tile memory. The Vulkan twin is a
        // TRANSIENT_ATTACHMENT image in LAZILY_ALLOCATED memory (Turnip lists such a type), which saves its memory
        // but forbids copies and clears outside a render pass. Store actions are already DONT_CARE for these, so
        // only memory is at stake. Counted first: whether the game creates them at all (docs/performance.md).
        static std::atomic<uint32_t> s_memoryless{0};
        static std::atomic<uint64_t> s_memoryless_bytes{0};
        const uint32_t n = s_memoryless.fetch_add(1, std::memory_order_relaxed) + 1;
        const uint64_t sz = static_cast<uint64_t>(tex->width) * tex->height * tex->array_length *
                            std::max<uint64_t>(1, tex->sample_count) * 4;
        const uint64_t bytes = s_memoryless_bytes.fetch_add(sz, std::memory_order_relaxed) + sz;
        if (n <= 8 || (n & (n - 1)) == 0) {
            CYP_LOGI(kTag, "Memoryless texture #%u: %s %llux%llu x%llu samples %llu usage=0x%llx (all so far ~%.1f MiB "
                     "at 4 B/px); created as an ordinary image", n, mtl_pixel_format_name(desc->pixel_format),
                     static_cast<unsigned long long>(tex->width), static_cast<unsigned long long>(tex->height),
                     static_cast<unsigned long long>(tex->array_length),
                     static_cast<unsigned long long>(tex->sample_count), static_cast<unsigned long long>(desc->usage),
                     static_cast<double>(bytes) / (1024.0 * 1024.0));
        }
    }
    // MTLTextureUsage: 0x1 ShaderRead, 0x2 ShaderWrite, 0x4 RenderTarget (0 = unknown -> treat as read).
    audit_format_use(desc->pixel_format,
                     ((desc->usage & 0x1) || desc->usage == 0 ? 1u : 0u) | ((desc->usage & 0x2) ? 2u : 0u) |
                         ((desc->usage & 0x4) ? 4u : 0u),
                     desc->texture_type == 9 ? "newTexture(buffer)" : "newTexture");
    if (desc->texture_type == 9 /* TextureBuffer */) {
        // 1D element array: shaders access the memory directly (texture-buffer table), no VkImage
        // (widths routinely exceed maxImageDimension2D).
        if (!g_vk || g_vk->device() == VK_NULL_HANDLE) return tex;
        const uint32_t bpp = std::max<uint32_t>(1, texture_buffer_layout(desc->pixel_format).first);
        CypMTLBuffer* backing = t_tbuf_backing;
        uint64_t off = t_tbuf_backing_off;
        if (!backing) {
            backing = static_cast<CypMTLBuffer*>(dev_new_buffer_len(dev, nullptr, std::max<uint64_t>(16, tex->width * bpp),
                                                                    desc->resource_options));
            off = 0;
        } else {
            objc::retain_object(backing);
        }
        // The slot (gpu_id) returns to the free list when the game releases the texture: reset_bindless_slot clears
        // its texture-buffer table entry once the GPU is done with it. Until 0.1.214 neither the slot nor the backing
        // buffer was ever released (slots up to 15629 in log 212611).
        tex->own_mask |= kTexOwnSlot;
        note_slot_live(tex);
        if (backing && backing->vk_buf.device_address && off < backing->vk_buf.size) {
            // The texture uses the buffer's memory: it keeps the buffer alive (Metal's texture.buffer is a strong
            // reference) and drops it in mtl_texture_dtor.
            tex->tbuf_backing = backing;
            tex->own_mask |= kTexOwnTbufBacking;
            tex->tbuf_vk = backing->vk_buf.buffer;
            tex->tbuf_vk_off = off;
            register_texture_buffer(tex, backing->vk_buf.device_address + off,
                                    backing->vk_buf.mapped ? static_cast<uint8_t*>(backing->vk_buf.mapped) + off : nullptr,
                                    backing->vk_buf.size - off);
        } else {
            CYP_LOGW(kTag, "Texture buffer (%s x%llu) has no backing memory (buffer %p, offset %llu)",
                     mtl_pixel_format_name(desc->pixel_format), static_cast<unsigned long long>(tex->width),
                     static_cast<void*>(backing), static_cast<unsigned long long>(off));
            if (backing) objc::release_object(backing);
        }
        return tex;
    }
    if (tex->sample_count > 1) {
        static std::atomic<uint32_t> s_msaa{0};
        if (s_msaa.fetch_add(1, std::memory_order_relaxed) < 5) {
            CYP_LOGW(kTag, "MSAA texture (%s, %llu samples) created single-sampled: multisampling not implemented",
                     mtl_pixel_format_name(desc->pixel_format), static_cast<unsigned long long>(tex->sample_count));
        }
    }
    if (g_vk && g_vk->device() != VK_NULL_HANDLE) {
        VkFormat vk_fmt = mtl_pixel_format_to_vk(desc->pixel_format);
        bool is_depth = vk_format_is_depth(vk_fmt);
        VkImageUsageFlags u = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
        // Attachment usage wherever the format can be an attachment, whatever MTLTextureUsage says: Apple GPUs often
        // render into textures created without RenderTarget (0x4), and only Metal validation rejects it (render passes
        // log such textures once per format and usage, see cb_render_encoder_impl). Until 0.1.214 it was set for every
        // format, BC ones included, which is invalid usage.
        {
            const VkFormatFeatureFlags feat = vk_format_features(vk_fmt);
            const VkFormatFeatureFlags need =
                is_depth ? VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT : VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT;
            if (feat & need) {
                u |= is_depth ? VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT : VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
            } else if (desc->usage & 0x4) {
                static std::mutex s_mtx;
                static std::unordered_set<uint64_t> s_warned;
                std::lock_guard lock(s_mtx);
                if (s_warned.insert(desc->pixel_format).second) {
                    CYP_LOGW(kTag, "RenderTarget texture %s(%llu) %llux%llu usage=0x%llx: VkFormat %d is not a %s "
                             "attachment format on this device; created without attachment usage, passes into it are "
                             "skipped", mtl_pixel_format_name(desc->pixel_format),
                             static_cast<unsigned long long>(desc->pixel_format), static_cast<unsigned long long>(tex->width),
                             static_cast<unsigned long long>(tex->height), static_cast<unsigned long long>(desc->usage),
                             static_cast<int>(vk_fmt), is_depth ? "depth/stencil" : "color");
                }
            }
        }
        VkImageAspectFlags view_aspect = !is_depth ? VK_IMAGE_ASPECT_COLOR_BIT
                                         : (vk_fmt == VK_FORMAT_S8_UINT ? VK_IMAGE_ASPECT_STENCIL_BIT : VK_IMAGE_ASPECT_DEPTH_BIT);
        VkImageAspectFlags bar_aspect = view_aspect;
        if (vk_fmt == VK_FORMAT_D24_UNORM_S8_UINT || vk_fmt == VK_FORMAT_D32_SFLOAT_S8_UINT) {
            bar_aspect |= VK_IMAGE_ASPECT_STENCIL_BIT;
        }
        uint32_t layers = static_cast<uint32_t>(tex->array_length);
        // MTLTextureType: 5 = Cube (arrayLength 1), 6 = CubeArray (arrayLength = cube count), 7 = 3D.
        const bool cube_type = tex->texture_type == 5 || tex->texture_type == 6;
        const bool is_cube = cube_type && tex->width == tex->height;
        const bool is_3d = tex->texture_type == 7 && tex->depth > 1;
        if (cube_type) layers = std::max(layers, 1u) * 6u;
        if (tex->texture_type == 7 && !is_3d) {
            CYP_LOGW(kTag, "3D texture with depth 1 (%llux%llu fmt=%llu) created as 2D; 3D sampling will miss it",
                     static_cast<unsigned long long>(tex->width), static_cast<unsigned long long>(tex->height),
                     static_cast<unsigned long long>(tex->mtl_pixel_format));
        }
        // MTLTextureUsageShaderWrite (0x2): also usable as a storage image from shaders
        // (2D/2D-array -> binding 2, 3D -> binding 5).
        // sRGB color images: MUTABLE_FORMAT so UNORM views (newTextureViewWithPixelFormat:) work, and
        // shader writes go through a UNORM storage view (sRGB formats have no STORAGE_IMAGE support), which
        // needs EXTENDED_USAGE on the image and STORAGE-less usage on every sRGB view.
        const VkFormat unorm_fmt = srgb_to_unorm(vk_fmt);
        const bool srgb = unorm_fmt != vk_fmt && !is_depth;
        const VkFormat storage_fmt = srgb ? unorm_fmt : vk_fmt;
        // 0x2 ShaderWrite, 0x20 ShaderAtomic (image atomics also go through the storage descriptor).
        bool want_storage = (desc->usage & 0x22) && !is_depth && tex->sample_count <= 1 &&
                            format_supports_storage(storage_fmt);
        VkImageCreateFlags img_flags = is_cube ? VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT : 0u;
        // Both members of an sRGB / UNORM pair: Metal views between them without MTLTextureUsagePixelFormatView. Until
        // 0.1.214 only sRGB images were MUTABLE_FORMAT, so an sRGB view of a UNORM image kept the image format and
        // was read without sRGB decoding ("Texture view format 43 differs from image format 37" in log 212611). The
        // two-entry format list (create_image) keeps UBWC on Turnip. A shader-writable UNORM image needs no
        // EXTENDED_USAGE: its own format supports storage, and its sRGB views drop STORAGE (view_usage_for).
        if (srgb || (!is_depth && srgb_twin(vk_fmt) != vk_fmt)) {
            img_flags |= VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
            tex->mutable_srgb = true;
        }
        // 0x10 PixelFormatView: views may reinterpret the texels in another format of the same size class.
        const bool reinterpret = (desc->usage & 0x10) && !is_depth && !vk::reinterpret_view_formats(vk_fmt).empty();
        if (reinterpret) {
            img_flags |= VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
            tex->mutable_any = true;
            static std::atomic<uint32_t> s_reint{0};
            const uint32_t n = s_reint.fetch_add(1, std::memory_order_relaxed);
            if (n < 8 || (n & (n - 1)) == 0) {  // first 8, then powers of two: how many such images exist
                CYP_LOGI(kTag, "PixelFormatView texture #%u: %s %llux%llu usage=0x%llx -> MUTABLE_FORMAT (size-class list)",
                         n + 1, mtl_pixel_format_name(desc->pixel_format), static_cast<unsigned long long>(tex->width),
                         static_cast<unsigned long long>(tex->height), static_cast<unsigned long long>(desc->usage));
            }
        }
        if (want_storage) {
            u |= VK_IMAGE_USAGE_STORAGE_BIT;
            if (storage_fmt != vk_fmt) img_flags |= VK_IMAGE_CREATE_EXTENDED_USAGE_BIT;
        }
        tex->vk_usage = u;
        const VkImageUsageFlags own_view_usage = view_usage_for(tex, vk_fmt);
        // From -[MTLHeap newTexture...]: placed in the heap's memory (heapmem).
        const vk::MemoryPlacer placer{&heapmem::place, &heapmem::cancel, const_cast<void*>(heapmem::t_heap)};
        // Otherwise a streamed-in texture (read-only usage, not depth, not memoryless) goes into the texture memory
        // pool (texmem, P10); create_image keeps its own allocation for what the pool does not take.
        const vk::MemoryPlacer pool{&texmem::place, &texmem::cancel, nullptr};
        // With the GPU allocator (phase 3 M1) every texture outside a heap gets a range of its blocks instead.
        const bool pooled = !heapmem::t_heap && !g_vk->suballocation_enabled() &&
                            texmem::g_on.load(std::memory_order_relaxed) && desc->usage != 0 &&
                            (desc->usage & 0x26) == 0 && !is_depth && ((desc->resource_options >> 4) & 0xF) != 3;
        if (g_vk->create_image(
                static_cast<uint32_t>(tex->width),
                static_cast<uint32_t>(tex->height),
                static_cast<uint32_t>(tex->mipmap_level_count),
                layers,
                vk_fmt,
                u,
                view_aspect,
                tex->vk_img,
                is_3d ? static_cast<uint32_t>(tex->depth) : 1u,
                img_flags,
                own_view_usage,
                reinterpret,
                heapmem::t_heap ? &placer : pooled ? &pool : nullptr)) {
            log_image_compression(tex->vk_img.image, vk_fmt, u, view_aspect, desc->pixel_format);
            tex->array_view = is_3d ? VK_NULL_HANDLE
                                    : create_2d_array_view(tex->vk_img.image, vk_fmt, view_aspect,
                                                           tex->vk_img.mip_levels, tex->vk_img.array_layers, 0, 0,
                                                           VK_IMAGE_VIEW_TYPE_2D_ARRAY, own_view_usage,
                                                           desc->pixel_format == 1 /* A8Unorm */);
            if (is_cube) {
                tex->cube_view = create_2d_array_view(tex->vk_img.image, vk_fmt, view_aspect, tex->vk_img.mip_levels,
                                                      tex->vk_img.array_layers, 0, 0, VK_IMAGE_VIEW_TYPE_CUBE_ARRAY,
                                                      own_view_usage);
                if (tex->cube_view == VK_NULL_HANDLE) {
                    CYP_LOGW(kTag, "Cube-array view creation failed (fmt=%d %ux%u layers=%u); cube sampling unbound",
                             static_cast<int>(vk_fmt), tex->vk_img.width, tex->vk_img.height, tex->vk_img.array_layers);
                }
            }
            if (want_storage) {
                tex->storage_view = is_3d
                    ? create_2d_array_view(tex->vk_img.image, storage_fmt, view_aspect, 1, 1, 0, 0, VK_IMAGE_VIEW_TYPE_3D)
                    : create_2d_array_view(tex->vk_img.image, storage_fmt, view_aspect, 1, tex->vk_img.array_layers);
                tex->storage = tex->storage_view != VK_NULL_HANDLE;
            }
            const VkImageLayout home = tex_home_layout(tex);
            {
                // Recorded into the init batch: submitted (without waiting) before the next commit. The texture is not
                // published yet: the init batch's own lock is all it needs (g_vk_cmd_mtx exclusively until 2026-11-30).
                LegacyExclusive legacy(kExTexCreate);
                std::lock_guard init_lock(g_init_mtx);
                // A range of the GPU allocator may hold a destroyed resource's data: zeroed first, as fresh device
                // memory is (P10 did the same on give-back; P6's garbage came from reused memory that was not).
                // The image's transition out of UNDEFINED is recorded behind the init batch's barrier.
                VkBuffer whole = VK_NULL_HANDLE;
                VkDeviceSize zoff = 0, zsize = 0;
                if (tex->vk_img.suballoc != 0 && g_vk->suballoc_range(tex->vk_img.suballoc, whole, zoff, zsize)) {
                    vkCmdFillBuffer(init_cmd_locked(), whole, zoff, zsize, 0);
                    g_stat_tex_gpu_zeroed.fetch_add(1, std::memory_order_relaxed);
                    g_stat_tex_gpu_zeroed_bytes.fetch_add(zsize, std::memory_order_relaxed);
                }
                init_image_create_locked(tex->vk_img.image, bar_aspect, tex->vk_img.mip_levels,
                                         tex->vk_img.array_layers, home);
            }
            tex->vk_img.current_layout = home;
            image_owner_create(tex, {tex->vk_img.view, tex->array_view, tex->cube_view, tex->storage_view});
            tex->own_mask |= kTexOwnSlot;
            note_slot_live(tex);
            if (tex->storage && !is_3d) frame_probe::watch_add(tex);
            if (is_3d) {
                register_bindless_texture_id(tex->gpu_id, tex->vk_img.view, home, tex->storage_view, 3);
            } else {
                register_bindless_texture_id(tex->gpu_id, tex->array_view ? tex->array_view : tex->vk_img.view,
                                             home, tex->storage_view);
                if (tex->array_view) {
                    register_bindless_depth_texture_id(tex->gpu_id, tex->array_view, vk_fmt, view_aspect, home);
                }
                if (tex->cube_view) register_bindless_texture_id(tex->gpu_id, tex->cube_view, home, VK_NULL_HANDLE, 4);
            }
            static std::atomic<uint32_t> s_special_logs{0};
            if ((is_3d || cube_type) && s_special_logs.fetch_add(1, std::memory_order_relaxed) < 12) {
                CYP_LOGI(kTag, "Texture id=0x%llx type=%llu %ux%ux%u layers=%u mips=%u fmt=%d -> binding %u%s",
                         static_cast<unsigned long long>(tex->gpu_id), static_cast<unsigned long long>(tex->texture_type),
                         tex->vk_img.width, tex->vk_img.height, tex->vk_img.depth, tex->vk_img.array_layers,
                         tex->vk_img.mip_levels, static_cast<int>(vk_fmt), is_3d ? 3u : 0u,
                         tex->cube_view ? " + 4 (cube)" : "");
            }
        }
    }
    return tex;
}

// A view's size is that of its first mip (Metal), not of the parent image.
uint64_t tex_width(CypMTLTexture* t, objc::SEL) {
    return t ? std::max<uint64_t>(1, (t->vk_img.width ? t->vk_img.width : t->width) >> t->view_base_mip) : 0;
}
uint64_t tex_height(CypMTLTexture* t, objc::SEL) {
    return t ? std::max<uint64_t>(1, (t->vk_img.height ? t->vk_img.height : t->height) >> t->view_base_mip) : 0;
}
uint64_t tex_depth(CypMTLTexture* t, objc::SEL) {
    if (!t) return 1;
    return t->vk_img.depth > 1 ? std::max<uint64_t>(1, t->vk_img.depth >> t->view_base_mip) : t->depth;
}
// Mip levels / image layers a texture spans: a view's own range, else the whole image.
uint32_t tex_level_span(const CypMTLTexture* t) {
    if (t->view_levels) return t->view_levels;
    const uint32_t n = t->vk_img.image != VK_NULL_HANDLE ? t->vk_img.mip_levels : static_cast<uint32_t>(t->mipmap_level_count);
    return std::max(1u, n);
}
uint32_t tex_layer_span(const CypMTLTexture* t) {
    if (t->vk_img.depth > 1) return 1;
    if (t->view_layers) return t->view_layers;
    return std::max(1u, t->vk_img.image != VK_NULL_HANDLE ? t->vk_img.array_layers : static_cast<uint32_t>(t->array_length));
}
uint64_t tex_mipmap_level_count(CypMTLTexture* t, objc::SEL) {
    return t ? (t->view_levels ? t->view_levels : t->mipmap_level_count) : 1;
}
uint64_t tex_array_length(CypMTLTexture* t, objc::SEL) {
    if (!t) return 1;
    if (!t->view_layers) return t->array_length;
    switch (t->texture_type) {
        case 1: case 3: case 8: return t->view_layers;                     // 1D / 2D / 2D multisample arrays
        case 6: return std::max(1u, t->view_layers / 6);                   // cube array: cubes
        default: return 1;                                                 // 1D, 2D, cube, 3D
    }
}
uint64_t tex_pixel_format(CypMTLTexture* t, objc::SEL) { return t ? t->mtl_pixel_format : 0; }
// -[MTLResource allocatedSize]: the image's VkMemoryRequirements size (a view reports its image's). Until 0.1.214 it was
// width * height * depth * 4 whatever the format, mip levels and layers. Texture buffers report the bytes they span
// in their buffer; an image without an allocation of its own (swapchain) the packed size of its levels.
uint64_t tex_allocated_size(CypMTLTexture* t, objc::SEL) {
    if (!t) return 0;
    if (t->vk_img.image == VK_NULL_HANDLE) {
        return t->tbuf_bpp ? std::min<uint64_t>(t->tbuf_bytes, t->width * t->tbuf_bpp) : 0;
    }
    if (t->vk_img.alloc_bytes) return t->vk_img.alloc_bytes;
    uint32_t blk_bytes = 4, blk_dim = 1;
    vk_format_block_info(t->vk_img.format, blk_bytes, blk_dim);
    uint64_t bytes = 0;
    for (uint32_t m = 0; m < std::max(1u, t->vk_img.mip_levels); ++m) {
        const uint64_t w = std::max(1u, t->vk_img.width >> m), h = std::max(1u, t->vk_img.height >> m);
        const uint64_t d = std::max(1u, t->vk_img.depth >> m);
        bytes += ((w + blk_dim - 1) / blk_dim) * ((h + blk_dim - 1) / blk_dim) * blk_bytes * d;
    }
    return bytes * std::max(1u, t->vk_img.array_layers);
}
void* tex_new_view(CypMTLTexture* t, objc::SEL, uint64_t fmt, uint64_t type, NSRange levels, NSRange slices) {
    auto* v = static_cast<CypMTLTexture*>(objc::alloc_object(g_cls_texture, sizeof(CypMTLTexture)));
    if (fmt) audit_format_use(fmt, 8u | 1u, "newTextureView");
    if (t) {
        *v = *t;
        v->mtl_pixel_format = fmt ? fmt : t->mtl_pixel_format;
        v->texture_type = type ? type : t->texture_type;
        v->pending_acquire_sem = VK_NULL_HANDLE;  // owned by the parent swapchain texture
        v->own_mask = 0;  // copied from the parent: ownership is recomputed below
    }
    v->gpu_id = alloc_texture_id();
    objc::set_object_dtor(v, &mtl_texture_dtor);
    if (t && t->vk_img.image != VK_NULL_HANDLE && g_vk && g_vk->device() != VK_NULL_HANDLE) {
        VkFormat vk_fmt = mtl_pixel_format_to_vk(v->mtl_pixel_format);
        bool is_depth = vk_format_is_depth(vk_fmt);
        auto in_class = [&](VkFormat a, VkFormat b) {
            const std::vector<VkFormat> cls = vk::reinterpret_view_formats(a);
            return std::find(cls.begin(), cls.end(), b) != cls.end();
        };
        if (vk_fmt != t->vk_img.format && !(t->mutable_srgb && formats_view_compatible(vk_fmt, t->vk_img.format)) &&
            !(t->mutable_any && in_class(t->vk_img.format, vk_fmt))) {
            static std::atomic<uint32_t> s_fmt_warn{0};
            if (s_fmt_warn.fetch_add(1, std::memory_order_relaxed) < 10) {
                CYP_LOGW(kTag, "Texture view format %d differs from image format %d (MTL %llu -> %llu, texture usage "
                         "0x%llx, %llux%llu); the image cannot be viewed in it, using the image format for the view",
                         static_cast<int>(vk_fmt), static_cast<int>(t->vk_img.format),
                         static_cast<unsigned long long>(t->mtl_pixel_format),
                         static_cast<unsigned long long>(v->mtl_pixel_format),
                         static_cast<unsigned long long>(t->usage), static_cast<unsigned long long>(t->width),
                         static_cast<unsigned long long>(t->height));
            }
            vk_fmt = t->vk_img.format;
            is_depth = vk_format_is_depth(vk_fmt);
        }
        VkImageAspectFlags aspect = is_depth ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT;
        // X32_Stencil8 / X24_Stencil8 / Stencil8 views read the stencil plane.
        if (v->mtl_pixel_format == 261 || v->mtl_pixel_format == 262 || vk_fmt == VK_FORMAT_S8_UINT) {
            aspect = VK_IMAGE_ASPECT_STENCIL_BIT;
        }
        // Ranges are relative to `t`, which may itself be a view starting at view_base_mip/layer.
        uint32_t base_mip = t->view_base_mip + (levels.length ? static_cast<uint32_t>(levels.location) : 0);
        uint32_t base_layer = t->view_base_layer + (slices.length ? static_cast<uint32_t>(slices.location) : 0);
        uint32_t mips = levels.length ? static_cast<uint32_t>(levels.length) : t->vk_img.mip_levels;
        uint32_t layers = slices.length ? static_cast<uint32_t>(slices.length) : t->vk_img.array_layers;
        if (base_mip >= t->vk_img.mip_levels || base_layer >= t->vk_img.array_layers) {
            CYP_LOGW(kTag, "newTextureViewWithPixelFormat: levels %u+%u / slices %u+%u outside texture (%u mips, %u layers)",
                     base_mip, mips, base_layer, layers, t->vk_img.mip_levels, t->vk_img.array_layers);
            base_mip = 0;
            base_layer = 0;
        }
        mips = std::min(mips, t->vk_img.mip_levels - base_mip);
        layers = std::min(layers, t->vk_img.array_layers - base_layer);
        v->view_base_mip = base_mip;
        v->view_base_layer = t->vk_img.depth > 1 ? 0 : base_layer;
        v->view_levels = std::max(1u, mips);
        v->view_layers = t->vk_img.depth > 1 ? 1u : std::max(1u, layers);
        const VkImageLayout home = v->storage ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        v->storage_view = VK_NULL_HANDLE;
        v->cube_view = VK_NULL_HANDLE;
        // Sampled views of an EXTENDED_USAGE sRGB image must not carry STORAGE; storage goes through UNORM.
        const VkImageUsageFlags vusage = view_usage_for(t, vk_fmt);
        // sRGB <-> UNORM view of a MUTABLE image: render passes / pipelines see the view's own format.
        v->vk_img.format = vk_fmt;
        const VkFormat storage_fmt = t->mutable_srgb ? srgb_to_unorm(vk_fmt) : vk_fmt;
        note_slot_live(v);
        if (t->vk_img.depth > 1) {
            // View of a 3D texture: only a 3D view of the same image is valid (no 2D-array aliasing).
            VkImageView v3d = create_2d_array_view(t->vk_img.image, vk_fmt, aspect, mips, 1, base_mip, 0,
                                                   VK_IMAGE_VIEW_TYPE_3D, vusage);
            v->array_view = VK_NULL_HANDLE;
            v->vk_img.view = v3d ? v3d : t->vk_img.view;
            if (t->storage && format_supports_storage(storage_fmt)) {
                v->storage_view = create_2d_array_view(t->vk_img.image, storage_fmt, aspect, 1, 1, base_mip, 0,
                                                       VK_IMAGE_VIEW_TYPE_3D);
            }
            register_bindless_texture_id(v->gpu_id, v->vk_img.view, home, v->storage_view, 3);
        } else {
            VkImageView new_arr = create_2d_array_view(t->vk_img.image, vk_fmt, aspect, mips, layers, base_mip, base_layer,
                                                       VK_IMAGE_VIEW_TYPE_2D_ARRAY, vusage,
                                                       v->mtl_pixel_format == 1 /* A8Unorm */);
            v->array_view = new_arr ? new_arr : t->array_view;
            if (t->storage && !is_depth && format_supports_storage(storage_fmt)) {
                v->storage_view = create_2d_array_view(t->vk_img.image, storage_fmt, aspect, 1, layers, base_mip, base_layer);
            }
            register_bindless_texture_id(v->gpu_id, v->array_view ? v->array_view : v->vk_img.view, home, v->storage_view);
            if (new_arr) register_bindless_depth_texture_id(v->gpu_id, new_arr, vk_fmt, aspect, home);
            if (t->cube_view && (v->texture_type == 5 || v->texture_type == 6) && layers >= 6 && (layers % 6) == 0) {
                v->cube_view = create_2d_array_view(t->vk_img.image, vk_fmt, aspect, mips, layers, base_mip, base_layer,
                                                    VK_IMAGE_VIEW_TYPE_CUBE_ARRAY, vusage);
                if (v->cube_view) register_bindless_texture_id(v->gpu_id, v->cube_view, home, VK_NULL_HANDLE, 4);
            }
        }
        // Views created here belong to the shared image; duplicates of the parent's handles (fallbacks
        // above) are deduplicated when the image is destroyed.
        image_owner_add_view(v, {v->vk_img.view, v->array_view, v->storage_view, v->cube_view});
        v->own_mask |= kTexOwnSlot;
    } else if (t && t->tbuf_backing) {
        // View of a texture buffer: the same memory in the view's pixel format under the view's own slot, holding the
        // backing buffer as the parent does (the copy above took the pointer, not a reference).
        objc::retain_object(t->tbuf_backing);
        v->own_mask |= kTexOwnTbufBacking | kTexOwnSlot;
        note_slot_live(v);
        register_texture_buffer(v, t->tbuf_addr, t->tbuf_host, t->tbuf_bytes);
    }
    return v;
}
void* tex_new_view_fmt(CypMTLTexture* t, objc::SEL, uint64_t fmt) {
    return tex_new_view(t, nullptr, fmt, t ? t->texture_type : 2, {}, {});
}

// Memory census (once a minute from the perf log): the largest live images and buffers, and how the images split by
// size. What a phone with less RAM must lose has to be found here first (docs/memory-8gb.md).
void log_memory_census() {
    struct Img {
        uint64_t bytes;
        ImageOwner o;
    };
    std::vector<Img> imgs;
    uint64_t rt_full = 0, rt_full_n = 0, rt_bytes = 0, tex_big = 0, tex_big_n = 0;
    uint32_t max_w = 0, max_h = 0;
    {
        std::lock_guard lock(g_release_mtx);
        imgs.reserve(g_image_owners.size());
        for (const auto& [img, o] : g_image_owners) {
            if (o.kind == 0 || o.alloc_bytes == 0) continue;
            Img e{o.alloc_bytes, o};
            e.o.views.clear();
            imgs.push_back(std::move(e));
            if (o.kind == 1) {
                max_w = std::max(max_w, o.w);
                max_h = std::max(max_h, o.h);
            }
        }
    }
    // "Full resolution" = the largest render target size seen (the game's render resolution, or the output).
    for (const Img& e : imgs) {
        if (e.o.kind == 1) {
            rt_bytes += e.bytes;
            if (e.o.w == max_w && e.o.h == max_h) {
                rt_full += e.bytes;
                ++rt_full_n;
            }
        } else if (e.bytes >= (4ULL << 20)) {
            tex_big += e.bytes;
            ++tex_big_n;
        }
    }
    std::sort(imgs.begin(), imgs.end(), [](const Img& a, const Img& b) { return a.bytes > b.bytes; });
    std::string top;
    const uint64_t now = g_present_count.load(std::memory_order_relaxed);
    for (size_t i = 0; i < imgs.size() && i < 16; ++i) {
        const ImageOwner& o = imgs[i].o;
        char one[128];
        std::snprintf(one, sizeof(one), "%s%.1f %s %ux%ux%u fmt%u mip%u%s%s age %llu",
                      i ? "; " : "", static_cast<double>(imgs[i].bytes) / (1 << 20), o.kind == 1 ? "RT" : "tex", o.w,
                      o.h, o.layers, o.fmt, o.mips, o.samples > 1 ? " MSAA" : "", (o.usage & 0x2) ? " W" : "",
                      static_cast<unsigned long long>(now > o.created_frame ? now - o.created_frame : 0));
        top += one;
    }
    CYP_LOGI(kTag, "Memory census, images: %zu | render targets %.0f MiB, %llu of them %ux%u (the largest size) = "
             "%.0f MiB | textures of 4 MiB and more: %llu = %.0f MiB | largest (MiB, kind, WxHxlayers, Metal format, "
             "mips, W = shader write, age in frames): %s",
             imgs.size(), static_cast<double>(rt_bytes) / (1 << 20), static_cast<unsigned long long>(rt_full_n), max_w,
             max_h, static_cast<double>(rt_full) / (1 << 20), static_cast<unsigned long long>(tex_big_n),
             static_cast<double>(tex_big) / (1 << 20), top.c_str());

    struct Buf {
        uint64_t size;
        std::string label;
        bool mapped;
    };
    std::vector<Buf> bufs;
    uint64_t bucket_n[4] = {}, bucket_b[4] = {};  // < 64 KiB, < 1 MiB, < 16 MiB, >= 16 MiB
    {
        std::lock_guard lock(g_buf_range_mtx);
        for (const auto& [base, r] : g_buf_ranges) {
            const int k = r.size < (64u << 10) ? 0 : r.size < (1u << 20) ? 1 : r.size < (16u << 20) ? 2 : 3;
            ++bucket_n[k];
            bucket_b[k] += r.size;
            if (r.size >= (4u << 20)) bufs.push_back({r.size, r.label, r.mapped != nullptr});
        }
    }
    std::sort(bufs.begin(), bufs.end(), [](const Buf& a, const Buf& b) { return a.size > b.size; });
    std::string btop;
    for (size_t i = 0; i < bufs.size() && i < 16; ++i) {
        char one[224];
        std::snprintf(one, sizeof(one), "%s%.1f%s%s%s", i ? "; " : "", static_cast<double>(bufs[i].size) / (1 << 20),
                      bufs[i].mapped ? " mapped" : "", bufs[i].label.empty() ? "" : " ",
                      bufs[i].label.substr(0, 140).c_str());
        btop += one;
    }
    CYP_LOGI(kTag, "Memory census, buffers by size: <64 KiB %llu = %.0f MiB, <1 MiB %llu = %.0f MiB, <16 MiB %llu = "
             "%.0f MiB, >=16 MiB %llu = %.0f MiB | largest (MiB): %s",
             static_cast<unsigned long long>(bucket_n[0]), static_cast<double>(bucket_b[0]) / (1 << 20),
             static_cast<unsigned long long>(bucket_n[1]), static_cast<double>(bucket_b[1]) / (1 << 20),
             static_cast<unsigned long long>(bucket_n[2]), static_cast<double>(bucket_b[2]) / (1 << 20),
             static_cast<unsigned long long>(bucket_n[3]), static_cast<double>(bucket_b[3]) / (1 << 20), btop.c_str());

    // Resources placed in the game's MTLHeaps (P6 on): textures stream into them, so they are not in the image figures
    // above. By heap (declared size), by kind and texture size, and by pixel format.
    if (!heapmem::g_any.load(std::memory_order_relaxed)) return;
    struct HeapSum {
        double declared = 0;
        uint64_t n = 0, bytes = 0;
    };
    std::map<uint32_t, HeapSum> by_heap;
    std::map<uint64_t, std::pair<uint64_t, uint64_t>> by_fmt;  // Metal format -> (count, bytes); 1000 = buffers
    uint64_t sz_n[5] = {}, sz_b[5] = {};                         // textures: >=2048, 1024, 512, 256, smaller
    uint64_t rt_n = 0, rt_b = 0, buf_n = 0, buf_b = 0;
    {
        std::lock_guard lk(heapmem::g_mtx);
        for (const auto& [h, p] : heapmem::g_placed) {
            if (p.returned) continue;  // made aliasable: its range is back in the heap
            HeapSum& hs = by_heap[p.heap ? p.heap->id : 0];
            hs.declared = p.heap ? static_cast<double>(p.heap->declared) / (1 << 20) : 0;
            ++hs.n;
            hs.bytes += p.size;
            if (p.desc.kind == 'T') {
                auto& f = by_fmt[p.desc.fmt];
                ++f.first;
                f.second += p.size;
                if (p.desc.usage & 0x4) {
                    ++rt_n;
                    rt_b += p.size;
                } else {
                    const uint32_t m = std::max(p.desc.w, p.desc.h);
                    const int k = m >= 2048 ? 0 : m >= 1024 ? 1 : m >= 512 ? 2 : m >= 256 ? 3 : 4;
                    ++sz_n[k];
                    sz_b[k] += p.size;
                }
            } else {
                ++buf_n;
                buf_b += p.size;
            }
        }
    }
    std::vector<std::pair<uint32_t, HeapSum>> heaps(by_heap.begin(), by_heap.end());
    std::sort(heaps.begin(), heaps.end(), [](const auto& a, const auto& b) { return a.second.bytes > b.second.bytes; });
    std::string htop;
    for (size_t i = 0; i < heaps.size() && i < 8; ++i) {
        char one[96];
        std::snprintf(one, sizeof(one), "%sheap %u (%.0f MiB declared): %llu = %.0f MiB", i ? "; " : "", heaps[i].first,
                      heaps[i].second.declared, static_cast<unsigned long long>(heaps[i].second.n),
                      static_cast<double>(heaps[i].second.bytes) / (1 << 20));
        htop += one;
    }
    std::vector<std::pair<uint64_t, std::pair<uint64_t, uint64_t>>> fmts(by_fmt.begin(), by_fmt.end());
    std::sort(fmts.begin(), fmts.end(), [](const auto& a, const auto& b) { return a.second.second > b.second.second; });
    std::string ftop;
    for (size_t i = 0; i < fmts.size() && i < 8; ++i) {
        char one[96];
        std::snprintf(one, sizeof(one), "%s%s %llu = %.0f MiB", i ? ", " : "", mtl_pixel_format_name(fmts[i].first),
                      static_cast<unsigned long long>(fmts[i].second.first),
                      static_cast<double>(fmts[i].second.second) / (1 << 20));
        ftop += one;
    }
    const auto mib = [](uint64_t b) { return static_cast<double>(b) / (1 << 20); };
    CYP_LOGI(kTag, "Memory census, heaps: render targets %llu = %.0f MiB, buffers %llu = %.0f MiB, textures by largest "
             "side >=2048 %llu = %.0f MiB, 1024 %llu = %.0f, 512 %llu = %.0f, 256 %llu = %.0f, smaller %llu = %.0f | "
             "formats: %s | heaps: %s",
             static_cast<unsigned long long>(rt_n), mib(rt_b), static_cast<unsigned long long>(buf_n), mib(buf_b),
             static_cast<unsigned long long>(sz_n[0]), mib(sz_b[0]), static_cast<unsigned long long>(sz_n[1]),
             mib(sz_b[1]), static_cast<unsigned long long>(sz_n[2]), mib(sz_b[2]),
             static_cast<unsigned long long>(sz_n[3]), mib(sz_b[3]), static_cast<unsigned long long>(sz_n[4]),
             mib(sz_b[4]), ftop.c_str(), htop.c_str());
}
