    g_cls_library = objc::register_class("CypMTLLibrary", nsobj, sizeof(CypMTLLibrary));
    objc::register_method(g_cls_library, "newFunctionWithName:", reinterpret_cast<objc::IMP>(&lib_new_function_with_name));
    objc::register_method(g_cls_library, "setLabel:", reinterpret_cast<objc::IMP>(+[](CypMTLLibrary*, objc::SEL, void*) {}));
    objc::register_method(g_cls_library, "device", reinterpret_cast<objc::IMP>(+[](CypMTLLibrary*, objc::SEL) -> void* { return g_default_device; }));

    g_cls_function = objc::register_class("CypMTLFunction", nsobj, sizeof(CypMTLFunction));
    objc::register_method(g_cls_function, "label", reinterpret_cast<objc::IMP>(+[](CypMTLFunction* f, objc::SEL) -> void* {
        if (!f) return nullptr;
        auto* ns_cls = objc::lookup_class("NSString");
        return ns_cls ? objc::cyp_objc_msgSend(ns_cls, objc::register_selector("stringWithUTF8String:"), f->meta.name.c_str()) : nullptr;
    }));
    objc::register_method(g_cls_function, "setLabel:", reinterpret_cast<objc::IMP>(+[](CypMTLFunction*, objc::SEL, void*) {}));
    objc::register_method(g_cls_function, "name", reinterpret_cast<objc::IMP>(+[](CypMTLFunction* f, objc::SEL) -> void* {
        if (!f) return nullptr;
        auto* ns_cls = objc::lookup_class("NSString");
        return ns_cls ? objc::cyp_objc_msgSend(ns_cls, objc::register_selector("stringWithUTF8String:"), f->meta.name.c_str()) : nullptr;
    }));
    objc::register_method(g_cls_function, "functionType", reinterpret_cast<objc::IMP>(+[](CypMTLFunction* f, objc::SEL) -> uint64_t {
        if (!f) return 1;
        if (f->meta.stage == ShaderStage::Vertex) return 1;
        if (f->meta.stage == ShaderStage::Fragment) return 2;
        if (f->meta.stage == ShaderStage::Compute) return 3;
        return 1;
    }));
    objc::register_method(g_cls_function, "functionConstantsDictionary", reinterpret_cast<objc::IMP>(+[](CypMTLFunction*, objc::SEL) -> void* {
        auto* dict_cls = objc::lookup_class("NSDictionary");
        return dict_cls ? objc::cyp_objc_msgSend(dict_cls, objc::register_selector("dictionary")) : nullptr;
    }));

    g_cls_rp_color = objc::register_class("MTLRenderPassColorAttachmentDescriptor", nsobj, sizeof(CypMTLRenderPassColorAttachment));
    objc::register_method(g_cls_rp_color, "setTexture:", reinterpret_cast<objc::IMP>(&rpcolor_set_tex));
    objc::register_method(g_cls_rp_color, "texture", reinterpret_cast<objc::IMP>(+[](CypMTLRenderPassColorAttachment* a, objc::SEL) -> void* { return a ? a->texture : nullptr; }));
    objc::register_method(g_cls_rp_color, "setResolveTexture:", reinterpret_cast<objc::IMP>(+[](CypMTLRenderPassColorAttachment* a, objc::SEL, CypMTLTexture* t) { if (a) a->resolve_texture = t; }));
    objc::register_method(g_cls_rp_color, "resolveTexture", reinterpret_cast<objc::IMP>(+[](CypMTLRenderPassColorAttachment* a, objc::SEL) -> void* { return a ? a->resolve_texture : nullptr; }));
    objc::register_method(g_cls_rp_color, "setLevel:", reinterpret_cast<objc::IMP>(+[](CypMTLRenderPassColorAttachment* a, objc::SEL, uint64_t v) { if (a) a->level = v; }));
    objc::register_method(g_cls_rp_color, "level", reinterpret_cast<objc::IMP>(+[](CypMTLRenderPassColorAttachment* a, objc::SEL) -> uint64_t { return a ? a->level : 0; }));
    objc::register_method(g_cls_rp_color, "setSlice:", reinterpret_cast<objc::IMP>(+[](CypMTLRenderPassColorAttachment* a, objc::SEL, uint64_t v) { if (a) a->slice = v; }));
    objc::register_method(g_cls_rp_color, "slice", reinterpret_cast<objc::IMP>(+[](CypMTLRenderPassColorAttachment* a, objc::SEL) -> uint64_t { return a ? a->slice : 0; }));
    objc::register_method(g_cls_rp_color, "setDepthPlane:", reinterpret_cast<objc::IMP>(+[](CypMTLRenderPassColorAttachment* a, objc::SEL, uint64_t v) { if (a) a->depth_plane = v; }));
    objc::register_method(g_cls_rp_color, "depthPlane", reinterpret_cast<objc::IMP>(+[](CypMTLRenderPassColorAttachment* a, objc::SEL) -> uint64_t { return a ? a->depth_plane : 0; }));
    objc::register_method(g_cls_rp_color, "setResolveLevel:", reinterpret_cast<objc::IMP>(+[](CypMTLRenderPassColorAttachment*, objc::SEL, uint64_t) {}));
    objc::register_method(g_cls_rp_color, "setResolveSlice:", reinterpret_cast<objc::IMP>(+[](CypMTLRenderPassColorAttachment*, objc::SEL, uint64_t) {}));
    objc::register_method(g_cls_rp_color, "setResolveDepthPlane:", reinterpret_cast<objc::IMP>(+[](CypMTLRenderPassColorAttachment*, objc::SEL, uint64_t) {}));
    objc::register_method(g_cls_rp_color, "setLoadAction:", reinterpret_cast<objc::IMP>(&rpcolor_set_load));
    objc::register_method(g_cls_rp_color, "loadAction", reinterpret_cast<objc::IMP>(+[](CypMTLRenderPassColorAttachment* a, objc::SEL) -> uint64_t { return a ? a->load_action : 2; }));
    objc::register_method(g_cls_rp_color, "setStoreAction:", reinterpret_cast<objc::IMP>(&rpcolor_set_store));
    objc::register_method(g_cls_rp_color, "storeAction", reinterpret_cast<objc::IMP>(+[](CypMTLRenderPassColorAttachment* a, objc::SEL) -> uint64_t { return a ? a->store_action : 1; }));
    objc::register_method(g_cls_rp_color, "setClearColor:", reinterpret_cast<objc::IMP>(&rpcolor_set_clear));
    objc::register_method(g_cls_rp_color, "setClearDepth:", reinterpret_cast<objc::IMP>(+[](CypMTLRenderPassColorAttachment* a, objc::SEL, double d) { if (a) a->clear_depth = d; }));
    objc::register_method(g_cls_rp_color, "clearDepth", reinterpret_cast<objc::IMP>(+[](CypMTLRenderPassColorAttachment* a, objc::SEL) -> double { return a ? a->clear_depth : 1.0; }));
    objc::register_method(g_cls_rp_color, "setClearStencil:", reinterpret_cast<objc::IMP>(+[](CypMTLRenderPassColorAttachment* a, objc::SEL, uint32_t s) { if (a) a->clear_stencil = s; }));
    objc::register_method(g_cls_rp_color, "clearStencil", reinterpret_cast<objc::IMP>(+[](CypMTLRenderPassColorAttachment* a, objc::SEL) -> uint32_t { return a ? a->clear_stencil : 0; }));

    g_cls_rp_color_arr = objc::register_class("MTLRenderPassColorAttachmentDescriptorArray", nsobj, sizeof(CypMTLRenderPassColorAttachmentArray));
    objc::register_method(g_cls_rp_color_arr, "objectAtIndexedSubscript:", reinterpret_cast<objc::IMP>(&rpcolor_arr_at));

    g_cls_rp_desc = objc::register_class("MTLRenderPassDescriptor", nsobj, sizeof(CypMTLRenderPassDescriptor));
    objc::register_class_method(g_cls_rp_desc, "renderPassDescriptor", reinterpret_cast<objc::IMP>(+[](objc::ObjcClass* c, objc::SEL) -> void* {
        auto* d = static_cast<CypMTLRenderPassDescriptor*>(objc::alloc_object(c, sizeof(CypMTLRenderPassDescriptor)));
        // +0 convenience constructor: the caller's autorelease pool owns it.
        return objc::autorelease_object(static_cast<objc::ObjcObject*>(rpdesc_init(d, nullptr)));
    }));
    objc::register_method(g_cls_rp_desc, "init", reinterpret_cast<objc::IMP>(&rpdesc_init));
    objc::register_method(g_cls_rp_desc, "colorAttachments", reinterpret_cast<objc::IMP>(&rpdesc_color_atts));
    objc::register_method(g_cls_rp_desc, "depthAttachment", reinterpret_cast<objc::IMP>(+[](CypMTLRenderPassDescriptor* d, objc::SEL) -> void* {
        return d ? d->depth_attachment : nullptr;
    }));
    objc::register_method(g_cls_rp_desc, "stencilAttachment", reinterpret_cast<objc::IMP>(+[](CypMTLRenderPassDescriptor* d, objc::SEL) -> void* {
        return d ? d->stencil_attachment : nullptr;
    }));
    // Copy semantics of the Metal properties: the descriptor keeps its own attachment object.
    objc::register_method(g_cls_rp_desc, "setDepthAttachment:", reinterpret_cast<objc::IMP>(+[](CypMTLRenderPassDescriptor* d, objc::SEL, CypMTLRenderPassColorAttachment* a) {
        if (d && d->depth_attachment && a && a != d->depth_attachment) rpatt_copy_values(d->depth_attachment, a);
    }));
    objc::register_method(g_cls_rp_desc, "setStencilAttachment:", reinterpret_cast<objc::IMP>(+[](CypMTLRenderPassDescriptor* d, objc::SEL, CypMTLRenderPassColorAttachment* a) {
        if (d && d->stencil_attachment && a && a != d->stencil_attachment) rpatt_copy_values(d->stencil_attachment, a);
    }));
    objc::register_method(g_cls_rp_desc, "setRenderTargetWidth:", reinterpret_cast<objc::IMP>(+[](CypMTLRenderPassDescriptor* d, objc::SEL, uint64_t v) { if (d) d->rt_width = v; }));
    objc::register_method(g_cls_rp_desc, "setRenderTargetHeight:", reinterpret_cast<objc::IMP>(+[](CypMTLRenderPassDescriptor* d, objc::SEL, uint64_t v) { if (d) d->rt_height = v; }));
    objc::register_method(g_cls_rp_desc, "renderTargetWidth", reinterpret_cast<objc::IMP>(+[](CypMTLRenderPassDescriptor* d, objc::SEL) -> uint64_t { return d ? d->rt_width : 0; }));
    objc::register_method(g_cls_rp_desc, "renderTargetHeight", reinterpret_cast<objc::IMP>(+[](CypMTLRenderPassDescriptor* d, objc::SEL) -> uint64_t { return d ? d->rt_height : 0; }));
    objc::register_method(g_cls_rp_desc, "setTileWidth:", reinterpret_cast<objc::IMP>(+[](CypMTLRenderPassDescriptor* d, objc::SEL, uint64_t w) { if (d) d->tile_width = w; }));
    objc::register_method(g_cls_rp_desc, "tileWidth", reinterpret_cast<objc::IMP>(+[](CypMTLRenderPassDescriptor* d, objc::SEL) -> uint64_t { return d ? d->tile_width : 0; }));
    objc::register_method(g_cls_rp_desc, "setTileHeight:", reinterpret_cast<objc::IMP>(+[](CypMTLRenderPassDescriptor* d, objc::SEL, uint64_t h) { if (d) d->tile_height = h; }));
    objc::register_method(g_cls_rp_desc, "tileHeight", reinterpret_cast<objc::IMP>(+[](CypMTLRenderPassDescriptor* d, objc::SEL) -> uint64_t { return d ? d->tile_height : 0; }));
    objc::register_method(g_cls_rp_desc, "setDefaultRasterSampleCount:", reinterpret_cast<objc::IMP>(+[](CypMTLRenderPassDescriptor*, objc::SEL, uint64_t) {}));
    objc::register_method(g_cls_rp_desc, "setRenderTargetArrayLength:", reinterpret_cast<objc::IMP>(+[](CypMTLRenderPassDescriptor*, objc::SEL, uint64_t) {}));

    g_cls_pso_color = objc::register_class("MTLRenderPipelineColorAttachmentDescriptor", nsobj, sizeof(CypMTLRenderPipelineColorAttachment));
    objc::register_method(g_cls_pso_color, "setPixelFormat:", reinterpret_cast<objc::IMP>(&psocolor_set_fmt));
    objc::register_method(g_cls_pso_color, "pixelFormat", reinterpret_cast<objc::IMP>(+[](CypMTLRenderPipelineColorAttachment* c, objc::SEL) -> uint64_t { return c ? c->pixel_format : 0; }));
    objc::register_method(g_cls_pso_color, "setBlendingEnabled:", reinterpret_cast<objc::IMP>(+[](CypMTLRenderPipelineColorAttachment* c, objc::SEL, bool v) { if (c) c->blending_enabled = v; }));
    objc::register_method(g_cls_pso_color, "isBlendingEnabled", reinterpret_cast<objc::IMP>(+[](CypMTLRenderPipelineColorAttachment* c, objc::SEL) -> bool { return c ? c->blending_enabled : false; }));
    objc::register_method(g_cls_pso_color, "setRgbBlendOperation:", reinterpret_cast<objc::IMP>(+[](CypMTLRenderPipelineColorAttachment* c, objc::SEL, uint64_t v) { if (c) c->rgb_blend_op = v; }));
    objc::register_method(g_cls_pso_color, "rgbBlendOperation", reinterpret_cast<objc::IMP>(+[](CypMTLRenderPipelineColorAttachment* c, objc::SEL) -> uint64_t { return c ? c->rgb_blend_op : 0; }));
    objc::register_method(g_cls_pso_color, "setAlphaBlendOperation:", reinterpret_cast<objc::IMP>(+[](CypMTLRenderPipelineColorAttachment* c, objc::SEL, uint64_t v) { if (c) c->alpha_blend_op = v; }));
    objc::register_method(g_cls_pso_color, "alphaBlendOperation", reinterpret_cast<objc::IMP>(+[](CypMTLRenderPipelineColorAttachment* c, objc::SEL) -> uint64_t { return c ? c->alpha_blend_op : 0; }));
    objc::register_method(g_cls_pso_color, "setSourceRGBBlendFactor:", reinterpret_cast<objc::IMP>(+[](CypMTLRenderPipelineColorAttachment* c, objc::SEL, uint64_t v) { if (c) c->src_rgb = v; }));
    objc::register_method(g_cls_pso_color, "sourceRGBBlendFactor", reinterpret_cast<objc::IMP>(+[](CypMTLRenderPipelineColorAttachment* c, objc::SEL) -> uint64_t { return c ? c->src_rgb : 1; }));
    objc::register_method(g_cls_pso_color, "setDestinationRGBBlendFactor:", reinterpret_cast<objc::IMP>(+[](CypMTLRenderPipelineColorAttachment* c, objc::SEL, uint64_t v) { if (c) c->dst_rgb = v; }));
    objc::register_method(g_cls_pso_color, "destinationRGBBlendFactor", reinterpret_cast<objc::IMP>(+[](CypMTLRenderPipelineColorAttachment* c, objc::SEL) -> uint64_t { return c ? c->dst_rgb : 0; }));
    objc::register_method(g_cls_pso_color, "setSourceAlphaBlendFactor:", reinterpret_cast<objc::IMP>(+[](CypMTLRenderPipelineColorAttachment* c, objc::SEL, uint64_t v) { if (c) c->src_alpha = v; }));
    objc::register_method(g_cls_pso_color, "sourceAlphaBlendFactor", reinterpret_cast<objc::IMP>(+[](CypMTLRenderPipelineColorAttachment* c, objc::SEL) -> uint64_t { return c ? c->src_alpha : 1; }));
    objc::register_method(g_cls_pso_color, "setDestinationAlphaBlendFactor:", reinterpret_cast<objc::IMP>(+[](CypMTLRenderPipelineColorAttachment* c, objc::SEL, uint64_t v) { if (c) c->dst_alpha = v; }));
    objc::register_method(g_cls_pso_color, "destinationAlphaBlendFactor", reinterpret_cast<objc::IMP>(+[](CypMTLRenderPipelineColorAttachment* c, objc::SEL) -> uint64_t { return c ? c->dst_alpha : 0; }));
    objc::register_method(g_cls_pso_color, "setWriteMask:", reinterpret_cast<objc::IMP>(+[](CypMTLRenderPipelineColorAttachment* c, objc::SEL, uint64_t v) { if (c) c->write_mask = v; }));
    objc::register_method(g_cls_pso_color, "writeMask", reinterpret_cast<objc::IMP>(+[](CypMTLRenderPipelineColorAttachment* c, objc::SEL) -> uint64_t { return c ? c->write_mask : 0xF; }));

    g_cls_pso_color_arr = objc::register_class("MTLRenderPipelineColorAttachmentDescriptorArray", nsobj, sizeof(CypMTLRenderPipelineColorAttachmentArray));
    objc::register_method(g_cls_pso_color_arr, "objectAtIndexedSubscript:", reinterpret_cast<objc::IMP>(&psocolor_arr_at));

    g_cls_pso_desc = objc::register_class("MTLRenderPipelineDescriptor", nsobj, sizeof(CypMTLRenderPipelineDescriptor));
    objc::register_method(g_cls_pso_desc, "init", reinterpret_cast<objc::IMP>(&psodesc_init));
    objc::register_method(g_cls_pso_desc, "setVertexFunction:", reinterpret_cast<objc::IMP>(&psodesc_set_vs));
    objc::register_method(g_cls_pso_desc, "setFragmentFunction:", reinterpret_cast<objc::IMP>(&psodesc_set_fs));
    objc::register_method(g_cls_pso_desc, "colorAttachments", reinterpret_cast<objc::IMP>(&psodesc_color_atts));
    objc::register_method(g_cls_pso_desc, "setDepthAttachmentPixelFormat:", reinterpret_cast<objc::IMP>(+[](CypMTLRenderPipelineDescriptor* d, objc::SEL, uint64_t v) { if (d) d->depth_pixel_format = v; }));
    objc::register_method(g_cls_pso_desc, "depthAttachmentPixelFormat", reinterpret_cast<objc::IMP>(+[](CypMTLRenderPipelineDescriptor* d, objc::SEL) -> uint64_t { return d ? d->depth_pixel_format : 0; }));
    objc::register_method(g_cls_pso_desc, "setStencilAttachmentPixelFormat:", reinterpret_cast<objc::IMP>(+[](CypMTLRenderPipelineDescriptor* d, objc::SEL, uint64_t v) { if (d) d->stencil_pixel_format = v; }));
    objc::register_method(g_cls_pso_desc, "stencilAttachmentPixelFormat", reinterpret_cast<objc::IMP>(+[](CypMTLRenderPipelineDescriptor* d, objc::SEL) -> uint64_t { return d ? d->stencil_pixel_format : 0; }));
    objc::register_method(g_cls_pso_desc, "setSampleCount:", reinterpret_cast<objc::IMP>(+[](CypMTLRenderPipelineDescriptor* d, objc::SEL, uint64_t v) { if (d) d->sample_count = v; }));
    objc::register_method(g_cls_pso_desc, "setRasterSampleCount:", reinterpret_cast<objc::IMP>(+[](CypMTLRenderPipelineDescriptor* d, objc::SEL, uint64_t v) { if (d) d->sample_count = v; }));
    objc::register_method(g_cls_pso_desc, "rasterSampleCount", reinterpret_cast<objc::IMP>(+[](CypMTLRenderPipelineDescriptor* d, objc::SEL) -> uint64_t { return d ? d->sample_count : 1; }));
    objc::register_method(g_cls_pso_desc, "setRasterizationEnabled:", reinterpret_cast<objc::IMP>(+[](CypMTLRenderPipelineDescriptor* d, objc::SEL, bool v) { if (d) d->rasterization_enabled = v; }));
    objc::register_method(g_cls_pso_desc, "isRasterizationEnabled", reinterpret_cast<objc::IMP>(+[](CypMTLRenderPipelineDescriptor* d, objc::SEL) -> bool { return d ? d->rasterization_enabled : true; }));
    objc::register_method(g_cls_pso_desc, "setVertexDescriptor:", reinterpret_cast<objc::IMP>(&psodesc_set_vertex_desc));
    objc::register_method(g_cls_pso_desc, "vertexDescriptor", reinterpret_cast<objc::IMP>(&psodesc_vertex_desc));

    // MTLVertexDescriptor family (see CypMTLVertexDescriptor).
    g_cls_vtx_attr = objc::register_class("MTLVertexAttributeDescriptor", nsobj, sizeof(CypMTLVertexAttributeDesc));
    objc::register_method(g_cls_vtx_attr, "init", default_init_imp<CypMTLVertexAttributeDesc>());
    objc::register_method(g_cls_vtx_attr, "setFormat:", reinterpret_cast<objc::IMP>(+[](CypMTLVertexAttributeDesc* a, objc::SEL, uint64_t v) { if (a) a->format = v; }));
    objc::register_method(g_cls_vtx_attr, "format", reinterpret_cast<objc::IMP>(+[](CypMTLVertexAttributeDesc* a, objc::SEL) -> uint64_t { return a ? a->format : 0; }));
    objc::register_method(g_cls_vtx_attr, "setOffset:", reinterpret_cast<objc::IMP>(+[](CypMTLVertexAttributeDesc* a, objc::SEL, uint64_t v) { if (a) a->offset = v; }));
    objc::register_method(g_cls_vtx_attr, "offset", reinterpret_cast<objc::IMP>(+[](CypMTLVertexAttributeDesc* a, objc::SEL) -> uint64_t { return a ? a->offset : 0; }));
    objc::register_method(g_cls_vtx_attr, "setBufferIndex:", reinterpret_cast<objc::IMP>(+[](CypMTLVertexAttributeDesc* a, objc::SEL, uint64_t v) { if (a) a->buffer_index = v; }));
    objc::register_method(g_cls_vtx_attr, "bufferIndex", reinterpret_cast<objc::IMP>(+[](CypMTLVertexAttributeDesc* a, objc::SEL) -> uint64_t { return a ? a->buffer_index : 0; }));

    g_cls_vtx_layout = objc::register_class("MTLVertexBufferLayoutDescriptor", nsobj, sizeof(CypMTLVertexBufferLayoutDesc));
    objc::register_method(g_cls_vtx_layout, "init", default_init_imp<CypMTLVertexBufferLayoutDesc>());
    objc::register_method(g_cls_vtx_layout, "setStride:", reinterpret_cast<objc::IMP>(+[](CypMTLVertexBufferLayoutDesc* l, objc::SEL, uint64_t v) { if (l) l->stride = v; }));
    objc::register_method(g_cls_vtx_layout, "stride", reinterpret_cast<objc::IMP>(+[](CypMTLVertexBufferLayoutDesc* l, objc::SEL) -> uint64_t { return l ? l->stride : 0; }));
    objc::register_method(g_cls_vtx_layout, "setStepFunction:", reinterpret_cast<objc::IMP>(+[](CypMTLVertexBufferLayoutDesc* l, objc::SEL, uint64_t v) { if (l) l->step_function = v; }));
    objc::register_method(g_cls_vtx_layout, "stepFunction", reinterpret_cast<objc::IMP>(+[](CypMTLVertexBufferLayoutDesc* l, objc::SEL) -> uint64_t { return l ? l->step_function : 1; }));
    objc::register_method(g_cls_vtx_layout, "setStepRate:", reinterpret_cast<objc::IMP>(+[](CypMTLVertexBufferLayoutDesc* l, objc::SEL, uint64_t v) { if (l) l->step_rate = v; }));
    objc::register_method(g_cls_vtx_layout, "stepRate", reinterpret_cast<objc::IMP>(+[](CypMTLVertexBufferLayoutDesc* l, objc::SEL) -> uint64_t { return l ? l->step_rate : 1; }));

    g_cls_vtx_attr_arr = objc::register_class("MTLVertexAttributeDescriptorArray", nsobj, sizeof(CypMTLVertexAttributeArray));
    objc::register_method(g_cls_vtx_attr_arr, "objectAtIndexedSubscript:", reinterpret_cast<objc::IMP>(+[](CypMTLVertexAttributeArray* a, objc::SEL, uint64_t i) -> void* {
        if (a && i < kMtlMaxVertexSlots) return a->items[i];
        CYP_LOGW(kTag, "MTLVertexAttributeDescriptorArray[%llu]: index out of range", static_cast<unsigned long long>(i));
        return nullptr;
    }));
    objc::register_method(g_cls_vtx_attr_arr, "setObject:atIndexedSubscript:", reinterpret_cast<objc::IMP>(+[](CypMTLVertexAttributeArray* a, objc::SEL, CypMTLVertexAttributeDesc* v, uint64_t i) {
        if (!a || i >= kMtlMaxVertexSlots || !a->items[i]) return;
        construct_defaults(a->items[i]);
        if (v && v->isa == g_cls_vtx_attr) {  // copied, like Metal
            a->items[i]->format = v->format;
            a->items[i]->offset = v->offset;
            a->items[i]->buffer_index = v->buffer_index;
        }
    }));
    g_cls_vtx_layout_arr = objc::register_class("MTLVertexBufferLayoutDescriptorArray", nsobj, sizeof(CypMTLVertexLayoutArray));
    objc::register_method(g_cls_vtx_layout_arr, "objectAtIndexedSubscript:", reinterpret_cast<objc::IMP>(+[](CypMTLVertexLayoutArray* a, objc::SEL, uint64_t i) -> void* {
        if (a && i < kMtlMaxVertexSlots) return a->items[i];
        CYP_LOGW(kTag, "MTLVertexBufferLayoutDescriptorArray[%llu]: index out of range", static_cast<unsigned long long>(i));
        return nullptr;
    }));
    objc::register_method(g_cls_vtx_layout_arr, "setObject:atIndexedSubscript:", reinterpret_cast<objc::IMP>(+[](CypMTLVertexLayoutArray* a, objc::SEL, CypMTLVertexBufferLayoutDesc* v, uint64_t i) {
        if (!a || i >= kMtlMaxVertexSlots || !a->items[i]) return;
        construct_defaults(a->items[i]);
        if (v && v->isa == g_cls_vtx_layout) {
            a->items[i]->stride = v->stride;
            a->items[i]->step_function = v->step_function;
            a->items[i]->step_rate = v->step_rate;
        }
    }));

    g_cls_vtx_desc = objc::register_class("MTLVertexDescriptor", nsobj, sizeof(CypMTLVertexDescriptor));
    objc::register_method(g_cls_vtx_desc, "init", reinterpret_cast<objc::IMP>(&vtxdesc_init));
    objc::register_class_method(g_cls_vtx_desc, "vertexDescriptor", reinterpret_cast<objc::IMP>(+[](objc::ObjcClass*, objc::SEL) -> void* {
        return objc::autorelease_object(vtxdesc_new());  // +0 convenience constructor
    }));
    objc::register_method(g_cls_vtx_desc, "attributes", reinterpret_cast<objc::IMP>(+[](CypMTLVertexDescriptor* d, objc::SEL) -> void* {
        return d ? vtxdesc_reset_if_empty(d)->attrs : nullptr;
    }));
    objc::register_method(g_cls_vtx_desc, "layouts", reinterpret_cast<objc::IMP>(+[](CypMTLVertexDescriptor* d, objc::SEL) -> void* {
        return d ? vtxdesc_reset_if_empty(d)->layouts : nullptr;
    }));
    objc::register_method(g_cls_vtx_desc, "reset", reinterpret_cast<objc::IMP>(+[](CypMTLVertexDescriptor* d, objc::SEL) { vtxdesc_reset(d); }));
    auto vtxdesc_copy = +[](CypMTLVertexDescriptor* d, objc::SEL) -> void* {
        auto* c = vtxdesc_new();
        vtxdesc_copy_values(c, d);
        return c;
    };
    objc::register_method(g_cls_vtx_desc, "copy", reinterpret_cast<objc::IMP>(vtxdesc_copy));
    objc::register_method(g_cls_vtx_desc, "copyWithZone:", reinterpret_cast<objc::IMP>(+[](CypMTLVertexDescriptor* d, objc::SEL, void*) -> void* {
        auto* c = vtxdesc_new();
        vtxdesc_copy_values(c, d);
        return c;
    }));
    objc::register_method(g_cls_pso_desc, "setAlphaToCoverageEnabled:", reinterpret_cast<objc::IMP>(+[](CypMTLRenderPipelineDescriptor*, objc::SEL, bool) {}));
    objc::register_method(g_cls_pso_desc, "setInputPrimitiveTopology:", reinterpret_cast<objc::IMP>(+[](CypMTLRenderPipelineDescriptor*, objc::SEL, uint64_t) {}));
    objc::register_method(g_cls_pso_desc, "setLabel:", reinterpret_cast<objc::IMP>(+[](CypMTLRenderPipelineDescriptor*, objc::SEL, void*) {}));

    g_cls_pso = objc::register_class("CypMTLRenderPipelineState", nsobj, sizeof(CypMTLRenderPipelineState));
    g_cls_compute_pso = objc::register_class("CypMTLComputePipelineState", nsobj, sizeof(CypMTLComputePipelineState));
    objc::register_method(g_cls_compute_pso, "maxTotalThreadsPerThreadgroup",
        reinterpret_cast<objc::IMP>(+[](CypMTLComputePipelineState*, objc::SEL) -> uint64_t {
            return std::min<uint64_t>(1024, compute_limits().max_invocations);
        }));
    objc::register_method(g_cls_compute_pso, "threadExecutionWidth",
        reinterpret_cast<objc::IMP>(+[](CypMTLComputePipelineState*, objc::SEL) -> uint64_t {
            // The translator models Metal's 32-lane SIMD-group inside the 64/128-lane wave (air_lower_builtins.cpp,
            // var_sg_lane), so the SIMD width the shaders see is 32, as on Apple GPUs.
            return 32;
        }));
    objc::register_method(g_cls_compute_pso, "staticThreadgroupMemoryLength",
        reinterpret_cast<objc::IMP>(+[](CypMTLComputePipelineState*, objc::SEL) -> uint64_t { return 0; }));

    g_cls_queue = objc::register_class("CypMTLCommandQueue", nsobj, sizeof(CypMTLCommandQueue));
    objc::register_method(g_cls_queue, "commandBuffer", reinterpret_cast<objc::IMP>(&queue_command_buffer));
    objc::register_method(g_cls_queue, "commandBufferWithDescriptor:", reinterpret_cast<objc::IMP>(+[](CypMTLCommandQueue* q, objc::SEL, void*) -> void* { return queue_command_buffer(q, nullptr); }));
    objc::register_method(g_cls_queue, "commandBufferWithUnretainedReferences", reinterpret_cast<objc::IMP>(&queue_command_buffer));
    objc::register_method(g_cls_queue, "device", reinterpret_cast<objc::IMP>(+[](CypMTLCommandQueue*, objc::SEL) -> void* { return g_default_device; }));
    objc::register_method(g_cls_queue, "setLabel:", reinterpret_cast<objc::IMP>(+[](CypMTLCommandQueue*, objc::SEL, void*) {}));

    g_cls_cmd_buf = objc::register_class("CypMTLCommandBuffer", nsobj, sizeof(CypMTLCommandBuffer));
    // MTLParallelRenderCommandEncoder: the game encodes the sub-encoders concurrently on worker threads, and Metal
    // executes them in creation order. Each sub-encoder records into its own secondary command buffer
    // (RENDER_PASS_CONTINUE inside the root's render pass, begun with SECONDARY_COMMAND_BUFFERS contents); endEncoding
    // executes them in creation order. Recording into one shared VkCommandBuffer interleaved their draws in
    // whatever order the threads took the lock, which reordered blending / depth-equal passes from frame to frame.
    struct ParallelRenderEnc : objc::ObjcObject {
        CypMTLCommandBuffer* cmd_buf = nullptr;
        CypMTLRenderCommandEncoder* root_enc = nullptr;
        std::vector<CypMTLRenderCommandEncoder*>* subs = nullptr;  // creation order (objects are calloc'ed)
    };
    static objc::ObjcClass* cls_parallel_enc = objc::register_class("CypMTLParallelRenderCommandEncoder", nsobj, sizeof(ParallelRenderEnc));
    objc::register_method(cls_parallel_enc, "renderCommandEncoder", reinterpret_cast<objc::IMP>(+[](ParallelRenderEnc* pe, objc::SEL) -> void* {
        if (!pe) return nullptr;
        auto* sub = static_cast<CypMTLRenderCommandEncoder*>(objc::alloc_object(g_cls_render_enc, sizeof(CypMTLRenderCommandEncoder)));
        sub->cmd_buf = pe->cmd_buf;
        sub->rec = nullptr;  // no recording target until its secondary command buffer exists
        sub->parallel_child = true;
        sub->parallel_root = pe->root_enc;
        sub->raster = EncoderRasterState{};  // each sub-encoder starts from the Metal defaults
        sub->vs_args_dirty = true;
        sub->fs_args_dirty = true;
        CypMTLRenderCommandEncoder* root = pe->root_enc;
        if (!root || !root->in_render_pass || !pe->cmd_buf || pe->cmd_buf->cmd == VK_NULL_HANDLE || !pe->subs) {
            return adopt_cb_transient(pe->cmd_buf, sub);  // the root pass was skipped: the sub-encoder records nothing
        }
        sub->is_swapchain_pass = root->is_swapchain_pass;
        sub->active_render_pass = root->active_render_pass;
        sub->active_sig = root->active_sig;
        sub->active_fb = root->active_fb;
        sub->cur_vp = root->cur_vp;
        sub->cur_sc = root->cur_sc;
        // Shared recording mode on pe->cmd_buf: pool list has g_cmd_pool_mtx, g_cmd_handles has g_cmd_book_mtx,
        // and pe->cmd_buf->rec_mtx serializes pe->subs without stalling sibling recording threads on g_vk_cmd_mtx.
        {
            RecGuard rg(pe->cmd_buf);
            VkCommandBuffer sec = VK_NULL_HANDLE;  // R6: a reset secondary that came with the pool, if any
            const VkCommandPool sec_pool = cmd_pool_acquire_locked(VK_COMMAND_BUFFER_LEVEL_SECONDARY, &sec);
            VkCommandBufferAllocateInfo cbai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
            cbai.commandPool = sec_pool;
            cbai.level = VK_COMMAND_BUFFER_LEVEL_SECONDARY;
            cbai.commandBufferCount = 1;
            if (sec == VK_NULL_HANDLE && sec_pool != VK_NULL_HANDLE) {
                if (vkAllocateCommandBuffers(g_vk->device(), &cbai, &sec) != VK_SUCCESS) sec = VK_NULL_HANDLE;
                if (sec != VK_NULL_HANDLE) hot_add(kHotCmdBufAllocs);
            }
            if (sec_pool == VK_NULL_HANDLE || sec == VK_NULL_HANDLE) {
                static std::atomic<uint32_t> s_warn{0};
                if (s_warn.fetch_add(1, std::memory_order_relaxed) < 4) {
                    CYP_LOGE(kTag, "Parallel render encoder: secondary command buffer allocation failed, sub-encoder dropped");
                }
                if (sec_pool != VK_NULL_HANDLE) {
                    cmd_pool_release_locked(sec_pool, nullptr, 0, VK_COMMAND_BUFFER_LEVEL_SECONDARY);
                }
                return adopt_cb_transient(pe->cmd_buf, sub);
            }
            VkCommandBufferInheritanceInfo inh{VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_INFO};
            inh.renderPass = root->active_render_pass;
            inh.subpass = 0;
            inh.framebuffer = root->active_fb;
            VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
            bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT | VK_COMMAND_BUFFER_USAGE_RENDER_PASS_CONTINUE_BIT;
            bi.pInheritanceInfo = &inh;
            vkBeginCommandBuffer(sec, &bi);
            // Recording state of the secondary: nothing bound yet (raster_owner, descriptor set, topology unknown).
            auto* rec = new CypMTLCommandBuffer();
            rec->cmd = sec;
            rec->pool = sec_pool;
            rec->raster_owner = nullptr;
            rec->graphics_desc_bound = false;
            rec->cur_prim_topology = -1;
            rec->cur_prim_restart = -1;
            sub->rec = rec;
            sub->in_render_pass = true;
            {
                std::lock_guard hlock(g_cmd_book_mtx);
                g_cmd_handles[pe->cmd_buf].secondaries.push_back({sec_pool, sec});  // freed once the primary completed
            }
            pe->subs->push_back(sub);
        }
        // The parallel encoder reads the sub-encoder again at its own endEncoding, after the worker thread that
        // recorded it may have popped its pool: the command buffer's reference keeps it alive until completion.
        return adopt_cb_transient(pe->cmd_buf, sub);
    }));
    objc::register_method(cls_parallel_enc, "endEncoding", reinterpret_cast<objc::IMP>(+[](ParallelRenderEnc* pe, objc::SEL) {
        if (!pe) return;
        CypMTLRenderCommandEncoder* root = pe->root_enc;
        std::vector<CypMTLRenderCommandEncoder*>* subs = nullptr;
        if (pe->cmd_buf) {
            RecGuard rg(pe->cmd_buf);
            subs = pe->subs;
            pe->subs = nullptr;
        } else {
            subs = pe->subs;
            pe->subs = nullptr;
        }
        if (subs) {
            std::vector<VkCommandBuffer> secs;
            secs.reserve(subs->size());
            for (CypMTLRenderCommandEncoder* sub : *subs) {
                if (root) {
                    root->prof_draws += sub->prof_draws;
                    root->prof_verts += sub->prof_verts;
                    root->skin_verts += sub->skin_verts;
                    root->static_verts += sub->static_verts;
                    root->skin_draws += sub->skin_draws;
                    root->vsrc_draws_vin += sub->vsrc_draws_vin;
                    root->vsrc_draws_pulled += sub->vsrc_draws_pulled;
                    root->vsrc_verts_vin += sub->vsrc_verts_vin;
                    root->vsrc_verts_pulled += sub->vsrc_verts_pulled;
                    sub->vsrc_draws_vin = sub->vsrc_draws_pulled = 0;
                    sub->vsrc_verts_vin = sub->vsrc_verts_pulled = 0;
                    lrz_stats::merge(root, sub);
                } else {
                    add_vertex_source_pass(sub);  // no root to carry them: straight to the run-wide counters
                }
                if (sub->bc_draws) {  // per-draw breadcrumbs, in the order vkCmdExecuteCommands runs the sub-encoders
                    if (root) {
                        if (!root->bc_draws) root->bc_draws = new std::vector<uint32_t>();
                        root->bc_draws->insert(root->bc_draws->end(), sub->bc_draws->begin(), sub->bc_draws->end());
                    }
                    delete sub->bc_draws;
                    sub->bc_draws = nullptr;
                }
                CypMTLCommandBuffer* rec = sub->rec;
                if (!rec) continue;
                {
                    RecGuard srg(rec);
                    if (!rec->committed) {
                        static std::atomic<uint32_t> s_warn{0};
                        if (s_warn.fetch_add(1, std::memory_order_relaxed) < 4) {
                            CYP_LOGW(kTag, "Parallel render encoder ended before its sub-encoder %p: closing it", static_cast<void*>(sub));
                        }
                        vkEndCommandBuffer(rec->cmd);
                        rec->committed = true;
                        sub->in_render_pass = false;
                    }
                    secs.push_back(rec->cmd);
                }
                sub->rec = nullptr;  // the sub-encoder is finished: later calls on it record nothing
                delete rec;
            }
            if (pe->cmd_buf) {
                RecGuard rg(pe->cmd_buf);
                if (!secs.empty() && root && root->in_render_pass && pe->cmd_buf->cmd != VK_NULL_HANDLE) {
                    vkCmdExecuteCommands(pe->cmd_buf->cmd, static_cast<uint32_t>(secs.size()), secs.data());
                }
                // Bound state of a primary command buffer is undefined after vkCmdExecuteCommands.
                pe->cmd_buf->raster_owner = nullptr;
                pe->cmd_buf->graphics_desc_bound = false;
                pe->cmd_buf->compute_desc_bound = false;
                pe->cmd_buf->cur_prim_topology = -1;
                pe->cmd_buf->cur_prim_restart = -1;
            }
            delete subs;
        }
        if (root) enc_end_encoding(root, nullptr);
    }));
    objc::register_method(cls_parallel_enc, "setColorStoreAction:atIndex:",
        reinterpret_cast<objc::IMP>(+[](ParallelRenderEnc*, objc::SEL, uint64_t sa, uint64_t idx) { note_late_store_action("color", sa, idx); }));
    objc::register_method(cls_parallel_enc, "setDepthStoreAction:",
        reinterpret_cast<objc::IMP>(+[](ParallelRenderEnc*, objc::SEL, uint64_t sa) { note_late_store_action("depth", sa, 0); }));
    objc::register_method(cls_parallel_enc, "setStencilStoreAction:",
        reinterpret_cast<objc::IMP>(+[](ParallelRenderEnc*, objc::SEL, uint64_t sa) { note_late_store_action("stencil", sa, 0); }));
    objc::register_method(cls_parallel_enc, "pushDebugGroup:", reinterpret_cast<objc::IMP>(+[](ParallelRenderEnc*, objc::SEL, void*) {}));
    objc::register_method(cls_parallel_enc, "popDebugGroup", reinterpret_cast<objc::IMP>(+[](ParallelRenderEnc*, objc::SEL) {}));
    objc::register_method(cls_parallel_enc, "setLabel:", reinterpret_cast<objc::IMP>(+[](ParallelRenderEnc*, objc::SEL, void*) {}));

    objc::register_method(g_cls_cmd_buf, "renderCommandEncoderWithDescriptor:", reinterpret_cast<objc::IMP>(&cb_render_encoder));
    objc::register_method(g_cls_cmd_buf, "parallelRenderCommandEncoderWithDescriptor:",
        reinterpret_cast<objc::IMP>(+[](CypMTLCommandBuffer* cb, objc::SEL, CypMTLRenderPassDescriptor* rpd) -> void* {
            auto* pe = static_cast<ParallelRenderEnc*>(objc::alloc_object(cls_parallel_enc, sizeof(ParallelRenderEnc)));
            pe->cmd_buf = cb;
            pe->root_enc = static_cast<CypMTLRenderCommandEncoder*>(cb_render_encoder_impl(cb, rpd, true));
            pe->subs = new std::vector<CypMTLRenderCommandEncoder*>();
            // A parallel encoder that is never ended still owns its list.
            objc::set_object_dtor(pe, +[](objc::ObjcObject* o) {
                auto* p = static_cast<ParallelRenderEnc*>(o);
                delete p->subs;
                p->subs = nullptr;
            });
            // The root encoder is internal (the game never sees it): its creation reference goes to the command
            // buffer. The parallel encoder itself is returned at +0 like every encoder.
            adopt_cb_transient(cb, pe->root_enc, /*returned_to_game=*/false);
            return adopt_cb_transient(cb, pe);
        }));
    objc::register_method(g_cls_cmd_buf, "blitCommandEncoder", reinterpret_cast<objc::IMP>(&ExtraMetalTypes::cb_blit_encoder));
    objc::register_method(g_cls_cmd_buf, "blitCommandEncoderWithDescriptor:", reinterpret_cast<objc::IMP>(&ExtraMetalTypes::cb_blit_encoder));
    objc::register_method(g_cls_cmd_buf, "computeCommandEncoder", reinterpret_cast<objc::IMP>(&cb_compute_encoder));
    objc::register_method(g_cls_cmd_buf, "computeCommandEncoderWithDescriptor:", reinterpret_cast<objc::IMP>(&cb_compute_encoder));
    objc::register_method(g_cls_cmd_buf, "presentDrawable:",
        reinterpret_cast<objc::IMP>(+[](CypMTLCommandBuffer* cb, objc::SEL s, CypCAMetalDrawable* drw) {
            g_stat_present_plain.fetch_add(1, std::memory_order_relaxed);
            cb_present_drawable(cb, s, drw);
        }));
    // The duration / time is not honoured: the drawable is shown when its command buffer is done, like a plain
    // present. The counters tell how often the game asks for a timed present and for how long.
    objc::register_method(g_cls_cmd_buf, "presentDrawable:afterMinimumDuration:",
        reinterpret_cast<objc::IMP>(+[](CypMTLCommandBuffer* cb, objc::SEL s, CypCAMetalDrawable* drw, double seconds) {
            g_stat_present_min_duration.fetch_add(1, std::memory_order_relaxed);
            const uint64_t us = seconds > 0 ? static_cast<uint64_t>(seconds * 1e6) : 0;
            uint64_t seen = g_stat_present_duration_max_us.load(std::memory_order_relaxed);
            while (us > seen && !g_stat_present_duration_max_us.compare_exchange_weak(seen, us, std::memory_order_relaxed)) {}
            cb_present_drawable(cb, s, drw);
        }));
    objc::register_method(g_cls_cmd_buf, "presentDrawable:atTime:",
        reinterpret_cast<objc::IMP>(+[](CypMTLCommandBuffer* cb, objc::SEL s, CypCAMetalDrawable* drw, double) {
            g_stat_present_at_time.fetch_add(1, std::memory_order_relaxed);
            cb_present_drawable(cb, s, drw);
        }));
    objc::register_method(g_cls_cmd_buf, "enqueue", reinterpret_cast<objc::IMP>(+[](CypMTLCommandBuffer*, objc::SEL) {}));
    objc::register_method(g_cls_cmd_buf, "commit", reinterpret_cast<objc::IMP>(&cb_commit));
    objc::register_method(g_cls_cmd_buf, "waitUntilScheduled", reinterpret_cast<objc::IMP>(+[](CypMTLCommandBuffer*, objc::SEL) {}));
    objc::register_method(g_cls_cmd_buf, "waitUntilCompleted", reinterpret_cast<objc::IMP>(&cb_wait_completed));
    objc::register_method(g_cls_cmd_buf, "addCompletedHandler:", reinterpret_cast<objc::IMP>(&cb_add_completed_handler));
    objc::register_method(g_cls_cmd_buf, "addScheduledHandler:", reinterpret_cast<objc::IMP>(&cb_add_scheduled_handler));
    objc::register_method(g_cls_cmd_buf, "GPUStartTime", reinterpret_cast<objc::IMP>(&cb_gpu_start_time));
    objc::register_method(g_cls_cmd_buf, "GPUEndTime", reinterpret_cast<objc::IMP>(&cb_gpu_end_time));
    objc::register_method(g_cls_cmd_buf, "kernelStartTime", reinterpret_cast<objc::IMP>(&cb_gpu_start_time));
    objc::register_method(g_cls_cmd_buf, "kernelEndTime", reinterpret_cast<objc::IMP>(&cb_gpu_end_time));
    objc::register_method(g_cls_cmd_buf, "error", reinterpret_cast<objc::IMP>(+[](CypMTLCommandBuffer*, objc::SEL) -> void* { return nullptr; }));
    objc::register_method(g_cls_cmd_buf, "pushDebugGroup:", reinterpret_cast<objc::IMP>(+[](CypMTLCommandBuffer*, objc::SEL, void*) {}));
    objc::register_method(g_cls_cmd_buf, "popDebugGroup", reinterpret_cast<objc::IMP>(+[](CypMTLCommandBuffer*, objc::SEL) {}));
    // The value is applied when the GPU finished this command buffer (completion thread), not at encode
    // time: CPU code polling signaledValue / listeners must not see it before the GPU work is done.
    objc::register_method(g_cls_cmd_buf, "encodeSignalEvent:value:", reinterpret_cast<objc::IMP>(+[](CypMTLCommandBuffer* cb, objc::SEL, ExtraMetalTypes::SharedEvent* ev, uint64_t val) {
        if (ev && ev->isa == ExtraMetalTypes::cls_shared_event()) {
            cb_queue_event_signal(cb, ev, &ev->signaled_value, val);
        } else if (ev) {
            ev_order::g_plain_signals.fetch_add(1, std::memory_order_relaxed);  // MTLEvent (newEvent): ignored
        }
    }));
    // Same-queue waits are satisfied by submission order (every command buffer starts with a full
    // memory barrier); a value only the CPU will set later cannot be waited for on the GPU here. Since 0.1.242 the
    // present of such a command buffer is held until the value is reached (PresentGate, ev_order::on_commit).
    objc::register_method(g_cls_cmd_buf, "encodeWaitForEvent:value:", reinterpret_cast<objc::IMP>(+[](CypMTLCommandBuffer* cb, objc::SEL, ExtraMetalTypes::SharedEvent* ev, uint64_t val) {
        if (ev && ev->isa != ExtraMetalTypes::cls_shared_event()) {
            ev_order::g_plain_waits.fetch_add(1, std::memory_order_relaxed);  // MTLEvent (newEvent): ignored
            return;
        }
        if (ev) cb_queue_event_wait(cb, ev, &ev->signaled_value, val);
        if (ev && ev->signaled_value.load(std::memory_order_acquire) < val) {
            static std::atomic<uint32_t> s_log{0};
            if (s_log.fetch_add(1, std::memory_order_relaxed) < 5) {
                CYP_LOGI(kTag, "encodeWaitForEvent: event %p value %llu not signalled yet at encode time (current %llu); "
                         "relying on queue order (a present behind it waits for the value)", static_cast<void*>(ev),
                         static_cast<unsigned long long>(val),
                         static_cast<unsigned long long>(ev->signaled_value.load(std::memory_order_relaxed)));
            }
        }
    }));
    objc::register_method(g_cls_cmd_buf, "status", reinterpret_cast<objc::IMP>(&cb_status));
    objc::register_method(g_cls_cmd_buf, "setLabel:", reinterpret_cast<objc::IMP>(+[](CypMTLCommandBuffer*, objc::SEL, void*) {}));

