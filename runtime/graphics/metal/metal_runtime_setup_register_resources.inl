    ExtraMetalTypes::cls_heap_desc() = objc::register_class("MTLHeapDescriptor", nsobj, sizeof(ExtraMetalTypes::HeapDesc));
    objc::register_method(ExtraMetalTypes::cls_heap_desc(), "init", default_init_imp<ExtraMetalTypes::HeapDesc>());
    objc::register_method(ExtraMetalTypes::cls_heap_desc(), "setType:", reinterpret_cast<objc::IMP>(+[](ExtraMetalTypes::HeapDesc* h, objc::SEL, uint64_t v) { if (h) h->type = v; }));
    objc::register_method(ExtraMetalTypes::cls_heap_desc(), "type", reinterpret_cast<objc::IMP>(+[](ExtraMetalTypes::HeapDesc* h, objc::SEL) -> uint64_t { return h ? h->type : 0; }));
    objc::register_method(ExtraMetalTypes::cls_heap_desc(), "setSize:", reinterpret_cast<objc::IMP>(+[](ExtraMetalTypes::HeapDesc* h, objc::SEL, uint64_t v) { if (h) h->size = v; }));
    objc::register_method(ExtraMetalTypes::cls_heap_desc(), "size", reinterpret_cast<objc::IMP>(+[](ExtraMetalTypes::HeapDesc* h, objc::SEL) -> uint64_t { return h ? h->size : 0; }));
    objc::register_method(ExtraMetalTypes::cls_heap_desc(), "setStorageMode:", reinterpret_cast<objc::IMP>(+[](ExtraMetalTypes::HeapDesc* h, objc::SEL, uint64_t v) { if (h) h->resource_options = (h->resource_options & ~0xF0ULL) | ((v & 0xFULL) << 4); }));
    objc::register_method(ExtraMetalTypes::cls_heap_desc(), "storageMode", reinterpret_cast<objc::IMP>(+[](ExtraMetalTypes::HeapDesc* h, objc::SEL) -> uint64_t { return h ? ((h->resource_options >> 4) & 0xFULL) : 0; }));
    objc::register_method(ExtraMetalTypes::cls_heap_desc(), "setCpuCacheMode:", reinterpret_cast<objc::IMP>(+[](ExtraMetalTypes::HeapDesc* h, objc::SEL, uint64_t v) { if (h) h->resource_options = (h->resource_options & ~0xFULL) | (v & 0xFULL); }));
    objc::register_method(ExtraMetalTypes::cls_heap_desc(), "cpuCacheMode", reinterpret_cast<objc::IMP>(+[](ExtraMetalTypes::HeapDesc* h, objc::SEL) -> uint64_t { return h ? (h->resource_options & 0xFULL) : 0; }));
    objc::register_method(ExtraMetalTypes::cls_heap_desc(), "setHazardTrackingMode:", reinterpret_cast<objc::IMP>(+[](ExtraMetalTypes::HeapDesc* h, objc::SEL, uint64_t v) { if (h) h->resource_options = (h->resource_options & ~0x300ULL) | ((v & 0x3ULL) << 8); }));
    objc::register_method(ExtraMetalTypes::cls_heap_desc(), "hazardTrackingMode", reinterpret_cast<objc::IMP>(+[](ExtraMetalTypes::HeapDesc* h, objc::SEL) -> uint64_t { return h ? ((h->resource_options >> 8) & 0x3ULL) : 0; }));
    objc::register_method(ExtraMetalTypes::cls_heap_desc(), "setResourceOptions:", reinterpret_cast<objc::IMP>(+[](ExtraMetalTypes::HeapDesc* h, objc::SEL, uint64_t v) { if (h) h->resource_options = v; }));
    objc::register_method(ExtraMetalTypes::cls_heap_desc(), "resourceOptions", reinterpret_cast<objc::IMP>(+[](ExtraMetalTypes::HeapDesc* h, objc::SEL) -> uint64_t { return h ? h->resource_options : 0; }));
    objc::register_method(ExtraMetalTypes::cls_heap_desc(), "setSparsePageSize:", reinterpret_cast<objc::IMP>(+[](ExtraMetalTypes::HeapDesc* h, objc::SEL, uint64_t v) { if (h) h->sparse_page_size = v; }));
    objc::register_method(ExtraMetalTypes::cls_heap_desc(), "sparsePageSize", reinterpret_cast<objc::IMP>(+[](ExtraMetalTypes::HeapDesc* h, objc::SEL) -> uint64_t { return h ? h->sparse_page_size : 0; }));
    objc::register_method(ExtraMetalTypes::cls_heap_desc(), "copyWithZone:", reinterpret_cast<objc::IMP>(&ExtraMetalTypes::hd_copy));

    ExtraMetalTypes::cls_heap() = objc::register_class("CypMTLHeap", nsobj, sizeof(ExtraMetalTypes::Heap));
    objc::register_method(ExtraMetalTypes::cls_heap(), "device", reinterpret_cast<objc::IMP>(+[](ExtraMetalTypes::Heap* h, objc::SEL) -> void* { return h ? h->device : nullptr; }));
    objc::register_method(ExtraMetalTypes::cls_heap(), "setLabel:", reinterpret_cast<objc::IMP>(+[](ExtraMetalTypes::Heap*, objc::SEL, void*) {}));
    objc::register_method(ExtraMetalTypes::cls_heap(), "label", reinterpret_cast<objc::IMP>(+[](ExtraMetalTypes::Heap*, objc::SEL) -> void* { return nullptr; }));
    objc::register_method(ExtraMetalTypes::cls_heap(), "size", reinterpret_cast<objc::IMP>(+[](ExtraMetalTypes::Heap* h, objc::SEL) -> uint64_t { return h ? h->size : 0; }));
    objc::register_method(ExtraMetalTypes::cls_heap(), "usedSize", reinterpret_cast<objc::IMP>(+[](ExtraMetalTypes::Heap* h, objc::SEL) -> uint64_t {
        stage0::g_used_calls.fetch_add(1, std::memory_order_relaxed);
        return h ? __atomic_load_n(&h->used_size, __ATOMIC_RELAXED) : 0;
    }));
    objc::register_method(ExtraMetalTypes::cls_heap(), "currentAllocatedSize", reinterpret_cast<objc::IMP>(+[](ExtraMetalTypes::Heap* h, objc::SEL) -> uint64_t { return h ? h->size : 0; }));
    objc::register_method(ExtraMetalTypes::cls_heap(), "maxAvailableSizeWithAlignment:", reinterpret_cast<objc::IMP>(+[](ExtraMetalTypes::Heap* h, objc::SEL, uint64_t) -> uint64_t {
        const uint64_t used = h ? __atomic_load_n(&h->used_size, __ATOMIC_RELAXED) : 0;
        const uint64_t r = (h && h->size > used) ? (h->size - used) : 0;
        if (h) stage0::note_max_available(h, h->size, r);
        return r;
    }));
    objc::register_method(ExtraMetalTypes::cls_heap(), "type", reinterpret_cast<objc::IMP>(+[](ExtraMetalTypes::Heap* h, objc::SEL) -> uint64_t { return h ? h->type : 0; }));
    objc::register_method(ExtraMetalTypes::cls_heap(), "storageMode", reinterpret_cast<objc::IMP>(+[](ExtraMetalTypes::Heap* h, objc::SEL) -> uint64_t { return h ? h->storage_mode : 0; }));
    objc::register_method(ExtraMetalTypes::cls_heap(), "setPurgeableState:", reinterpret_cast<objc::IMP>(+[](ExtraMetalTypes::Heap* h, objc::SEL, uint64_t s) -> uint64_t { return note_set_purgeable(2, h, s); }));
    objc::register_method(ExtraMetalTypes::cls_heap(), "newBufferWithLength:options:", reinterpret_cast<objc::IMP>(&ExtraMetalTypes::heap_new_buf));
    objc::register_method(ExtraMetalTypes::cls_heap(), "newBufferWithLength:options:offset:", reinterpret_cast<objc::IMP>(&ExtraMetalTypes::heap_new_buf_off));
    objc::register_method(ExtraMetalTypes::cls_heap(), "newTextureWithDescriptor:", reinterpret_cast<objc::IMP>(&ExtraMetalTypes::heap_new_tex));
    objc::register_method(ExtraMetalTypes::cls_heap(), "newTextureWithDescriptor:offset:", reinterpret_cast<objc::IMP>(&ExtraMetalTypes::heap_new_tex_off));
    ExtraMetalTypes::cls_sampler_desc() = objc::register_class("MTLSamplerDescriptor", nsobj, sizeof(ExtraMetalTypes::SamplerDesc));
    objc::register_method(ExtraMetalTypes::cls_sampler_desc(), "init", default_init_imp<ExtraMetalTypes::SamplerDesc>());
    objc::register_method(ExtraMetalTypes::cls_sampler_desc(), "setMinFilter:", reinterpret_cast<objc::IMP>(+[](ExtraMetalTypes::SamplerDesc* s, objc::SEL, uint64_t v) { if (s) s->min_filter = v; }));
    objc::register_method(ExtraMetalTypes::cls_sampler_desc(), "minFilter", reinterpret_cast<objc::IMP>(+[](ExtraMetalTypes::SamplerDesc* s, objc::SEL) -> uint64_t { return s ? s->min_filter : 0; }));
    objc::register_method(ExtraMetalTypes::cls_sampler_desc(), "setMagFilter:", reinterpret_cast<objc::IMP>(+[](ExtraMetalTypes::SamplerDesc* s, objc::SEL, uint64_t v) { if (s) s->mag_filter = v; }));
    objc::register_method(ExtraMetalTypes::cls_sampler_desc(), "magFilter", reinterpret_cast<objc::IMP>(+[](ExtraMetalTypes::SamplerDesc* s, objc::SEL) -> uint64_t { return s ? s->mag_filter : 0; }));
    objc::register_method(ExtraMetalTypes::cls_sampler_desc(), "setMipFilter:", reinterpret_cast<objc::IMP>(+[](ExtraMetalTypes::SamplerDesc* s, objc::SEL, uint64_t v) { if (s) s->mip_filter = v; }));
    objc::register_method(ExtraMetalTypes::cls_sampler_desc(), "mipFilter", reinterpret_cast<objc::IMP>(+[](ExtraMetalTypes::SamplerDesc* s, objc::SEL) -> uint64_t { return s ? s->mip_filter : 0; }));
    objc::register_method(ExtraMetalTypes::cls_sampler_desc(), "setMaxAnisotropy:", reinterpret_cast<objc::IMP>(+[](ExtraMetalTypes::SamplerDesc* s, objc::SEL, uint64_t v) { if (s) s->max_anisotropy = v; }));
    objc::register_method(ExtraMetalTypes::cls_sampler_desc(), "maxAnisotropy", reinterpret_cast<objc::IMP>(+[](ExtraMetalTypes::SamplerDesc* s, objc::SEL) -> uint64_t { return s ? s->max_anisotropy : 1; }));
    objc::register_method(ExtraMetalTypes::cls_sampler_desc(), "setSAddressMode:", reinterpret_cast<objc::IMP>(+[](ExtraMetalTypes::SamplerDesc* s, objc::SEL, uint64_t v) { if (s) s->s_addr = v; }));
    objc::register_method(ExtraMetalTypes::cls_sampler_desc(), "sAddressMode", reinterpret_cast<objc::IMP>(+[](ExtraMetalTypes::SamplerDesc* s, objc::SEL) -> uint64_t { return s ? s->s_addr : 0; }));
    objc::register_method(ExtraMetalTypes::cls_sampler_desc(), "setTAddressMode:", reinterpret_cast<objc::IMP>(+[](ExtraMetalTypes::SamplerDesc* s, objc::SEL, uint64_t v) { if (s) s->t_addr = v; }));
    objc::register_method(ExtraMetalTypes::cls_sampler_desc(), "tAddressMode", reinterpret_cast<objc::IMP>(+[](ExtraMetalTypes::SamplerDesc* s, objc::SEL) -> uint64_t { return s ? s->t_addr : 0; }));
    objc::register_method(ExtraMetalTypes::cls_sampler_desc(), "setRAddressMode:", reinterpret_cast<objc::IMP>(+[](ExtraMetalTypes::SamplerDesc* s, objc::SEL, uint64_t v) { if (s) s->r_addr = v; }));
    objc::register_method(ExtraMetalTypes::cls_sampler_desc(), "rAddressMode", reinterpret_cast<objc::IMP>(+[](ExtraMetalTypes::SamplerDesc* s, objc::SEL) -> uint64_t { return s ? s->r_addr : 0; }));
    objc::register_method(ExtraMetalTypes::cls_sampler_desc(), "setBorderColor:", reinterpret_cast<objc::IMP>(+[](ExtraMetalTypes::SamplerDesc* s, objc::SEL, uint64_t v) { if (s) s->border_color = v; }));
    objc::register_method(ExtraMetalTypes::cls_sampler_desc(), "borderColor", reinterpret_cast<objc::IMP>(+[](ExtraMetalTypes::SamplerDesc* s, objc::SEL) -> uint64_t { return s ? s->border_color : 0; }));
    objc::register_method(ExtraMetalTypes::cls_sampler_desc(), "setNormalizedCoordinates:", reinterpret_cast<objc::IMP>(+[](ExtraMetalTypes::SamplerDesc* s, objc::SEL, bool v) { if (s) s->norm_coords = v; }));
    objc::register_method(ExtraMetalTypes::cls_sampler_desc(), "normalizedCoordinates", reinterpret_cast<objc::IMP>(+[](ExtraMetalTypes::SamplerDesc* s, objc::SEL) -> bool { return s ? s->norm_coords : true; }));
    objc::register_method(ExtraMetalTypes::cls_sampler_desc(), "setLodMinClamp:", reinterpret_cast<objc::IMP>(+[](ExtraMetalTypes::SamplerDesc* s, objc::SEL, float v) { if (s) s->lod_min = v; }));
    objc::register_method(ExtraMetalTypes::cls_sampler_desc(), "lodMinClamp", reinterpret_cast<objc::IMP>(+[](ExtraMetalTypes::SamplerDesc* s, objc::SEL) -> float { return s ? s->lod_min : 0.0f; }));
    objc::register_method(ExtraMetalTypes::cls_sampler_desc(), "setLodMaxClamp:", reinterpret_cast<objc::IMP>(+[](ExtraMetalTypes::SamplerDesc* s, objc::SEL, float v) { if (s) s->lod_max = v; }));
    objc::register_method(ExtraMetalTypes::cls_sampler_desc(), "lodMaxClamp", reinterpret_cast<objc::IMP>(+[](ExtraMetalTypes::SamplerDesc* s, objc::SEL) -> float { return s ? s->lod_max : 1000.0f; }));
    objc::register_method(ExtraMetalTypes::cls_sampler_desc(), "setLodAverage:", reinterpret_cast<objc::IMP>(+[](ExtraMetalTypes::SamplerDesc* s, objc::SEL, bool v) { if (s) s->lod_avg = v; }));
    objc::register_method(ExtraMetalTypes::cls_sampler_desc(), "lodAverage", reinterpret_cast<objc::IMP>(+[](ExtraMetalTypes::SamplerDesc* s, objc::SEL) -> bool { return s ? s->lod_avg : false; }));
    objc::register_method(ExtraMetalTypes::cls_sampler_desc(), "setLodBias:", reinterpret_cast<objc::IMP>(+[](ExtraMetalTypes::SamplerDesc* s, objc::SEL, float v) { if (s) s->lod_bias = v; }));
    objc::register_method(ExtraMetalTypes::cls_sampler_desc(), "lodBias", reinterpret_cast<objc::IMP>(+[](ExtraMetalTypes::SamplerDesc* s, objc::SEL) -> float { return s ? s->lod_bias : 0.0f; }));
    objc::register_method(ExtraMetalTypes::cls_sampler_desc(), "setCompareFunction:", reinterpret_cast<objc::IMP>(+[](ExtraMetalTypes::SamplerDesc* s, objc::SEL, uint64_t v) { if (s) s->compare_fn = v; }));
    objc::register_method(ExtraMetalTypes::cls_sampler_desc(), "compareFunction", reinterpret_cast<objc::IMP>(+[](ExtraMetalTypes::SamplerDesc* s, objc::SEL) -> uint64_t { return s ? s->compare_fn : 0; }));
    objc::register_method(ExtraMetalTypes::cls_sampler_desc(), "setReductionMode:", reinterpret_cast<objc::IMP>(+[](ExtraMetalTypes::SamplerDesc* s, objc::SEL, uint64_t v) { if (s) s->reduction_mode = v; }));
    objc::register_method(ExtraMetalTypes::cls_sampler_desc(), "reductionMode", reinterpret_cast<objc::IMP>(+[](ExtraMetalTypes::SamplerDesc* s, objc::SEL) -> uint64_t { return s ? s->reduction_mode : 0; }));
    objc::register_method(ExtraMetalTypes::cls_sampler_desc(), "setSupportArgumentBuffers:", reinterpret_cast<objc::IMP>(+[](ExtraMetalTypes::SamplerDesc* s, objc::SEL, bool v) { if (s) s->support_arg_buf = v; }));
    objc::register_method(ExtraMetalTypes::cls_sampler_desc(), "supportArgumentBuffers", reinterpret_cast<objc::IMP>(+[](ExtraMetalTypes::SamplerDesc* s, objc::SEL) -> bool { return s ? s->support_arg_buf : false; }));
    objc::register_method(ExtraMetalTypes::cls_sampler_desc(), "setLabel:", reinterpret_cast<objc::IMP>(+[](ExtraMetalTypes::SamplerDesc*, objc::SEL, void*) {}));
    objc::register_method(ExtraMetalTypes::cls_sampler_desc(), "label", reinterpret_cast<objc::IMP>(+[](ExtraMetalTypes::SamplerDesc*, objc::SEL) -> void* { return nullptr; }));

    ExtraMetalTypes::cls_sampler() = objc::register_class("CypMTLSamplerState", nsobj, sizeof(ExtraMetalTypes::SamplerState));
    objc::register_method(ExtraMetalTypes::cls_sampler(), "device", reinterpret_cast<objc::IMP>(+[](ExtraMetalTypes::SamplerState* s, objc::SEL) -> void* { return s ? s->device : nullptr; }));
    objc::register_method(ExtraMetalTypes::cls_sampler(), "setLabel:", reinterpret_cast<objc::IMP>(+[](ExtraMetalTypes::SamplerState*, objc::SEL, void*) {}));
    objc::register_method(ExtraMetalTypes::cls_sampler(), "label", reinterpret_cast<objc::IMP>(+[](ExtraMetalTypes::SamplerState*, objc::SEL) -> void* { return nullptr; }));
    objc::register_method(ExtraMetalTypes::cls_sampler(), "gpuResourceID", reinterpret_cast<objc::IMP>(+[](ExtraMetalTypes::SamplerState* s, objc::SEL) -> uint64_t { return s ? s->gpu_id : 0; }));

    objc::register_method(g_cls_device, "newHeapWithDescriptor:", reinterpret_cast<objc::IMP>(&ExtraMetalTypes::dev_new_heap));
    objc::register_method(g_cls_device, "newSamplerStateWithDescriptor:", reinterpret_cast<objc::IMP>(&ExtraMetalTypes::dev_new_sampler));
    objc::register_method(g_cls_device, "newSharedEvent", reinterpret_cast<objc::IMP>(&ExtraMetalTypes::dev_new_shared_event));

    ExtraMetalTypes::cls_shared_event() = objc::register_class("CypMTLSharedEvent", nsobj, sizeof(ExtraMetalTypes::SharedEvent));
    objc::register_method(ExtraMetalTypes::cls_shared_event(), "device", reinterpret_cast<objc::IMP>(+[](ExtraMetalTypes::SharedEvent* e, objc::SEL) -> void* { return e ? e->device : nullptr; }));
    objc::register_method(ExtraMetalTypes::cls_shared_event(), "signaledValue", reinterpret_cast<objc::IMP>(+[](ExtraMetalTypes::SharedEvent* e, objc::SEL) -> uint64_t { return e ? e->signaled_value.load(std::memory_order_acquire) : 0; }));
    objc::register_method(ExtraMetalTypes::cls_shared_event(), "setSignaledValue:", reinterpret_cast<objc::IMP>(+[](ExtraMetalTypes::SharedEvent* e, objc::SEL, uint64_t v) {
        if (!e) return;
        ev_order::on_cpu_signal(e, v);
        set_shared_event_value(e, &e->signaled_value, v);
    }));
    // Listener blocks run on the GPU completion thread (or immediately when the value is already reached);
    // the MTLSharedEventListener's dispatch queue is not used.
    objc::register_method(ExtraMetalTypes::cls_shared_event(), "notifyListener:atValue:block:", reinterpret_cast<objc::IMP>(+[](ExtraMetalTypes::SharedEvent* e, objc::SEL, void*, uint64_t v, void* block) {
        if (e) add_event_listener(e, &e->signaled_value, v, block);
    }));
    objc::register_method(ExtraMetalTypes::cls_shared_event(), "waitUntilSignaledValue:timeoutMS:", reinterpret_cast<objc::IMP>(+[](ExtraMetalTypes::SharedEvent* e, objc::SEL, uint64_t v, uint64_t ms) -> bool {
        return e && wait_shared_event(&e->signaled_value, v, ms);
    }));
    objc::register_method(ExtraMetalTypes::cls_shared_event(), "newSharedEventHandle", reinterpret_cast<objc::IMP>(+[](ExtraMetalTypes::SharedEvent*, objc::SEL) -> void* { return nullptr; }));
    objc::register_method(ExtraMetalTypes::cls_shared_event(), "setLabel:", reinterpret_cast<objc::IMP>(+[](ExtraMetalTypes::SharedEvent*, objc::SEL, void*) {}));
    objc::register_method(ExtraMetalTypes::cls_shared_event(), "label", reinterpret_cast<objc::IMP>(+[](ExtraMetalTypes::SharedEvent*, objc::SEL) -> void* { return nullptr; }));

    objc::register_method(g_cls_device, "newRenderPipelineStateWithDescriptor:error:", reinterpret_cast<objc::IMP>(&dev_new_render_pso));
    objc::register_method(g_cls_device, "newComputePipelineStateWithFunction:error:", reinterpret_cast<objc::IMP>(&dev_new_compute_pso));
    objc::register_method(g_cls_device, "newComputePipelineStateWithDescriptor:options:reflection:error:", reinterpret_cast<objc::IMP>(&ExtraMetalTypes::dev_new_compute_pso_desc));
    objc::register_method(g_cls_device, "newComputePipelineStateWithDescriptor:error:", reinterpret_cast<objc::IMP>(&ExtraMetalTypes::dev_new_compute_pso_desc_simple));
    objc::register_method(g_cls_device, "newDepthStencilStateWithDescriptor:", reinterpret_cast<objc::IMP>(&ExtraMetalTypes::dev_new_depth_stencil));

    ExtraMetalTypes::cls_stencil_desc() = objc::register_class("MTLStencilDescriptor", nsobj, sizeof(ExtraMetalTypes::StencilDesc));
    objc::register_method(ExtraMetalTypes::cls_stencil_desc(), "init", default_init_imp<ExtraMetalTypes::StencilDesc>());
    objc::register_method(ExtraMetalTypes::cls_stencil_desc(), "setStencilCompareFunction:", reinterpret_cast<objc::IMP>(+[](ExtraMetalTypes::StencilDesc* s, objc::SEL, uint64_t v) { if (s) s->stencil_cmp = v; }));
    objc::register_method(ExtraMetalTypes::cls_stencil_desc(), "stencilCompareFunction", reinterpret_cast<objc::IMP>(+[](ExtraMetalTypes::StencilDesc* s, objc::SEL) -> uint64_t { return s ? s->stencil_cmp : 7; }));
    objc::register_method(ExtraMetalTypes::cls_stencil_desc(), "setStencilFailureOperation:", reinterpret_cast<objc::IMP>(+[](ExtraMetalTypes::StencilDesc* s, objc::SEL, uint64_t v) { if (s) s->stencil_fail = v; }));
    objc::register_method(ExtraMetalTypes::cls_stencil_desc(), "setDepthFailureOperation:", reinterpret_cast<objc::IMP>(+[](ExtraMetalTypes::StencilDesc* s, objc::SEL, uint64_t v) { if (s) s->depth_fail = v; }));
    objc::register_method(ExtraMetalTypes::cls_stencil_desc(), "setDepthStencilPassOperation:", reinterpret_cast<objc::IMP>(+[](ExtraMetalTypes::StencilDesc* s, objc::SEL, uint64_t v) { if (s) s->pass_op = v; }));
    objc::register_method(ExtraMetalTypes::cls_stencil_desc(), "setReadMask:", reinterpret_cast<objc::IMP>(+[](ExtraMetalTypes::StencilDesc* s, objc::SEL, uint32_t v) { if (s) s->read_mask = v; }));
    objc::register_method(ExtraMetalTypes::cls_stencil_desc(), "setWriteMask:", reinterpret_cast<objc::IMP>(+[](ExtraMetalTypes::StencilDesc* s, objc::SEL, uint32_t v) { if (s) s->write_mask = v; }));

    ExtraMetalTypes::cls_ds_desc() = objc::register_class("MTLDepthStencilDescriptor", nsobj, sizeof(ExtraMetalTypes::DepthStencilDesc));
    objc::register_method(ExtraMetalTypes::cls_ds_desc(), "init", default_init_imp<ExtraMetalTypes::DepthStencilDesc>());
    objc::register_method(ExtraMetalTypes::cls_ds_desc(), "setDepthCompareFunction:", reinterpret_cast<objc::IMP>(+[](ExtraMetalTypes::DepthStencilDesc* d, objc::SEL, uint64_t v) { if (d) d->depth_cmp = v; }));
    objc::register_method(ExtraMetalTypes::cls_ds_desc(), "depthCompareFunction", reinterpret_cast<objc::IMP>(+[](ExtraMetalTypes::DepthStencilDesc* d, objc::SEL) -> uint64_t { return d ? d->depth_cmp : 7; }));
    objc::register_method(ExtraMetalTypes::cls_ds_desc(), "setDepthWriteEnabled:", reinterpret_cast<objc::IMP>(+[](ExtraMetalTypes::DepthStencilDesc* d, objc::SEL, bool v) { if (d) d->depth_write = v; }));
    objc::register_method(ExtraMetalTypes::cls_ds_desc(), "isDepthWriteEnabled", reinterpret_cast<objc::IMP>(+[](ExtraMetalTypes::DepthStencilDesc* d, objc::SEL) -> bool { return d ? d->depth_write : false; }));
    objc::register_method(ExtraMetalTypes::cls_ds_desc(), "setFrontFaceStencil:", reinterpret_cast<objc::IMP>(+[](ExtraMetalTypes::DepthStencilDesc* d, objc::SEL, ExtraMetalTypes::StencilDesc* s) { if (d) ExtraMetalTypes::ds_desc_set_face(d, false, s); }));
    objc::register_method(ExtraMetalTypes::cls_ds_desc(), "frontFaceStencil", reinterpret_cast<objc::IMP>(+[](ExtraMetalTypes::DepthStencilDesc* d, objc::SEL) -> void* { return d ? ExtraMetalTypes::ds_desc_face(d, false) : nullptr; }));
    objc::register_method(ExtraMetalTypes::cls_ds_desc(), "setBackFaceStencil:", reinterpret_cast<objc::IMP>(+[](ExtraMetalTypes::DepthStencilDesc* d, objc::SEL, ExtraMetalTypes::StencilDesc* s) { if (d) ExtraMetalTypes::ds_desc_set_face(d, true, s); }));
    objc::register_method(ExtraMetalTypes::cls_ds_desc(), "backFaceStencil", reinterpret_cast<objc::IMP>(+[](ExtraMetalTypes::DepthStencilDesc* d, objc::SEL) -> void* { return d ? ExtraMetalTypes::ds_desc_face(d, true) : nullptr; }));
    objc::register_method(ExtraMetalTypes::cls_ds_desc(), "setLabel:", reinterpret_cast<objc::IMP>(+[](ExtraMetalTypes::DepthStencilDesc*, objc::SEL, void*) {}));

    ExtraMetalTypes::cls_ds_state() = objc::register_class("CypMTLDepthStencilState", nsobj, sizeof(ExtraMetalTypes::DepthStencilState));
    objc::register_method(ExtraMetalTypes::cls_ds_state(), "device", reinterpret_cast<objc::IMP>(+[](ExtraMetalTypes::DepthStencilState* s, objc::SEL) -> void* { return s ? s->device : nullptr; }));
    objc::register_method(ExtraMetalTypes::cls_ds_state(), "label", reinterpret_cast<objc::IMP>(+[](ExtraMetalTypes::DepthStencilState*, objc::SEL) -> void* { return nullptr; }));

    ExtraMetalTypes::cls_compute_desc() = objc::register_class("MTLComputePipelineDescriptor", nsobj, sizeof(ExtraMetalTypes::ComputePipelineDesc));
    objc::register_method(ExtraMetalTypes::cls_compute_desc(), "init", default_init_imp<ExtraMetalTypes::ComputePipelineDesc>());
    objc::register_method(ExtraMetalTypes::cls_compute_desc(), "setComputeFunction:", reinterpret_cast<objc::IMP>(+[](ExtraMetalTypes::ComputePipelineDesc* d, objc::SEL, CypMTLFunction* fn) {
        if (!d) return;
        hold_function(d->compute_fn, fn);  // strong reference, as in Metal
        objc::set_object_dtor(d, &ExtraMetalTypes::cpd_dtor);
    }));
    objc::register_method(ExtraMetalTypes::cls_compute_desc(), "setLinkedFunctions:", reinterpret_cast<objc::IMP>(+[](ExtraMetalTypes::ComputePipelineDesc* d, objc::SEL, objc::ObjcObject* l) {
        if (!d || d->linked == l) return;
        if (l) objc::retain_object(l);
        if (d->linked) objc::release_object(d->linked);
        d->linked = l;
        objc::set_object_dtor(d, &ExtraMetalTypes::cpd_dtor);
    }));
    objc::register_method(ExtraMetalTypes::cls_compute_desc(), "linkedFunctions", reinterpret_cast<objc::IMP>(+[](ExtraMetalTypes::ComputePipelineDesc* d, objc::SEL) -> void* { return d ? d->linked : nullptr; }));
    // The depth of calls through function pointers: the translator inlines them, there is no stack to size.
    objc::register_method(ExtraMetalTypes::cls_compute_desc(), "setMaxCallStackDepth:", reinterpret_cast<objc::IMP>(+[](ExtraMetalTypes::ComputePipelineDesc*, objc::SEL, uint64_t) {}));
    objc::register_method(ExtraMetalTypes::cls_compute_desc(), "computeFunction", reinterpret_cast<objc::IMP>(+[](ExtraMetalTypes::ComputePipelineDesc* d, objc::SEL) -> void* { return d ? d->compute_fn : nullptr; }));
    objc::register_method(ExtraMetalTypes::cls_compute_desc(), "setThreadGroupSizeIsMultipleOfThreadExecutionWidth:", reinterpret_cast<objc::IMP>(+[](ExtraMetalTypes::ComputePipelineDesc* d, objc::SEL, bool v) { if (d) d->thread_group_size_is_multiple = v; }));
    objc::register_method(ExtraMetalTypes::cls_compute_desc(), "setMaxTotalThreadsPerThreadgroup:", reinterpret_cast<objc::IMP>(+[](ExtraMetalTypes::ComputePipelineDesc* d, objc::SEL, uint64_t v) { if (d) d->max_total_threads = v; }));
    objc::register_method(ExtraMetalTypes::cls_compute_desc(), "setLabel:", reinterpret_cast<objc::IMP>(+[](ExtraMetalTypes::ComputePipelineDesc*, objc::SEL, void*) {}));
    objc::register_method(ExtraMetalTypes::cls_compute_desc(), "reset", reinterpret_cast<objc::IMP>(+[](ExtraMetalTypes::ComputePipelineDesc* d, objc::SEL) { if (d) { ExtraMetalTypes::cpd_dtor(d); d->thread_group_size_is_multiple = false; d->max_total_threads = 1024; } }));

    g_cls_buffer = objc::register_class("CypMTLBuffer", nsobj, sizeof(CypMTLBuffer));
    objc::register_method(g_cls_buffer, "contents", reinterpret_cast<objc::IMP>(&buf_contents));
    objc::register_method(g_cls_buffer, "length", reinterpret_cast<objc::IMP>(&buf_length));
    objc::register_method(g_cls_buffer, "allocatedSize", reinterpret_cast<objc::IMP>(&buf_allocated_size));
    // makeAliasable / isAliasable: the range of a buffer placed in a heap goes back to the heap (heapmem).
    objc::register_method(g_cls_buffer, "makeAliasable", reinterpret_cast<objc::IMP>(+[](CypMTLBuffer* b, objc::SEL) {
        stage0::make_aliasable(b);
        if (b) heapmem::make_aliasable(heapmem::handle_of(b->vk_buf.buffer));
    }));
    objc::register_method(g_cls_buffer, "isAliasable", reinterpret_cast<objc::IMP>(+[](CypMTLBuffer* b, objc::SEL) -> bool {
        return b && heapmem::is_aliasable(heapmem::handle_of(b->vk_buf.buffer));
    }));
    objc::register_method(g_cls_buffer, "gpuAddress", reinterpret_cast<objc::IMP>(&buf_gpu_address));
    objc::register_method(g_cls_buffer, "didModifyRange:", reinterpret_cast<objc::IMP>(&buf_did_modify));
    objc::register_method(g_cls_buffer, "device", reinterpret_cast<objc::IMP>(+[](CypMTLBuffer* b, objc::SEL) -> void* { return b ? b->device : nullptr; }));
    objc::register_method(g_cls_buffer, "storageMode", reinterpret_cast<objc::IMP>(+[](CypMTLBuffer* b, objc::SEL) -> uint64_t { return b ? ((b->options >> 4) & 0xFULL) : 0; }));
    objc::register_method(g_cls_buffer, "cpuCacheMode", reinterpret_cast<objc::IMP>(+[](CypMTLBuffer* b, objc::SEL) -> uint64_t { return b ? (b->options & 0xFULL) : 0; }));
    objc::register_method(g_cls_buffer, "hazardTrackingMode", reinterpret_cast<objc::IMP>(+[](CypMTLBuffer* b, objc::SEL) -> uint64_t { return b ? ((b->options >> 8) & 0x3ULL) : 0; }));
    objc::register_method(g_cls_buffer, "resourceOptions", reinterpret_cast<objc::IMP>(+[](CypMTLBuffer* b, objc::SEL) -> uint64_t { return b ? b->options : 0; }));
    // The label only feeds the GPU-fault report (which buffer holds a faulting address / bad pointer).
    objc::register_method(g_cls_buffer, "setLabel:", reinterpret_cast<objc::IMP>(+[](CypMTLBuffer* b, objc::SEL, void* ns) {
        if (!b || !ns || !b->vk_buf.device_address) return;
        const auto* s = static_cast<const char*>(objc::cyp_objc_msgSend(ns, objc::register_selector("UTF8String")));
        if (!s || !*s) return;
        std::lock_guard lock(g_buf_range_mtx);
        auto it = g_buf_ranges.find(b->vk_buf.device_address);
        if (it != g_buf_ranges.end()) {
            it->second.label = "MTLBuffer '" + std::string(s, strnlen(s, 96)) + "' (len=" + std::to_string(it->second.size) + ")";
        }
    }));
    objc::register_method(g_cls_buffer, "label", reinterpret_cast<objc::IMP>(+[](CypMTLBuffer*, objc::SEL) -> void* { return nullptr; }));
    objc::register_method(g_cls_buffer, "setPurgeableState:", reinterpret_cast<objc::IMP>(+[](CypMTLBuffer* b, objc::SEL, uint64_t s) -> uint64_t { return note_set_purgeable(0, b, s); }));
    objc::register_method(g_cls_buffer, "newTextureWithDescriptor:offset:bytesPerRow:", reinterpret_cast<objc::IMP>(+[](CypMTLBuffer* b, objc::SEL, CypMTLTextureDescriptor* td, uint64_t off, uint64_t bpr) -> void* {
        // Texture buffers alias the buffer memory; other (linear 2D) textures still get their own image.
        if (td && td->texture_type != 9) {
            static std::atomic<uint32_t> s_log{0};
            if (s_log.fetch_add(1, std::memory_order_relaxed) < 40) {
                CYP_LOGW(kTag, "MTLBuffer(len=%llu) newTextureWithDescriptor: linear type=%llu %s %llux%llu at +0x%llx "
                         "bytesPerRow=%llu usage=0x%llx: NOT aliased (own image; later buffer writes are not seen)",
                         static_cast<unsigned long long>(b ? b->vk_buf.size : 0),
                         static_cast<unsigned long long>(td->texture_type), mtl_pixel_format_name(td->pixel_format),
                         static_cast<unsigned long long>(td->width), static_cast<unsigned long long>(td->height),
                         static_cast<unsigned long long>(off), static_cast<unsigned long long>(bpr),
                         static_cast<unsigned long long>(td->usage));
            }
        }
        t_tbuf_backing = b;
        t_tbuf_backing_off = off;
        void* t = dev_new_texture(b ? b->device : g_default_device, nullptr, td);
        t_tbuf_backing = nullptr;
        t_tbuf_backing_off = 0;
        return t;
    }));

    register_metalfx_classes(nsobj);

    g_cls_tex_desc = objc::register_class("MTLTextureDescriptor", nsobj, sizeof(CypMTLTextureDescriptor));
    objc::register_method(g_cls_tex_desc, "init", default_init_imp<CypMTLTextureDescriptor>());
    // +0 convenience constructors: the caller's autorelease pool owns the descriptor.
    objc::register_class_method(g_cls_tex_desc, "texture2DDescriptorWithPixelFormat:width:height:mipmapped:",
        reinterpret_cast<objc::IMP>(+[](objc::ObjcClass* c, objc::SEL s, uint64_t fmt, uint64_t w, uint64_t h, bool m) -> void* {
            return objc::autorelease_object(static_cast<objc::ObjcObject*>(texdesc_2d(c, s, fmt, w, h, m)));
        }));
    objc::register_class_method(g_cls_tex_desc, "textureCubeDescriptorWithPixelFormat:size:mipmapped:",
        reinterpret_cast<objc::IMP>(+[](objc::ObjcClass* c, objc::SEL s, uint64_t fmt, uint64_t size, bool m) -> void* {
            return objc::autorelease_object(static_cast<objc::ObjcObject*>(texdesc_cube(c, s, fmt, size, m)));
        }));
    objc::register_class_method(g_cls_tex_desc, "textureBufferDescriptorWithPixelFormat:width:resourceOptions:usage:",
        reinterpret_cast<objc::IMP>(+[](objc::ObjcClass* c, objc::SEL s, uint64_t fmt, uint64_t w, uint64_t opts, uint64_t usage) -> void* {
            return objc::autorelease_object(static_cast<objc::ObjcObject*>(texdesc_buf(c, s, fmt, w, opts, usage)));
        }));
    objc::register_method(g_cls_tex_desc, "setTextureType:", reinterpret_cast<objc::IMP>(+[](CypMTLTextureDescriptor* d, objc::SEL, uint64_t v) { if (d) d->texture_type = v; }));
    objc::register_method(g_cls_tex_desc, "textureType", reinterpret_cast<objc::IMP>(+[](CypMTLTextureDescriptor* d, objc::SEL) -> uint64_t { return d ? d->texture_type : 2; }));
    objc::register_method(g_cls_tex_desc, "setPixelFormat:", reinterpret_cast<objc::IMP>(+[](CypMTLTextureDescriptor* d, objc::SEL, uint64_t v) { if (d) d->pixel_format = v; }));
    objc::register_method(g_cls_tex_desc, "pixelFormat", reinterpret_cast<objc::IMP>(+[](CypMTLTextureDescriptor* d, objc::SEL) -> uint64_t { return d ? d->pixel_format : 0; }));
    objc::register_method(g_cls_tex_desc, "setWidth:", reinterpret_cast<objc::IMP>(+[](CypMTLTextureDescriptor* d, objc::SEL, uint64_t v) { if (d) d->width = v; }));
    objc::register_method(g_cls_tex_desc, "width", reinterpret_cast<objc::IMP>(+[](CypMTLTextureDescriptor* d, objc::SEL) -> uint64_t { return d ? d->width : 1; }));
    objc::register_method(g_cls_tex_desc, "setHeight:", reinterpret_cast<objc::IMP>(+[](CypMTLTextureDescriptor* d, objc::SEL, uint64_t v) { if (d) d->height = v; }));
    objc::register_method(g_cls_tex_desc, "height", reinterpret_cast<objc::IMP>(+[](CypMTLTextureDescriptor* d, objc::SEL) -> uint64_t { return d ? d->height : 1; }));
    objc::register_method(g_cls_tex_desc, "setDepth:", reinterpret_cast<objc::IMP>(+[](CypMTLTextureDescriptor* d, objc::SEL, uint64_t v) { if (d) d->depth = v; }));
    objc::register_method(g_cls_tex_desc, "depth", reinterpret_cast<objc::IMP>(+[](CypMTLTextureDescriptor* d, objc::SEL) -> uint64_t { return d ? d->depth : 1; }));
    objc::register_method(g_cls_tex_desc, "setMipmapLevelCount:", reinterpret_cast<objc::IMP>(+[](CypMTLTextureDescriptor* d, objc::SEL, uint64_t v) { if (d) d->mipmap_level_count = v; }));
    objc::register_method(g_cls_tex_desc, "mipmapLevelCount", reinterpret_cast<objc::IMP>(+[](CypMTLTextureDescriptor* d, objc::SEL) -> uint64_t { return d ? d->mipmap_level_count : 1; }));
    objc::register_method(g_cls_tex_desc, "setArrayLength:", reinterpret_cast<objc::IMP>(+[](CypMTLTextureDescriptor* d, objc::SEL, uint64_t v) { if (d) d->array_length = v; }));
    objc::register_method(g_cls_tex_desc, "arrayLength", reinterpret_cast<objc::IMP>(+[](CypMTLTextureDescriptor* d, objc::SEL) -> uint64_t { return d ? d->array_length : 1; }));
    objc::register_method(g_cls_tex_desc, "setSampleCount:", reinterpret_cast<objc::IMP>(+[](CypMTLTextureDescriptor* d, objc::SEL, uint64_t v) { if (d) d->sample_count = v; }));
    objc::register_method(g_cls_tex_desc, "sampleCount", reinterpret_cast<objc::IMP>(+[](CypMTLTextureDescriptor* d, objc::SEL) -> uint64_t { return d ? d->sample_count : 1; }));
    objc::register_method(g_cls_tex_desc, "setCpuCacheMode:", reinterpret_cast<objc::IMP>(+[](CypMTLTextureDescriptor* d, objc::SEL, uint64_t v) { if (d) d->resource_options = (d->resource_options & ~0xFULL) | (v & 0xFULL); }));
    objc::register_method(g_cls_tex_desc, "cpuCacheMode", reinterpret_cast<objc::IMP>(+[](CypMTLTextureDescriptor* d, objc::SEL) -> uint64_t { return d ? (d->resource_options & 0xFULL) : 0; }));
    objc::register_method(g_cls_tex_desc, "setStorageMode:", reinterpret_cast<objc::IMP>(+[](CypMTLTextureDescriptor* d, objc::SEL, uint64_t v) { if (d) d->resource_options = (d->resource_options & ~0xF0ULL) | ((v & 0xFULL) << 4); }));
    objc::register_method(g_cls_tex_desc, "storageMode", reinterpret_cast<objc::IMP>(+[](CypMTLTextureDescriptor* d, objc::SEL) -> uint64_t { return d ? ((d->resource_options >> 4) & 0xFULL) : 0; }));
    objc::register_method(g_cls_tex_desc, "setHazardTrackingMode:", reinterpret_cast<objc::IMP>(+[](CypMTLTextureDescriptor* d, objc::SEL, uint64_t v) { if (d) d->resource_options = (d->resource_options & ~0x300ULL) | ((v & 0x3ULL) << 8); }));
    objc::register_method(g_cls_tex_desc, "hazardTrackingMode", reinterpret_cast<objc::IMP>(+[](CypMTLTextureDescriptor* d, objc::SEL) -> uint64_t { return d ? ((d->resource_options >> 8) & 0x3ULL) : 0; }));
    objc::register_method(g_cls_tex_desc, "setResourceOptions:", reinterpret_cast<objc::IMP>(+[](CypMTLTextureDescriptor* d, objc::SEL, uint64_t v) { if (d) d->resource_options = v; }));
    objc::register_method(g_cls_tex_desc, "resourceOptions", reinterpret_cast<objc::IMP>(+[](CypMTLTextureDescriptor* d, objc::SEL) -> uint64_t { return d ? d->resource_options : 0; }));
    objc::register_method(g_cls_tex_desc, "setUsage:", reinterpret_cast<objc::IMP>(&texdesc_set_usage));
    objc::register_method(g_cls_tex_desc, "usage", reinterpret_cast<objc::IMP>(+[](CypMTLTextureDescriptor* d, objc::SEL) -> uint64_t { return d ? d->usage : 1; }));
    objc::register_method(g_cls_tex_desc, "setAllowGPUOptimizedContents:", reinterpret_cast<objc::IMP>(+[](CypMTLTextureDescriptor* d, objc::SEL, bool v) { if (d) d->allow_gpu_opt = v; }));
    objc::register_method(g_cls_tex_desc, "allowGPUOptimizedContents", reinterpret_cast<objc::IMP>(+[](CypMTLTextureDescriptor* d, objc::SEL) -> bool { return d ? d->allow_gpu_opt : true; }));
    objc::register_method(g_cls_tex_desc, "copyWithZone:", reinterpret_cast<objc::IMP>(+[](CypMTLTextureDescriptor* s, objc::SEL, void*) -> void* {
        auto* d = static_cast<CypMTLTextureDescriptor*>(objc::alloc_object(g_cls_tex_desc, sizeof(CypMTLTextureDescriptor)));
        if (s) { objc::ObjcObject base = *static_cast<objc::ObjcObject*>(d); *d = *s; *static_cast<objc::ObjcObject*>(d) = base; }
        return d;
    }));

    g_cls_texture = objc::register_class("CypMTLTexture", nsobj, sizeof(CypMTLTexture));
    objc::register_method(g_cls_texture, "device", reinterpret_cast<objc::IMP>(+[](CypMTLTexture* t, objc::SEL) -> void* { return t ? t->device : nullptr; }));
    objc::register_method(g_cls_texture, "width", reinterpret_cast<objc::IMP>(&tex_width));
    objc::register_method(g_cls_texture, "height", reinterpret_cast<objc::IMP>(&tex_height));
    objc::register_method(g_cls_texture, "depth", reinterpret_cast<objc::IMP>(&tex_depth));
    objc::register_method(g_cls_texture, "mipmapLevelCount", reinterpret_cast<objc::IMP>(&tex_mipmap_level_count));
    objc::register_method(g_cls_texture, "arrayLength", reinterpret_cast<objc::IMP>(&tex_array_length));
    objc::register_method(g_cls_texture, "sampleCount", reinterpret_cast<objc::IMP>(+[](CypMTLTexture* t, objc::SEL) -> uint64_t { return t ? t->sample_count : 1; }));
    objc::register_method(g_cls_texture, "textureType", reinterpret_cast<objc::IMP>(+[](CypMTLTexture* t, objc::SEL) -> uint64_t { return t ? t->texture_type : 2; }));
    objc::register_method(g_cls_texture, "usage", reinterpret_cast<objc::IMP>(+[](CypMTLTexture* t, objc::SEL) -> uint64_t { return t ? t->usage : 0; }));
    objc::register_method(g_cls_texture, "storageMode", reinterpret_cast<objc::IMP>(+[](CypMTLTexture* t, objc::SEL) -> uint64_t { return t ? ((t->resource_options >> 4) & 0xFULL) : 0; }));
    objc::register_method(g_cls_texture, "cpuCacheMode", reinterpret_cast<objc::IMP>(+[](CypMTLTexture* t, objc::SEL) -> uint64_t { return t ? (t->resource_options & 0xFULL) : 0; }));
    objc::register_method(g_cls_texture, "hazardTrackingMode", reinterpret_cast<objc::IMP>(+[](CypMTLTexture* t, objc::SEL) -> uint64_t { return t ? ((t->resource_options >> 8) & 0x3ULL) : 0; }));
    objc::register_method(g_cls_texture, "resourceOptions", reinterpret_cast<objc::IMP>(+[](CypMTLTexture* t, objc::SEL) -> uint64_t { return t ? t->resource_options : 0; }));
    objc::register_method(g_cls_texture, "pixelFormat", reinterpret_cast<objc::IMP>(&tex_pixel_format));
    objc::register_method(g_cls_texture, "gpuResourceID", reinterpret_cast<objc::IMP>(+[](CypMTLTexture* t, objc::SEL) -> uint64_t { return t ? t->gpu_id : 0; }));
    objc::register_method(g_cls_texture, "newTextureViewWithPixelFormat:", reinterpret_cast<objc::IMP>(&tex_new_view_fmt));
    objc::register_method(g_cls_texture, "newTextureViewWithPixelFormat:textureType:levels:slices:", reinterpret_cast<objc::IMP>(&tex_new_view));
    static auto upload_tex_region = +[](
        CypMTLTexture* t, MTLRegion region, uint64_t level, uint64_t slice,
        const void* bytes, uint64_t bytes_per_row, uint64_t bytes_per_image) {
        if (t && t->tbuf_host && bytes && t->tbuf_bpp) {
            // Texture buffer: plain copy into the backing memory (1D: origin.x / size.width in elements).
            const uint64_t at = region.origin.x * t->tbuf_bpp;
            const uint64_t n = region.size.width * t->tbuf_bpp;
            if (at < t->tbuf_bytes) std::memcpy(t->tbuf_host + at, bytes, static_cast<size_t>(std::min(n, t->tbuf_bytes - at)));
            return;
        }
        if (t && bytes) {
            log_video_sized_upload(t->vk_img.image == VK_NULL_HANDLE ? "replaceRegion (NO IMAGE)" : "replaceRegion", t,
                                   region.size.width, region.size.height, static_cast<const uint8_t*>(bytes), bytes_per_row);
        }
        if (!t || !bytes || !g_vk || g_vk->device() == VK_NULL_HANDLE ||
            t->vk_img.image == VK_NULL_HANDLE || region.size.width == 0 || region.size.height == 0) {
            return;
        }
        // BC texture stored decoded (driver without BC, metal_runtime_bcn.inl): one staging buffer holds the blocks
        // and, after them, the decoded texels; the decode is recorded into the init batch now, its copy is queued
        // like every replaceRegion copy (the batch's pre-copy barrier orders the shader's writes before it).
        if (bcn::Kind bk; bcn::upload_kind(t, bk)) {
            const bool is3d = t->vk_img.depth > 1;
            const uint32_t dn = is3d ? static_cast<uint32_t>(std::max<uint64_t>(1, region.size.depth)) : 1u;
            bcn::Job job;
            uint64_t in_bytes = 0;
            // Planned with address 0 for the checks; the staging address is filled in below.
            const uint64_t out_bytes = bcn::plan(bk, 0, bytes_per_row, is3d ? bytes_per_image : 0, region.size.width,
                                                 region.size.height, dn, job, in_bytes);
            const VkPipeline pipe = out_bytes ? bcn::pipeline() : VK_NULL_HANDLE;
            if (pipe == VK_NULL_HANDLE) return;  // logged
            const uint64_t out_off = (in_bytes + 255) & ~uint64_t(255);
            vk::VkAllocatedBuffer staging{};
            if (!staging_acquire(out_off + out_bytes, staging) || staging.device_address == 0) {
                if (staging.buffer != VK_NULL_HANDLE) staging_recycle(staging);
                bcn::g_stat_skipped.fetch_add(1, std::memory_order_relaxed);
                return;
            }
            std::memcpy(staging.mapped, bytes, static_cast<size_t>(in_bytes));
            job.src_addr = staging.device_address;
            job.dst_addr = staging.device_address + out_off;
            VkBufferImageCopy bic{};
            bic.bufferOffset = out_off;
            bic.bufferRowLength = job.blocks_x * 4u;
            bic.bufferImageHeight = job.blocks_y * 4u;
            bic.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, t->view_base_mip + static_cast<uint32_t>(level),
                                    is3d ? 0u : t->view_base_layer + static_cast<uint32_t>(slice), 1};
            bic.imageOffset = {static_cast<int32_t>(region.origin.x), static_cast<int32_t>(region.origin.y),
                               is3d ? static_cast<int32_t>(region.origin.z) : 0};
            bic.imageExtent = {static_cast<uint32_t>(region.size.width), static_cast<uint32_t>(region.size.height), dn};
            {
                SharedOrExclusive rec_lock(legacy_recording_lock(), kExReplaceRegion);
                std::lock_guard init_lock(g_init_mtx);
                const VkCommandBuffer ic = init_cmd_locked();
                if (ic == VK_NULL_HANDLE) {  // logged by init_begin_locked
                    g_init_staging.push_back(staging);
                    return;
                }
                bcn::record(ic, pipe, job);
                init_image_upload_locked(t->vk_img.image, VK_IMAGE_ASPECT_COLOR_BIT, t->vk_img.mip_levels,
                                         t->vk_img.array_layers, layout_now(t->vk_img), tex_home_layout(t),
                                         staging.buffer, bic);
                g_init_staging.push_back(staging);
                set_layout(t->vk_img, tex_home_layout(t));
            }
            bcn::note("replaceRegion", bk, job, in_bytes, out_bytes,
                      bcn::g_stat_replace.fetch_add(1, std::memory_order_relaxed) + 1);
            return;
        }
        uint32_t blk_bytes = 4, blk_dim = 1;
        vk_format_block_info(t->vk_img.format, blk_bytes, blk_dim);
        uint64_t row_blocks = std::max<uint64_t>(1, (region.size.width + blk_dim - 1) / blk_dim);
        uint64_t col_blocks = std::max<uint64_t>(1, (region.size.height + blk_dim - 1) / blk_dim);
        uint64_t packed_bpr = row_blocks * blk_bytes;
        uint64_t bpr = bytes_per_row ? bytes_per_row : packed_bpr;
        // 3D textures: region.size.depth slices, each bytes_per_image apart.
        const bool is_3d_img = t->vk_img.depth > 1;
        uint64_t depth_n = is_3d_img ? std::max<uint64_t>(1, region.size.depth) : 1;
        uint64_t img_stride = bytes_per_image ? bytes_per_image : (bpr * col_blocks);
        uint64_t copy_bytes = img_stride * (depth_n - 1) + std::min(img_stride, bpr * col_blocks);
        if (copy_bytes == 0) return;

        vk::VkAllocatedBuffer staging{};
        if (!staging_acquire(copy_bytes, staging)) return;
        std::memcpy(staging.mapped, bytes, static_cast<size_t>(copy_bytes));

        VkBufferImageCopy bic{};
        bic.bufferOffset = 0;
        if (bpr >= packed_bpr && (bpr % blk_bytes) == 0) {
            bic.bufferRowLength = static_cast<uint32_t>((bpr / blk_bytes) * blk_dim);
        }
        if (depth_n > 1 && bpr > 0 && (img_stride % bpr) == 0) {
            bic.bufferImageHeight = static_cast<uint32_t>((img_stride / bpr) * blk_dim);
        }
        // Level and slice are relative to `t`, which may be a view (until 0.1.184 they addressed its parent image).
        if (t->view_base_mip || t->view_base_layer) {
            g_stat_tex_copy[kTcUploadViews].fetch_add(1, std::memory_order_relaxed);
        }
        // Depth / stencil textures (Shared ones on Apple silicon): the copy addresses the depth aspect (stencil for
        // Stencil8), the layout transitions every aspect of the format. Until 0.1.214 both used the color aspect.
        const VkImageAspectFlags bar_aspect = vk_attachment_aspect(t->vk_img.format);
        const VkImageAspectFlags copy_aspect = !vk_format_is_depth(t->vk_img.format) ? VK_IMAGE_ASPECT_COLOR_BIT
                                               : vk_format_has_depth(t->vk_img.format) ? VK_IMAGE_ASPECT_DEPTH_BIT
                                                                                       : VK_IMAGE_ASPECT_STENCIL_BIT;
        bic.imageSubresource = {copy_aspect, t->view_base_mip + static_cast<uint32_t>(level),
                                is_3d_img ? 0u : t->view_base_layer + static_cast<uint32_t>(slice), 1};
        bic.imageOffset = {
            static_cast<int32_t>(region.origin.x), static_cast<int32_t>(region.origin.y),
            is_3d_img ? static_cast<int32_t>(region.origin.z) : 0};
        bic.imageExtent = {
            static_cast<uint32_t>(region.size.width), static_cast<uint32_t>(region.size.height),
            static_cast<uint32_t>(depth_n)};

        {
            // Recorded into the init batch: no vkQueueWaitIdle; the staging buffer is freed once the
            // batch's fence signals. The init batch has g_init_mtx since 2026-11-30 (docs/runtime-audit.md step 2.3;
            // g_vk_cmd_mtx exclusively until then, and still in legacy lock mode). The recording lock is held shared
            // (no recording target): only exclusive sections move a tracked layout away from the home layout
            // (blit_needs_exclusive), so the layout read here is the one every recorder sees. It is read and set
            // atomically: recording-mode threads (render pass begin, blits) read it at the same time; until 0.1.214 it
            // was set after the lock with a plain store.
            SharedOrExclusive rec_lock(legacy_recording_lock(), kExReplaceRegion);
            std::lock_guard init_lock(g_init_mtx);
            init_image_upload_locked(t->vk_img.image, bar_aspect, t->vk_img.mip_levels,
                                     t->vk_img.array_layers, layout_now(t->vk_img), tex_home_layout(t),
                                     staging.buffer, bic);
            g_init_staging.push_back(staging);
            set_layout(t->vk_img, tex_home_layout(t));
        }

        uint64_t uc = g_upload_log_count.fetch_add(1, std::memory_order_relaxed) + 1;
        if (uc <= 5) {
            CYP_LOGI(kTag, "Upload #%llu: replaceRegion %llux%llu mip=%llu slice=%llu fmt=%d (%llu bytes)",
                     static_cast<unsigned long long>(uc),
                     static_cast<unsigned long long>(region.size.width),
                     static_cast<unsigned long long>(region.size.height),
                     static_cast<unsigned long long>(level),
                     static_cast<unsigned long long>(slice),
                     static_cast<int>(t->vk_img.format),
                     static_cast<unsigned long long>(copy_bytes));
        }
    };
    objc::register_method(g_cls_texture, "replaceRegion:mipmapLevel:slice:withBytes:bytesPerRow:bytesPerImage:",
        reinterpret_cast<objc::IMP>(+[](CypMTLTexture* t, objc::SEL, MTLRegion r, uint64_t lvl, uint64_t sl, const void* bytes, uint64_t bpr, uint64_t bpi) {
            upload_tex_region(t, r, lvl, sl, bytes, bpr, bpi);
        }));
    objc::register_method(g_cls_texture, "replaceRegion:mipmapLevel:withBytes:bytesPerRow:",
        reinterpret_cast<objc::IMP>(+[](CypMTLTexture* t, objc::SEL, MTLRegion r, uint64_t lvl, const void* bytes, uint64_t bpr) {
            upload_tex_region(t, r, lvl, 0, bytes, bpr, 0);
        }));
    objc::register_method(g_cls_texture, "getBytes:bytesPerRow:fromRegion:mipmapLevel:", reinterpret_cast<objc::IMP>(+[](CypMTLTexture* t, objc::SEL, void* out, uint64_t, MTLRegion r, uint64_t) {
        if (t && t->tbuf_host && out && t->tbuf_bpp) {
            const uint64_t at = r.origin.x * t->tbuf_bpp;
            if (at < t->tbuf_bytes) std::memcpy(out, t->tbuf_host + at, static_cast<size_t>(std::min<uint64_t>(r.size.width * t->tbuf_bpp, t->tbuf_bytes - at)));
            return;
        }
        static std::atomic<uint32_t> s_warn{0};
        if (s_warn.fetch_add(1, std::memory_order_relaxed) < 5) {
            CYP_LOGW(kTag, "getBytes: from an image texture is not implemented (output left unchanged)");
        }
    }));
    objc::register_method(g_cls_texture, "getBytes:bytesPerRow:bytesPerImage:fromRegion:mipmapLevel:slice:", reinterpret_cast<objc::IMP>(+[](CypMTLTexture*, objc::SEL, void*, uint64_t, uint64_t, MTLRegion, uint64_t, uint64_t) {}));
    objc::register_method(g_cls_texture, "setLabel:", reinterpret_cast<objc::IMP>(+[](CypMTLTexture*, objc::SEL, void*) {}));
    objc::register_method(g_cls_texture, "label", reinterpret_cast<objc::IMP>(+[](CypMTLTexture*, objc::SEL) -> void* { return nullptr; }));
    objc::register_method(g_cls_texture, "setPurgeableState:", reinterpret_cast<objc::IMP>(+[](CypMTLTexture* t, objc::SEL, uint64_t s) -> uint64_t { return note_set_purgeable(1, t, s); }));
    objc::register_method(g_cls_texture, "allocatedSize", reinterpret_cast<objc::IMP>(&tex_allocated_size));
    // The range of a texture placed in a heap goes back to the heap (heapmem); counted for stage0 M4 as well.
    objc::register_method(g_cls_texture, "makeAliasable", reinterpret_cast<objc::IMP>(+[](CypMTLTexture* t, objc::SEL) {
        stage0::make_aliasable(t);
        if (t) heapmem::make_aliasable(heapmem::handle_of(t->vk_img.image));
    }));
    objc::register_method(g_cls_texture, "isAliasable", reinterpret_cast<objc::IMP>(+[](CypMTLTexture* t, objc::SEL) -> bool {
        return t && heapmem::is_aliasable(heapmem::handle_of(t->vk_img.image));
    }));
    objc::register_method(g_cls_texture, "heap", reinterpret_cast<objc::IMP>(+[](CypMTLTexture*, objc::SEL) -> void* { return nullptr; }));
    objc::register_method(g_cls_texture, "heapOffset", reinterpret_cast<objc::IMP>(+[](CypMTLTexture*, objc::SEL) -> uint64_t { return 0; }));

