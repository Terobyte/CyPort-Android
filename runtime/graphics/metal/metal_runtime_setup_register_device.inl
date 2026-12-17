    g_cls_device = objc::register_class("CypMTLDevice", nsobj, sizeof(CypMTLDevice));
    objc::register_method(g_cls_device, "name", reinterpret_cast<objc::IMP>(&dev_name));
    objc::register_method(g_cls_device, "registryID", reinterpret_cast<objc::IMP>(&dev_registry_id));
    objc::register_method(g_cls_device, "newCommandQueue", reinterpret_cast<objc::IMP>(&dev_new_command_queue));
    objc::register_method(g_cls_device, "newCommandQueueWithMaxCommandBufferCount:", reinterpret_cast<objc::IMP>(&dev_new_command_queue_max));
    objc::register_method(g_cls_device, "supportsFamily:", reinterpret_cast<objc::IMP>(&dev_supports_family));
    objc::register_method(g_cls_device, "supportsFeatureSet:", reinterpret_cast<objc::IMP>(&dev_supports_feature_set));
    objc::register_method(g_cls_device, "recommendedMaxWorkingSetSize", reinterpret_cast<objc::IMP>(&dev_max_working_set));
    objc::register_method(g_cls_device, "currentAllocatedSize", reinterpret_cast<objc::IMP>(&dev_cur_alloc));
    objc::register_method(g_cls_device, "maxBufferLength", reinterpret_cast<objc::IMP>(&dev_max_buf_len));
    objc::register_method(g_cls_device, "maxThreadgroupMemoryLength", reinterpret_cast<objc::IMP>(&dev_max_tg_mem));
    objc::register_method(g_cls_device, "maxThreadsPerThreadgroup", reinterpret_cast<objc::IMP>(&dev_max_threads_tg));
    objc::register_method(g_cls_device, "hasUnifiedMemory", reinterpret_cast<objc::IMP>(&dev_has_unified_memory));
    objc::register_method(g_cls_device, "isUnifiedMemory", reinterpret_cast<objc::IMP>(&dev_has_unified_memory));
    objc::register_method(g_cls_device, "isLowPower", reinterpret_cast<objc::IMP>(&dev_ret_false));
    objc::register_method(g_cls_device, "isHeadless", reinterpret_cast<objc::IMP>(&dev_ret_false));
    objc::register_method(g_cls_device, "isRemovable", reinterpret_cast<objc::IMP>(&dev_ret_false));
    objc::register_method(g_cls_device, "argumentBuffersSupport", reinterpret_cast<objc::IMP>(&dev_arg_buf_tier));
    objc::register_method(g_cls_device, "maxArgumentBufferSamplerCount", reinterpret_cast<objc::IMP>(&dev_max_arg_samplers));
    objc::register_method(g_cls_device, "readWriteTextureSupport", reinterpret_cast<objc::IMP>(&dev_rw_tex_tier));
    objc::register_method(g_cls_device, "areProgrammableSamplePositionsSupported", reinterpret_cast<objc::IMP>(&dev_ret_false));
    objc::register_method(g_cls_device, "areRasterOrderGroupsSupported", reinterpret_cast<objc::IMP>(&dev_ret_false));
    objc::register_method(g_cls_device, "isDepth24Stencil8PixelFormatSupported", reinterpret_cast<objc::IMP>(&dev_ret_false));
    objc::register_method(g_cls_device, "areBarycentricCoordsSupported", reinterpret_cast<objc::IMP>(&dev_ret_false));
    objc::register_method(g_cls_device, "supportsShaderBarycentricCoordinates", reinterpret_cast<objc::IMP>(&dev_ret_false));
    objc::register_method(g_cls_device, "isBCTextureCompressionSupported", reinterpret_cast<objc::IMP>(&dev_ret_true));
    objc::register_method(g_cls_device, "supportsBCTextureCompression", reinterpret_cast<objc::IMP>(&dev_ret_true));
    objc::register_method(g_cls_device, "supports32BitFloatFiltering", reinterpret_cast<objc::IMP>(&dev_ret_true));
    objc::register_method(g_cls_device, "supports32BitMSAA", reinterpret_cast<objc::IMP>(&dev_ret_true));
    objc::register_method(g_cls_device, "supportsPullModelInterpolation", reinterpret_cast<objc::IMP>(&dev_ret_false));
    objc::register_method(g_cls_device, "supportsQueryTextureLOD", reinterpret_cast<objc::IMP>(&dev_ret_true));
    objc::register_method(g_cls_device, "supportsRaytracing", reinterpret_cast<objc::IMP>(&dev_supports_raytracing));
    objc::register_method(g_cls_device, "supportsDynamicLibraries", reinterpret_cast<objc::IMP>(&dev_ret_false));
    objc::register_method(g_cls_device, "supportsRenderDynamicLibraries", reinterpret_cast<objc::IMP>(&dev_ret_false));
    objc::register_method(g_cls_device, "supportsFunctionPointers", reinterpret_cast<objc::IMP>(&dev_ret_false));
    objc::register_method(g_cls_device, "supportsPrimitiveMotionBlur", reinterpret_cast<objc::IMP>(&dev_ret_false));
    objc::register_method(g_cls_device, "supportsCounterSampling:", reinterpret_cast<objc::IMP>(&dev_ret_false));
    objc::register_method(g_cls_device, "supportsVertexAmplificationCount:", reinterpret_cast<objc::IMP>(&dev_ret_false));
    objc::register_method(g_cls_device, "supportsTextureSampleCount:", reinterpret_cast<objc::IMP>(&dev_supports_sample_count));
    objc::register_method(g_cls_device, "minimumLinearTextureAlignmentForPixelFormat:", reinterpret_cast<objc::IMP>(&dev_min_align));
    objc::register_method(g_cls_device, "minimumTextureBufferAlignmentForPixelFormat:", reinterpret_cast<objc::IMP>(&dev_min_align));
    objc::register_method(g_cls_device, "newBufferWithLength:options:", reinterpret_cast<objc::IMP>(&dev_new_buffer_len));
    objc::register_method(g_cls_device, "newBufferWithBytes:length:options:", reinterpret_cast<objc::IMP>(&dev_new_buffer_bytes));
    objc::register_method(g_cls_device, "heapBufferSizeAndAlignWithLength:options:", reinterpret_cast<objc::IMP>(&dev_heap_size_and_align));
    objc::register_method(g_cls_device, "heapTextureSizeAndAlignWithDescriptor:", reinterpret_cast<objc::IMP>(&dev_heap_tex_size_and_align));
    objc::register_method(g_cls_device, "newFence", reinterpret_cast<objc::IMP>(&dev_new_opaque_obj));
    objc::register_method(g_cls_device, "newEvent", reinterpret_cast<objc::IMP>(&dev_new_opaque_obj));
    objc::register_method(g_cls_device, "newTextureWithDescriptor:", reinterpret_cast<objc::IMP>(&dev_new_texture));
    objc::register_method(g_cls_device, "newDefaultLibrary", reinterpret_cast<objc::IMP>(&dev_new_default_library));
    objc::register_method(g_cls_device, "newDefaultLibraryWithBundle:error:", reinterpret_cast<objc::IMP>(&dev_new_default_library_bundle));
    objc::register_method(g_cls_device, "newLibraryWithData:error:", reinterpret_cast<objc::IMP>(&dev_new_library_with_data));
    objc::register_method(g_cls_device, "newLibraryWithFile:error:", reinterpret_cast<objc::IMP>(&dev_new_library_with_file));
    objc::register_method(g_cls_device, "newLibraryWithURL:error:", reinterpret_cast<objc::IMP>(&dev_new_library_with_url));
    objc::register_method(g_cls_device, "newLibraryWithSource:options:error:", reinterpret_cast<objc::IMP>(&dev_new_library_with_source));
    struct ExtraMetalTypes {
        struct HeapDesc : objc::ObjcObject {
            uint64_t type = 0;
            uint64_t size = 0;
            uint64_t resource_options = 0;
            uint64_t sparse_page_size = 0;
        };
        struct Heap : objc::ObjcObject {
            CypMTLDevice* device = nullptr;
            uint64_t type = 0;
            uint64_t size = 0;
            uint64_t used_size = 0;
            uint64_t storage_mode = 0;
            std::string label;
        };
        struct SamplerDesc : objc::ObjcObject {
            uint64_t min_filter = 0;
            uint64_t mag_filter = 0;
            uint64_t mip_filter = 0;
            uint64_t max_anisotropy = 1;
            uint64_t s_addr = 0;
            uint64_t t_addr = 0;
            uint64_t r_addr = 0;
            uint64_t border_color = 0;
            bool norm_coords = true;
            float lod_min = 0.0f;
            float lod_max = 1000.0f;
            float lod_bias = 0.0f;
            bool lod_avg = false;
            uint64_t compare_fn = 0;
            uint64_t reduction_mode = 0;
            bool support_arg_buf = false;
            std::string label;
        };
        struct SamplerState : objc::ObjcObject {
            CypMTLDevice* device = nullptr;
            uint64_t gpu_id = 0x20000001ULL;
            VkSampler vk_sampler = VK_NULL_HANDLE;
            VkSampler vk_sampler_cmp = VK_NULL_HANDLE;  // compareEnable twin for sample_compare (binding 7)
        };
        struct SharedEvent : objc::ObjcObject {
            CypMTLDevice* device = nullptr;
            std::atomic<uint64_t> signaled_value{0};
        };
        struct BlitEncoder : objc::ObjcObject {
            CypMTLCommandBuffer* cmd_buf = nullptr;
            uint32_t buf_copies = 0;                    // copyFromBuffer calls recorded (bufcopy_stats)
            VkBuffer last_src = VK_NULL_HANDLE, last_dst = VK_NULL_HANDLE;
            // cyport_bufcopy_batch: regions not yet recorded, all src -> dst of last_src / last_dst, one block class.
            VkBufferCopy pend[16];
            uint8_t pend_n = 0, pend_cls = 0;
        };
        struct StencilDesc : objc::ObjcObject {
            uint64_t stencil_cmp = 7;
            uint64_t stencil_fail = 0;
            uint64_t depth_fail = 0;
            uint64_t pass_op = 0;
            uint32_t read_mask = 0xFFFFFFFFu;
            uint32_t write_mask = 0xFFFFFFFFu;
        };
        struct DepthStencilDesc : objc::ObjcObject {
            uint64_t depth_cmp = 7;  // MTLCompareFunctionAlways
            bool depth_write = false;
            StencilDesc* front = nullptr;
            StencilDesc* back = nullptr;
            std::string label;
        };
        struct DepthStencilState : objc::ObjcObject {
            CypMTLDevice* device = nullptr;
            std::string label;
            DepthStencilValues vals;
        };
        // frontFaceStencil / backFaceStencil: the descriptor owns its stencil descriptors (Metal copies on set;
        // metal-cpp code also mutates the object the getter returns).
        static StencilDesc* ds_desc_face(DepthStencilDesc* d, bool back) {
            StencilDesc*& f = back ? d->back : d->front;
            if (!f) f = alloc_with_defaults<StencilDesc>(cls_stencil_desc());
            return f;
        }
        static void ds_desc_set_face(DepthStencilDesc* d, bool back, const StencilDesc* src) {
            StencilDesc* f = ds_desc_face(d, back);
            if (f == src) return;
            const StencilDesc defaults{};
            const StencilDesc& s = src ? *src : defaults;
            f->stencil_cmp = s.stencil_cmp;
            f->stencil_fail = s.stencil_fail;
            f->depth_fail = s.depth_fail;
            f->pass_op = s.pass_op;
            f->read_mask = s.read_mask;
            f->write_mask = s.write_mask;
        }
        static StencilFace stencil_face_of(const StencilDesc* s) {
            StencilFace f;
            if (!s) return f;
            f.cmp = static_cast<uint32_t>(s->stencil_cmp & 7);
            f.fail = static_cast<uint32_t>(s->stencil_fail & 7);
            f.depth_fail = static_cast<uint32_t>(s->depth_fail & 7);
            f.pass = static_cast<uint32_t>(s->pass_op & 7);
            f.read_mask = s->read_mask;
            f.write_mask = s->write_mask;
            return f;
        }
        struct ComputePipelineDesc : objc::ObjcObject {
            CypMTLFunction* compute_fn = nullptr;
            bool thread_group_size_is_multiple = false;
            uint64_t max_total_threads = 1024;
            std::string label;
            objc::ObjcObject* linked = nullptr;  // retained MTLLinkedFunctions (ray tracing kernels)
        };
        static void cpd_dtor(objc::ObjcObject* o) {
            auto* d = static_cast<ComputePipelineDesc*>(o);
            hold_function(d->compute_fn, nullptr);
            if (d->linked) objc::release_object(d->linked);
            d->linked = nullptr;
        }

        static objc::ObjcClass*& cls_heap_desc() { static objc::ObjcClass* p = nullptr; return p; }
        static objc::ObjcClass*& cls_heap() { static objc::ObjcClass* p = nullptr; return p; }
        static objc::ObjcClass*& cls_sampler_desc() { static objc::ObjcClass* p = nullptr; return p; }
        static objc::ObjcClass*& cls_sampler() { static objc::ObjcClass* p = nullptr; return p; }
        static objc::ObjcClass*& cls_shared_event() { static objc::ObjcClass* p = nullptr; return p; }
        static objc::ObjcClass*& cls_blit_enc() { static objc::ObjcClass* p = nullptr; return p; }
        static objc::ObjcClass*& cls_stencil_desc() { static objc::ObjcClass* p = nullptr; return p; }
        static objc::ObjcClass*& cls_ds_desc() { static objc::ObjcClass* p = nullptr; return p; }
        static objc::ObjcClass*& cls_ds_state() { static objc::ObjcClass* p = nullptr; return p; }
        static objc::ObjcClass*& cls_compute_desc() { static objc::ObjcClass* p = nullptr; return p; }
        static std::atomic<uint64_t>& next_sampler_id() { static std::atomic<uint64_t> n{0x20000002ULL}; return n; }

        static void* hd_copy(HeapDesc* s, objc::SEL, void*) {
            auto* d = static_cast<HeapDesc*>(objc::alloc_object(cls_heap_desc(), sizeof(HeapDesc)));
            if (s) {
                d->type = s->type;
                d->size = s->size;
                d->resource_options = s->resource_options;
                d->sparse_page_size = s->sparse_page_size;
            }
            return d;
        }
        static void* dev_new_heap(CypMTLDevice* dev, objc::SEL, HeapDesc* hd) {
            auto* h = static_cast<Heap*>(objc::alloc_object(cls_heap(), sizeof(Heap)));
            new (&h->label) std::string();
            h->device = dev;
            if (hd) {
                h->type = hd->type;
                h->size = hd->size;
                h->storage_mode = (hd->resource_options >> 4) & 0xFULL;
            }
            CYP_LOGI(kTag, "newHeapWithDescriptor(size=%llu, type=%llu) -> %p",
                     static_cast<unsigned long long>(h->size),
                     static_cast<unsigned long long>(h->type),
                     static_cast<void*>(h));
            stage0::heap_created(h, h->size);
            heapmem::heap_created(h, h->type, h->size, h->storage_mode);
            objc::set_object_dtor(h, +[](objc::ObjcObject* o) {
                stage0::heap_gone(o);
                heapmem::heap_gone(o);
            });
            return h;
        }
        // The device makes the resource; heapmem::Scope makes create_buffer / create_image place it in the heap.
        static void* heap_new_buf(Heap* h, objc::SEL, uint64_t len, uint64_t opts) {
            if (!h || !h->device) return nullptr;
            __atomic_fetch_add(&h->used_size, len, __ATOMIC_RELAXED);  // heaps are thread-safe (no std::atomic_ref in NDK 26)
            heapmem::Scope in_heap(h);
            void* b = reinterpret_cast<void* (*)(void*, objc::SEL, uint64_t, uint64_t)>(objc::cyp_objc_msgSend)(
                h->device, objc::register_selector("newBufferWithLength:options:"), len, opts);
            stage0::heap_resource(h, b, len);
            if (b) {
                heapmem::Desc d;
                d.kind = 'B';
                d.usage = opts;
                heapmem::note_desc(heapmem::handle_of(static_cast<CypMTLBuffer*>(b)->vk_buf.buffer), d);
            }
            return b;
        }
        static void* heap_new_buf_off(Heap* h, objc::SEL, uint64_t len, uint64_t opts, uint64_t /*off*/) {
            return heap_new_buf(h, nullptr, len, opts);
        }
        static void* heap_new_tex(Heap* h, objc::SEL, void* td) {
            if (!h || !h->device) return nullptr;
            heapmem::Scope in_heap(h);
            auto* t = static_cast<CypMTLTexture*>(reinterpret_cast<void* (*)(void*, objc::SEL, void*)>(
                objc::cyp_objc_msgSend)(h->device, objc::register_selector("newTextureWithDescriptor:"), td));
            if (t) {
                // Until 0.1.214 usedSize counted the heap's buffers only.
                __atomic_fetch_add(&h->used_size, t->vk_img.alloc_bytes, __ATOMIC_RELAXED);
                stage0::heap_resource(h, t, t->vk_img.alloc_bytes);
                heapmem::Desc d;
                d.kind = 'T';
                d.fmt = t->mtl_pixel_format;
                d.usage = t->usage;
                d.w = static_cast<uint32_t>(t->width);
                d.h = static_cast<uint32_t>(t->height);
                d.mips = static_cast<uint32_t>(t->mipmap_level_count);
                d.layers = static_cast<uint32_t>(t->array_length);
                heapmem::note_desc(heapmem::handle_of(t->vk_img.image), d);
            }
            return t;
        }
        static void* heap_new_tex_off(Heap* h, objc::SEL, void* td, uint64_t /*off*/) {
            return heap_new_tex(h, nullptr, td);
        }
        // MTLSamplerAddressMode: ClampToEdge 0, MirrorClampToEdge 1, Repeat 2, MirrorRepeat 3, ClampToZero 4,
        // ClampToBorderColor 5.
        static VkSamplerAddressMode mtl_addr_to_vk(uint64_t m) {
            switch (m) {
                case 0: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
                case 1:
                    if (g_vk && g_vk->sampler_mirror_clamp_enabled()) return VK_SAMPLER_ADDRESS_MODE_MIRROR_CLAMP_TO_EDGE;
                    {
                        static std::atomic<bool> s_warned{false};
                        if (!s_warned.exchange(true)) {
                            CYP_LOGW(kTag, "sampler MirrorClampToEdge without samplerMirrorClampToEdge: using ClampToEdge");
                        }
                    }
                    return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
                case 2: return VK_SAMPLER_ADDRESS_MODE_REPEAT;
                case 3: return VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT;
                case 4:
                case 5: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
                default: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
            }
        }
        static VkCompareOp mtl_cmp_to_vk(uint64_t c) {
            switch (c) {
                case 0: return VK_COMPARE_OP_NEVER;
                case 1: return VK_COMPARE_OP_LESS;
                case 2: return VK_COMPARE_OP_EQUAL;
                case 3: return VK_COMPARE_OP_LESS_OR_EQUAL;
                case 4: return VK_COMPARE_OP_GREATER;
                case 5: return VK_COMPARE_OP_NOT_EQUAL;
                case 6: return VK_COMPARE_OP_GREATER_OR_EQUAL;
                case 7: return VK_COMPARE_OP_ALWAYS;
                default: return VK_COMPARE_OP_NEVER;
            }
        }
        static void* dev_new_sampler(CypMTLDevice* dev, objc::SEL, SamplerDesc* sd) {
            auto* s = static_cast<SamplerState*>(objc::alloc_object(cls_sampler(), sizeof(SamplerState)));
            s->device = dev;
            if (g_vk && g_vk->device() != VK_NULL_HANDLE) {
                VkDevice vk_dev = g_vk->device();
                VkSamplerCreateInfo sci{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
                const VkCompareOp cmp_op = sd ? mtl_cmp_to_vk(sd->compare_fn) : VK_COMPARE_OP_LESS_OR_EQUAL;
                if (sd) {
                    sci.minFilter = (sd->min_filter == 0) ? VK_FILTER_NEAREST : VK_FILTER_LINEAR;
                    sci.magFilter = (sd->mag_filter == 0) ? VK_FILTER_NEAREST : VK_FILTER_LINEAR;
                    sci.mipmapMode = (sd->mip_filter == 2) ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
                    sci.addressModeU = mtl_addr_to_vk(sd->s_addr);
                    sci.addressModeV = mtl_addr_to_vk(sd->t_addr);
                    sci.addressModeW = mtl_addr_to_vk(sd->r_addr);
                    sci.mipLodBias = sd->lod_bias;
                    const bool aniso = sd->norm_coords && sd->max_anisotropy > 1 && g_vk->sampler_anisotropy_enabled();
                    sci.anisotropyEnable = aniso ? VK_TRUE : VK_FALSE;
                    sci.maxAnisotropy = aniso ? std::min(static_cast<float>(sd->max_anisotropy), g_vk->max_sampler_anisotropy())
                                              : 1.0f;
                    // EXPERIMENT cyport_max_aniso N (CYP_MAX_ANISO): clamp every sampler's anisotropy to N; 1 = off.
                    static const int max_aniso_clamp = [] {
                        const char* e = ::getenv("CYP_MAX_ANISO");
                        return e ? std::atoi(e) : 0;
                    }();
                    if (aniso && max_aniso_clamp > 0) {
                        sci.maxAnisotropy = std::min(sci.maxAnisotropy, static_cast<float>(max_aniso_clamp));
                        if (max_aniso_clamp <= 1) {
                            sci.anisotropyEnable = VK_FALSE;
                            sci.maxAnisotropy = 1.0f;
                        }
                    }
                    // MTLSamplerBorderColor TransparentBlack 0 / OpaqueBlack 1 / OpaqueWhite 2 applies to
                    // ClampToBorderColor; ClampToZero always reads transparent black. Without this every border
                    // sampler (shadow/projector lookups outside their atlas tile) read transparent black.
                    sci.borderColor = VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK;
                    const bool uses_border = sd->s_addr == 5 || sd->t_addr == 5 || sd->r_addr == 5;
                    if (uses_border && sd->border_color == 1) sci.borderColor = VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK;
                    if (uses_border && sd->border_color == 2) sci.borderColor = VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE;
                    if ((sd->s_addr == 4 || sd->t_addr == 4 || sd->r_addr == 4) && uses_border && sd->border_color != 0) {
                        // One VkSampler has one border color: ClampToZero on one axis and an opaque
                        // ClampToBorderColor on another cannot both hold.
                        CYP_LOGW(kTag, "sampler mixes ClampToZero and ClampToBorderColor(%llu): border color applies to both",
                                 static_cast<unsigned long long>(sd->border_color));
                    }
                    // Plain sampling ignores compareFunction in Metal; in Vulkan a compareEnable sampler used by a
                    // non-Dref instruction is undefined. The compare variant is built separately below.
                    sci.compareEnable = VK_FALSE;
                    sci.compareOp = VK_COMPARE_OP_NEVER;
                    // MTLSamplerMipFilterNotMipmapped (0) samples level 0 only.
                    sci.minLod = (sd->mip_filter == 0) ? 0.0f : sd->lod_min;
                    sci.maxLod = (sd->mip_filter == 0) ? 0.0f : std::max(sd->lod_min, sd->lod_max);
                    if (!sd->norm_coords) {
                        // Vulkan unnormalizedCoordinates constraints (VUID-01072..01077).
                        sci.unnormalizedCoordinates = VK_TRUE;
                        sci.magFilter = sci.minFilter;
                        sci.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
                        sci.minLod = 0.0f;
                        sci.maxLod = 0.0f;
                        sci.mipLodBias = 0.0f;
                        auto clamp_uv = [](VkSamplerAddressMode m) {
                            return (m == VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER)
                                       ? VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER
                                       : VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
                        };
                        sci.addressModeU = clamp_uv(sci.addressModeU);
                        sci.addressModeV = clamp_uv(sci.addressModeV);
                    }
                } else {
                    sci.minFilter = VK_FILTER_LINEAR;
                    sci.magFilter = VK_FILTER_LINEAR;
                    sci.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
                    sci.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
                    sci.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
                    sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
                    sci.maxLod = 16.0f;
                }

                // Deduplicate canonical (gpu_id, vk_sampler, vk_sampler_cmp) across identical descriptors:
                // the game creates thousands of MTLSamplerState objects for ~53 distinct configurations, which
                // otherwise overflowed kMaxBindlessSamplers (1024) and aliased onto unrelated slots via `& 1023`.
                struct SamplerKey {
                    uint32_t min_f, mag_f, mip_m, addr_u, addr_v, addr_w, border, aniso_en, unnorm, cmp_op;
                    uint32_t max_aniso_bits, min_lod_bits, max_lod_bits, mip_bias_bits;
                    bool operator==(const SamplerKey&) const = default;
                };
                struct SamplerKeyHash {
                    size_t operator()(const SamplerKey& k) const noexcept {
                        const auto* w = reinterpret_cast<const uint32_t*>(&k);
                        uint64_t h = 0xcbf29ce484222325ULL;
                        for (size_t i = 0; i < sizeof(SamplerKey) / sizeof(uint32_t); ++i) {
                            h ^= w[i];
                            h *= 0x100000001b3ULL;
                        }
                        return static_cast<size_t>(h);
                    }
                };
                struct CachedSampler {
                    uint64_t gpu_id = 0;
                    VkSampler vk_sampler = VK_NULL_HANDLE;
                    VkSampler vk_sampler_cmp = VK_NULL_HANDLE;
                };
                auto fbits = [](float v) {
                    if (v == 0.0f) v = 0.0f;  // canonicalize -0.0f
                    uint32_t b = 0;
                    std::memcpy(&b, &v, sizeof(b));
                    return b;
                };
                SamplerKey skey{
                    static_cast<uint32_t>(sci.minFilter),       static_cast<uint32_t>(sci.magFilter),
                    static_cast<uint32_t>(sci.mipmapMode),      static_cast<uint32_t>(sci.addressModeU),
                    static_cast<uint32_t>(sci.addressModeV),    static_cast<uint32_t>(sci.addressModeW),
                    static_cast<uint32_t>(sci.borderColor),     static_cast<uint32_t>(sci.anisotropyEnable),
                    static_cast<uint32_t>(sci.unnormalizedCoordinates), static_cast<uint32_t>(cmp_op),
                    fbits(sci.maxAnisotropy),                   fbits(sci.minLod),
                    fbits(sci.maxLod),                          fbits(sci.mipLodBias),
                };

                static std::mutex s_cache_mtx;
                static VkDevice s_cached_dev = VK_NULL_HANDLE;
                static std::unordered_map<SamplerKey, CachedSampler, SamplerKeyHash> s_cache;
                {
                    std::lock_guard clk(s_cache_mtx);
                    if (s_cached_dev != vk_dev) {
                        s_cached_dev = vk_dev;
                        s_cache.clear();
                        next_sampler_id().store(0x20000002ULL, std::memory_order_relaxed);
                        g_stat_samplers_unique.store(0, std::memory_order_relaxed);
                        g_stat_samplers_reused.store(0, std::memory_order_relaxed);
                    }
                    auto it = s_cache.find(skey);
                    if (it != s_cache.end()) {
                        s->gpu_id = it->second.gpu_id;
                        s->vk_sampler = it->second.vk_sampler;
                        s->vk_sampler_cmp = it->second.vk_sampler_cmp;
                        g_stat_samplers_reused.fetch_add(1, std::memory_order_relaxed);
                        return s;
                    }
                }

                s->gpu_id = next_sampler_id().fetch_add(1, std::memory_order_relaxed);
                if (vkCreateSampler(vk_dev, &sci, nullptr, &s->vk_sampler) == VK_SUCCESS &&
                    s->vk_sampler != VK_NULL_HANDLE) {
                    // Metal applies the sampler's compareFunction only in sample_compare; Vulkan needs a sampler
                    // with compareEnable for Dref instructions (and forbids it for plain sampling), so every
                    // normalized MTLSamplerState gets a compare twin. compareFunction Never stays NEVER.
                    if (!sci.unnormalizedCoordinates) {
                        VkSamplerCreateInfo cmp = sci;
                        cmp.compareEnable = VK_TRUE;
                        cmp.compareOp = cmp_op;
                        // sample_compare is translated with an explicit Lod 0 (cache v46, runtime-audit S11): a bias
                        // would move it off level 0, which the zero gradient before it never did.
                        cmp.mipLodBias = 0.0f;
                        if (vkCreateSampler(vk_dev, &cmp, nullptr, &s->vk_sampler_cmp) != VK_SUCCESS) {
                            s->vk_sampler_cmp = VK_NULL_HANDLE;
                            CYP_LOGW(kTag, "compare twin of sampler id=0x%llx failed; sample_compare uses the fallback",
                                     static_cast<unsigned long long>(s->gpu_id));
                        }
                    }
                    register_bindless_sampler_id(s->gpu_id, s->vk_sampler, s->vk_sampler_cmp);
                    CachedSampler winner{};
                    bool lost = false;
                    {
                        std::lock_guard clk(s_cache_mtx);
                        if (s_cached_dev == vk_dev) {
                            auto [it, inserted] =
                                s_cache.try_emplace(skey, CachedSampler{s->gpu_id, s->vk_sampler, s->vk_sampler_cmp});
                            if (!inserted) {
                                winner = it->second;
                                lost = true;
                            }
                        }
                    }
                    if (lost) {
                        // Another thread created the same configuration meanwhile (both missed the cache): use its
                        // sampler. This slot was not handed out yet; it is pointed at the winner's samplers before
                        // ours are destroyed (until 0.1.214 ours were kept: one more VkSampler per race).
                        const uint64_t my_id = s->gpu_id;
                        const VkSampler mine = s->vk_sampler, mine_cmp = s->vk_sampler_cmp;
                        register_bindless_sampler_id(my_id, winner.vk_sampler, winner.vk_sampler_cmp);
                        s->gpu_id = winner.gpu_id;
                        s->vk_sampler = winner.vk_sampler;
                        s->vk_sampler_cmp = winner.vk_sampler_cmp;
                        vkDestroySampler(vk_dev, mine, nullptr);
                        // Binding 7 at this slot still names ours when the winner has no compare twin: kept then.
                        if (mine_cmp != VK_NULL_HANDLE && winner.vk_sampler_cmp != VK_NULL_HANDLE) {
                            vkDestroySampler(vk_dev, mine_cmp, nullptr);
                        }
                        static std::atomic<uint32_t> s_races{0};
                        const uint32_t n = s_races.fetch_add(1, std::memory_order_relaxed) + 1;
                        if (n <= 4 || (n & (n - 1)) == 0) {
                            CYP_LOGI(kTag, "Sampler cache race #%u: id=0x%llx unused (same state as id=0x%llx), its "
                                     "VkSampler destroyed", n, static_cast<unsigned long long>(my_id),
                                     static_cast<unsigned long long>(winner.gpu_id));
                        }
                        g_stat_samplers_reused.fetch_add(1, std::memory_order_relaxed);
                        return s;
                    }
                    g_stat_samplers_unique.fetch_add(1, std::memory_order_relaxed);
                    {
                        std::lock_guard dlock(g_bindless_mtx);
                        if (SamplerDiag* d = sampler_diag_locked(s->gpu_id)) {
                            *d = SamplerDiag{};
                            d->used = 1;
                            d->cmp_twin = s->vk_sampler_cmp != VK_NULL_HANDLE;
                            if (sd) {
                                d->compare_fn = static_cast<uint8_t>(sd->compare_fn);
                                d->s_addr = static_cast<uint8_t>(sd->s_addr);
                                d->t_addr = static_cast<uint8_t>(sd->t_addr);
                                d->r_addr = static_cast<uint8_t>(sd->r_addr);
                                d->border = static_cast<uint8_t>(sd->border_color);
                                d->min_filter = static_cast<uint8_t>(sd->min_filter);
                                d->mag_filter = static_cast<uint8_t>(sd->mag_filter);
                                d->mip_filter = static_cast<uint8_t>(sd->mip_filter);
                                d->aniso = static_cast<uint8_t>(std::min<uint64_t>(sd->max_anisotropy, 255));
                            }
                        }
                    }
                    if (sd) {
                        // Every distinct sampler configuration once (filtering / anisotropy / border evidence).
                        static std::mutex s_cfg_mtx;
                        static std::unordered_set<std::string> s_cfgs;
                        char key[192];
                        std::snprintf(key, sizeof(key),
                                      "filter=%llu/%llu/%llu aniso=%llu addr=%llu/%llu/%llu border=%llu lod=[%.2f,%.2f] "
                                      "bias=%.2f cmp=%llu norm=%d",
                                      static_cast<unsigned long long>(sd->min_filter),
                                      static_cast<unsigned long long>(sd->mag_filter),
                                      static_cast<unsigned long long>(sd->mip_filter),
                                      static_cast<unsigned long long>(sd->max_anisotropy),
                                      static_cast<unsigned long long>(sd->s_addr), static_cast<unsigned long long>(sd->t_addr),
                                      static_cast<unsigned long long>(sd->r_addr),
                                      static_cast<unsigned long long>(sd->border_color), sd->lod_min,
                                      std::min(sd->lod_max, 999.0f), sd->lod_bias,
                                      static_cast<unsigned long long>(sd->compare_fn), sd->norm_coords ? 1 : 0);
                        std::lock_guard cl(s_cfg_mtx);
                        if (s_cfgs.size() < 64 && s_cfgs.insert(key).second) {
                            CYP_LOGI(kTag, "Sampler config #%zu: %s (vk aniso=%u/%.0f)", s_cfgs.size(), key,
                                     sci.anisotropyEnable, sci.maxAnisotropy);
                        }
                    }
                    static std::atomic<uint32_t> s_cmp_logs{0};
                    if (sd && sd->compare_fn != 0 && s_cmp_logs.fetch_add(1, std::memory_order_relaxed) < 8) {
                        CYP_LOGI(kTag, "Compare sampler id=0x%llx '%s': compareFunction=%llu filter=%llu/%llu",
                                 static_cast<unsigned long long>(s->gpu_id), sd->label.c_str(),
                                 static_cast<unsigned long long>(sd->compare_fn),
                                 static_cast<unsigned long long>(sd->min_filter),
                                 static_cast<unsigned long long>(sd->mag_filter));
                    }
                }
            }
            return s;
        }
        static void* dev_new_shared_event(CypMTLDevice* dev, objc::SEL) {
            auto* ev = static_cast<SharedEvent*>(objc::alloc_object(cls_shared_event(), sizeof(SharedEvent)));
            ev->device = dev;
            ev->signaled_value.store(0, std::memory_order_relaxed);
            return ev;
        }
        static void* cb_blit_encoder(CypMTLCommandBuffer* cb, objc::SEL) {
            auto* b = static_cast<BlitEncoder*>(objc::alloc_object(cls_blit_enc(), sizeof(BlitEncoder)));
            b->cmd_buf = cb;
            if (cb) {
                RecGuard rg(cb);
                flush_compute_writes_locked(cb);  // a compute encoder that was never ended
                ++cb->enc_since_rp;               // render pass statistics
            }
            return adopt_cb_transient(cb, b);
        }
        static void* dev_new_depth_stencil(CypMTLDevice* dev, objc::SEL, DepthStencilDesc* dsd) {
            auto* s = static_cast<DepthStencilState*>(objc::alloc_object(cls_ds_state(), sizeof(DepthStencilState)));
            new (&s->label) std::string(dsd ? dsd->label : "");
            s->device = dev;
            s->vals = DepthStencilValues{};
            if (dsd) {
                s->vals.depth_cmp = static_cast<uint32_t>(dsd->depth_cmp & 7);
                s->vals.depth_write = dsd->depth_write;
                s->vals.front = stencil_face_of(dsd->front);
                s->vals.back = stencil_face_of(dsd->back);
            }
            return s;
        }
        static void* dev_new_compute_pso_desc(
            CypMTLDevice* dev, objc::SEL, ComputePipelineDesc* cpd, uint64_t /*opts*/, void** /*refl*/, void** err) {
            CypMTLFunction* fn = cpd ? cpd->compute_fn : nullptr;
            // A kernel that traces rays is translated together with the functions its descriptor links.
            void* pso = (fn && fn->rt_kernel) ? rt::new_pipeline_state(dev, fn, cpd->linked, err)
                                              : dev_new_compute_pso(dev, nullptr, fn, err);
            if (!pso) {
                pso = objc::alloc_object(g_cls_compute_pso, sizeof(CypMTLComputePipelineState));
            }
            return pso;
        }
        static void* dev_new_compute_pso_desc_simple(
            CypMTLDevice* dev, objc::SEL sel, ComputePipelineDesc* cpd, void** err) {
            return dev_new_compute_pso_desc(dev, sel, cpd, 0, nullptr, err);
        }
    };

