    g_cls_render_enc = objc::register_class("CypMTLRenderCommandEncoder", nsobj, sizeof(CypMTLRenderCommandEncoder));
    objc::register_method(g_cls_render_enc, "setRenderPipelineState:", reinterpret_cast<objc::IMP>(&enc_set_pso));
    objc::register_method(g_cls_render_enc, "setViewport:", reinterpret_cast<objc::IMP>(&enc_set_viewport));
    objc::register_method(g_cls_render_enc, "setScissorRect:", reinterpret_cast<objc::IMP>(&enc_set_scissor));
    // Fixed-function state: recorded on the encoder and applied as Vulkan dynamic state before the next draw.
    objc::register_method(g_cls_render_enc, "setDepthStencilState:", reinterpret_cast<objc::IMP>(+[](CypMTLRenderCommandEncoder* e, objc::SEL, ExtraMetalTypes::DepthStencilState* s) {
        if (!e) return;
        const DepthStencilValues nv = (s && s->isa == ExtraMetalTypes::cls_ds_state()) ? s->vals : DepthStencilValues{};
        if (!(e->raster.ds == nv)) {
            e->raster.ds = nv;
            e->raster.dirty = true;
        }
    }));
    objc::register_method(g_cls_render_enc, "setStencilReferenceValue:", reinterpret_cast<objc::IMP>(+[](CypMTLRenderCommandEncoder* e, objc::SEL, uint32_t v) {
        if (!e) return;
        if (e->raster.stencil_ref_front != v || e->raster.stencil_ref_back != v) {
            e->raster.stencil_ref_front = e->raster.stencil_ref_back = v;
            e->raster.dirty = true;
        }
    }));
    objc::register_method(g_cls_render_enc, "setStencilFrontReferenceValue:backReferenceValue:", reinterpret_cast<objc::IMP>(+[](CypMTLRenderCommandEncoder* e, objc::SEL, uint32_t f, uint32_t b) {
        if (!e) return;
        if (e->raster.stencil_ref_front != f || e->raster.stencil_ref_back != b) {
            e->raster.stencil_ref_front = f;
            e->raster.stencil_ref_back = b;
            e->raster.dirty = true;
        }
    }));
    objc::register_method(g_cls_render_enc, "setCullMode:", reinterpret_cast<objc::IMP>(+[](CypMTLRenderCommandEncoder* e, objc::SEL, uint64_t v) {
        if (!e) return;
        const uint32_t cv = static_cast<uint32_t>(v);
        if (e->raster.cull != cv) {
            e->raster.cull = cv;
            e->raster.dirty = true;
        }
    }));
    objc::register_method(g_cls_render_enc, "setFrontFacingWinding:", reinterpret_cast<objc::IMP>(+[](CypMTLRenderCommandEncoder* e, objc::SEL, uint64_t v) {
        if (!e) return;
        const uint32_t wv = static_cast<uint32_t>(v);
        if (e->raster.winding != wv) {
            e->raster.winding = wv;
            e->raster.dirty = true;
        }
    }));
    objc::register_method(g_cls_render_enc, "setTriangleFillMode:", reinterpret_cast<objc::IMP>(+[](CypMTLRenderCommandEncoder*, objc::SEL, uint64_t v) {
        static std::atomic<uint32_t> s_warn{0};
        if (v != 0 && s_warn.fetch_add(1, std::memory_order_relaxed) < 3) {
            CYP_LOGW(kTag, "setTriangleFillMode:%llu (lines) not implemented: triangles stay filled", static_cast<unsigned long long>(v));
        }
    }));
    objc::register_method(g_cls_render_enc, "setDepthClipMode:", reinterpret_cast<objc::IMP>(+[](CypMTLRenderCommandEncoder* e, objc::SEL, uint64_t v) {
        if (!e) return;
        const uint32_t mode = (v != 0) ? 1u : 0u;
        if (e->raster.depth_clip_mode != mode) {
            e->raster.depth_clip_mode = mode;
            e->raster.dirty = true;
            // Static depth clamp: the clamp is part of the pipeline, so the bound PSO is resolved again.
            if (g_static_depth_clamp && e->cmd_buf && e->active_pso) enc_bind_pso_pipeline(e, e->active_pso);
        }
        if (mode != 0 && !g_dyn_ds.depth_clamp_enable && !g_static_depth_clamp) {
            static std::atomic<uint32_t> s_warn{0};
            if (s_warn.fetch_add(1, std::memory_order_relaxed) < 3) {
                CYP_LOGW(kTag, "setDepthClipMode:Clamp not supported dynamically by driver: geometry outside depth range is clipped");
            }
        }
    }));
    objc::register_method(g_cls_render_enc, "setDepthBias:slopeScale:clamp:", reinterpret_cast<objc::IMP>(+[](CypMTLRenderCommandEncoder* e, objc::SEL, float bias, float slope, float clamp) {
        if (!e) return;
        if (e->raster.bias != bias || e->raster.bias_slope != slope || e->raster.bias_clamp != clamp) {
            e->raster.bias = bias;
            e->raster.bias_slope = slope;
            e->raster.bias_clamp = clamp;
            e->raster.dirty = true;
        }
    }));
    objc::register_method(g_cls_render_enc, "setBlendColorRed:green:blue:alpha:", reinterpret_cast<objc::IMP>(+[](CypMTLRenderCommandEncoder* e, objc::SEL, float r, float g, float b, float a) {
        if (!e) return;
        if (e->raster.blend_color[0] != r || e->raster.blend_color[1] != g ||
            e->raster.blend_color[2] != b || e->raster.blend_color[3] != a) {
            e->raster.blend_color[0] = r;
            e->raster.blend_color[1] = g;
            e->raster.blend_color[2] = b;
            e->raster.blend_color[3] = a;
            e->raster.dirty = true;
        }
    }));
    objc::register_method(g_cls_render_enc, "useHeaps:count:stages:", reinterpret_cast<objc::IMP>(+[](CypMTLRenderCommandEncoder*, objc::SEL, const void*, uint64_t, uint64_t) {}));
    objc::register_method(g_cls_render_enc, "useResource:usage:stages:", reinterpret_cast<objc::IMP>(+[](CypMTLRenderCommandEncoder*, objc::SEL, void*, uint64_t, uint64_t) {}));
    objc::register_method(g_cls_render_enc, "setVertexBuffer:offset:atIndex:",
        reinterpret_cast<objc::IMP>(+[](CypMTLRenderCommandEncoder* enc, objc::SEL, CypMTLBuffer* buf, uint64_t off, uint64_t idx) {
            enc_set_vertex_buffer(enc, buf, off, idx);
        }));
    objc::register_method(g_cls_render_enc, "setVertexBufferOffset:atIndex:",
        reinterpret_cast<objc::IMP>(+[](CypMTLRenderCommandEncoder* enc, objc::SEL, uint64_t off, uint64_t idx) {
            if (!enc || idx >= 32 || !enc->vs_buf_base[idx]) return;
            const uint64_t bda = enc->vs_buf_base[idx] + off;
            if (enc->vs_args.buffers[idx] != bda) {
                enc->vs_args.buffers[idx] = bda;
                if (stage_args_slot_in_table(idx)) enc->vs_args_dirty = true;
            }
            enc->vb_off[idx] = enc->vb_base_off[idx] + off;
        }));
    objc::register_method(g_cls_render_enc, "setVertexBuffer:offset:attributeStride:atIndex:",
        reinterpret_cast<objc::IMP>(+[](CypMTLRenderCommandEncoder* enc, objc::SEL, CypMTLBuffer* buf, uint64_t off, uint64_t stride, uint64_t idx) {
            enc_set_vertex_buffer(enc, buf, off, idx);
            enc_set_vertex_stride(enc, stride, idx);
        }));
    objc::register_method(g_cls_render_enc, "setVertexBufferOffset:attributeStride:atIndex:",
        reinterpret_cast<objc::IMP>(+[](CypMTLRenderCommandEncoder* enc, objc::SEL, uint64_t off, uint64_t stride, uint64_t idx) {
            if (!enc || idx >= 32 || !enc->vs_buf_base[idx]) return;
            const uint64_t bda = enc->vs_buf_base[idx] + off;
            if (enc->vs_args.buffers[idx] != bda) {
                enc->vs_args.buffers[idx] = bda;
                if (stage_args_slot_in_table(idx)) enc->vs_args_dirty = true;
            }
            enc->vb_off[idx] = enc->vb_base_off[idx] + off;
            enc_set_vertex_stride(enc, stride, idx);
        }));
    objc::register_method(g_cls_render_enc, "setVertexBuffers:offsets:attributeStrides:withRange:",
        reinterpret_cast<objc::IMP>(+[](CypMTLRenderCommandEncoder* enc, objc::SEL, CypMTLBuffer* const* bufs, const uint64_t* offs, const uint64_t* strides, NSRange r) {
            if (!enc) return;
            for (uint64_t i = 0; i < r.length && (r.location + i) < 32; ++i) {
                enc_set_vertex_buffer(enc, bufs ? bufs[i] : nullptr, offs ? offs[i] : 0, r.location + i);
                if (strides) enc_set_vertex_stride(enc, strides[i], r.location + i);
            }
        }));
    objc::register_method(g_cls_render_enc, "setVertexBytes:length:attributeStride:atIndex:",
        reinterpret_cast<objc::IMP>(+[](CypMTLRenderCommandEncoder* enc, objc::SEL, const void* bytes, uint64_t len, uint64_t stride, uint64_t idx) {
            if (!enc || idx >= 32 || !bytes || len == 0) return;
            VkBuffer vb = VK_NULL_HANDLE;
            VkDeviceSize vo = 0;
            uint64_t bda = alloc_args_ring(enc->rec, enc->cmd_buf, bytes, static_cast<size_t>(len), &vb, &vo);
            enc->vs_buf_base[idx] = bda;
            enc->vs_args.buffers[idx] = bda;
            if (stage_args_slot_in_table(idx)) enc->vs_args_dirty = true;
            ubo_slot_set_ring(enc->vs_ubo, idx, vb, bda, vo, kArgsRingBytes);
            enc->vb_buf[idx] = vb;
            enc->vb_off[idx] = vo;
            enc->vb_base_off[idx] = vo;
            enc->vb_end[idx] = vo + len;
            enc_set_vertex_stride(enc, stride, idx);
        }));
    objc::register_method(g_cls_render_enc, "setVertexBuffers:offsets:withRange:",
        reinterpret_cast<objc::IMP>(+[](CypMTLRenderCommandEncoder* enc, objc::SEL, CypMTLBuffer* const* bufs, const uint64_t* offs, NSRange r) {
            if (!enc) return;
            for (uint64_t i = 0; i < r.length && (r.location + i) < 32; ++i) {
                enc_set_vertex_buffer(enc, bufs ? bufs[i] : nullptr, offs ? offs[i] : 0, r.location + i);
            }
        }));
    objc::register_method(g_cls_render_enc, "setVertexBytes:length:atIndex:",
        reinterpret_cast<objc::IMP>(+[](CypMTLRenderCommandEncoder* enc, objc::SEL, const void* bytes, uint64_t len, uint64_t idx) {
            if (!enc || idx >= 32 || !bytes || len == 0) return;
            VkBuffer vb = VK_NULL_HANDLE;
            VkDeviceSize vo = 0;
            uint64_t bda = alloc_args_ring(enc->rec, enc->cmd_buf, bytes, static_cast<size_t>(len), &vb, &vo);
            enc->vs_buf_base[idx] = bda;
            enc->vs_args.buffers[idx] = bda;
            if (stage_args_slot_in_table(idx)) enc->vs_args_dirty = true;
            ubo_slot_set_ring(enc->vs_ubo, idx, vb, bda, vo, kArgsRingBytes);
            enc->vb_buf[idx] = vb;
            enc->vb_off[idx] = vo;
            enc->vb_base_off[idx] = vo;
            enc->vb_end[idx] = vo + len;
            enc->vb_stride[idx] = 0;
        }));
    objc::register_method(g_cls_render_enc, "setVertexTexture:atIndex:",
        reinterpret_cast<objc::IMP>(+[](CypMTLRenderCommandEncoder* enc, objc::SEL, CypMTLTexture* tex, uint64_t idx) {
            if (!enc || idx >= 64) return;
            const uint32_t slot = (tex && tex->gpu_id >= 0x10000001ULL) ? static_cast<uint32_t>(tex->gpu_id - 0x10000001ULL) : 0u;
            if (enc->vs_args.textures[idx] != slot) {
                enc->vs_args.textures[idx] = slot;
                enc->vs_args_dirty = true;
            }
        }));
    objc::register_method(g_cls_render_enc, "setVertexTextures:withRange:",
        reinterpret_cast<objc::IMP>(+[](CypMTLRenderCommandEncoder* enc, objc::SEL, CypMTLTexture* const* texs, NSRange r) {
            if (!enc) return;
            for (uint64_t i = 0; i < r.length && (r.location + i) < 64; ++i) {
                CypMTLTexture* t = texs ? texs[i] : nullptr;
                const uint32_t slot = (t && t->gpu_id >= 0x10000001ULL) ? static_cast<uint32_t>(t->gpu_id - 0x10000001ULL) : 0u;
                if (enc->vs_args.textures[r.location + i] != slot) {
                    enc->vs_args.textures[r.location + i] = slot;
                    enc->vs_args_dirty = true;
                }
            }
        }));
    objc::register_method(g_cls_render_enc, "setVertexSamplerState:atIndex:",
        reinterpret_cast<objc::IMP>(+[](CypMTLRenderCommandEncoder* enc, objc::SEL, ExtraMetalTypes::SamplerState* smp, uint64_t idx) {
            if (!enc || idx >= 16) return;
            const uint32_t slot = (smp && smp->gpu_id >= 0x20000001ULL) ? static_cast<uint32_t>(smp->gpu_id - 0x20000001ULL) : 0u;
            if (enc->vs_args.samplers[idx] != slot) {
                enc->vs_args.samplers[idx] = slot;
                enc->vs_args_dirty = true;
            }
        }));
    objc::register_method(g_cls_render_enc, "setVertexSamplerStates:withRange:",
        reinterpret_cast<objc::IMP>(+[](CypMTLRenderCommandEncoder* enc, objc::SEL, ExtraMetalTypes::SamplerState* const* smps, NSRange r) {
            if (!enc) return;
            for (uint64_t i = 0; i < r.length && (r.location + i) < 16; ++i) {
                auto* s = smps ? smps[i] : nullptr;
                const uint32_t slot = (s && s->gpu_id >= 0x20000001ULL) ? static_cast<uint32_t>(s->gpu_id - 0x20000001ULL) : 0u;
                if (enc->vs_args.samplers[r.location + i] != slot) {
                    enc->vs_args.samplers[r.location + i] = slot;
                    enc->vs_args_dirty = true;
                }
            }
        }));
    objc::register_method(g_cls_render_enc, "setFragmentBuffer:offset:atIndex:",
        reinterpret_cast<objc::IMP>(+[](CypMTLRenderCommandEncoder* enc, objc::SEL, CypMTLBuffer* buf, uint64_t off, uint64_t idx) {
            if (!enc || idx >= 32) return;
            uint64_t base = buf ? buf->vk_buf.device_address : 0;
            uint64_t bda = base ? (base + off) : 0;
            enc->fs_buf_base[idx] = base;
            ubo_slot_set_buffer(enc->fs_ubo, idx, buf);
            if (enc->fs_args.buffers[idx] != bda) {
                enc->fs_args.buffers[idx] = bda;
                if (stage_args_slot_in_table(idx)) enc->fs_args_dirty = true;
            }
        }));
    objc::register_method(g_cls_render_enc, "setFragmentBufferOffset:atIndex:",
        reinterpret_cast<objc::IMP>(+[](CypMTLRenderCommandEncoder* enc, objc::SEL, uint64_t off, uint64_t idx) {
            if (!enc || idx >= 32 || !enc->fs_buf_base[idx]) return;
            uint64_t bda = enc->fs_buf_base[idx] + off;
            if (enc->fs_args.buffers[idx] != bda) {
                enc->fs_args.buffers[idx] = bda;
                if (stage_args_slot_in_table(idx)) enc->fs_args_dirty = true;
            }
        }));
    objc::register_method(g_cls_render_enc, "setFragmentBuffers:offsets:withRange:",
        reinterpret_cast<objc::IMP>(+[](CypMTLRenderCommandEncoder* enc, objc::SEL, CypMTLBuffer* const* bufs, const uint64_t* offs, NSRange r) {
            if (!enc) return;
            for (uint64_t i = 0; i < r.length && (r.location + i) < 32; ++i) {
                uint64_t idx = r.location + i;
                CypMTLBuffer* b = bufs ? bufs[i] : nullptr;
                uint64_t off = offs ? offs[i] : 0;
                uint64_t base = b ? b->vk_buf.device_address : 0;
                uint64_t bda = base ? (base + off) : 0;
                enc->fs_buf_base[idx] = base;
                ubo_slot_set_buffer(enc->fs_ubo, idx, b);
                if (enc->fs_args.buffers[idx] != bda) {
                    enc->fs_args.buffers[idx] = bda;
                    if (stage_args_slot_in_table(idx)) enc->fs_args_dirty = true;
                }
            }
        }));
    objc::register_method(g_cls_render_enc, "setFragmentBytes:length:atIndex:",
        reinterpret_cast<objc::IMP>(+[](CypMTLRenderCommandEncoder* enc, objc::SEL, const void* bytes, uint64_t len, uint64_t idx) {
            if (!enc || idx >= 32 || !bytes || len == 0) return;
            VkBuffer vb = VK_NULL_HANDLE;
            VkDeviceSize vo = 0;
            uint64_t bda = alloc_args_ring(enc->rec, enc->cmd_buf, bytes, static_cast<size_t>(len), &vb, &vo);
            enc->fs_buf_base[idx] = bda;
            ubo_slot_set_ring(enc->fs_ubo, idx, vb, bda, vo, kArgsRingBytes);
            enc->fs_args.buffers[idx] = bda;
            if (stage_args_slot_in_table(idx)) enc->fs_args_dirty = true;
        }));
    objc::register_method(g_cls_render_enc, "setFragmentTexture:atIndex:",
        reinterpret_cast<objc::IMP>(+[](CypMTLRenderCommandEncoder* enc, objc::SEL, CypMTLTexture* tex, uint64_t idx) {
            if (!enc || idx >= 64) return;
            if (idx < 4) enc->fs_tex_obj[idx] = tex;
            const uint32_t slot = (tex && tex->gpu_id >= 0x10000001ULL) ? static_cast<uint32_t>(tex->gpu_id - 0x10000001ULL) : 0u;
            if (enc->fs_args.textures[idx] != slot) {
                enc->fs_args.textures[idx] = slot;
                enc->fs_args_dirty = true;
            }
        }));
    objc::register_method(g_cls_render_enc, "setFragmentTextures:withRange:",
        reinterpret_cast<objc::IMP>(+[](CypMTLRenderCommandEncoder* enc, objc::SEL, CypMTLTexture* const* texs, NSRange r) {
            if (!enc) return;
            for (uint64_t i = 0; i < r.length && (r.location + i) < 64; ++i) {
                CypMTLTexture* t = texs ? texs[i] : nullptr;
                if (r.location + i < 4) enc->fs_tex_obj[r.location + i] = t;
                const uint32_t slot = (t && t->gpu_id >= 0x10000001ULL) ? static_cast<uint32_t>(t->gpu_id - 0x10000001ULL) : 0u;
                if (enc->fs_args.textures[r.location + i] != slot) {
                    enc->fs_args.textures[r.location + i] = slot;
                    enc->fs_args_dirty = true;
                }
            }
        }));
    objc::register_method(g_cls_render_enc, "setFragmentSamplerState:atIndex:",
        reinterpret_cast<objc::IMP>(+[](CypMTLRenderCommandEncoder* enc, objc::SEL, ExtraMetalTypes::SamplerState* smp, uint64_t idx) {
            if (!enc || idx >= 16) return;
            const uint32_t slot = (smp && smp->gpu_id >= 0x20000001ULL) ? static_cast<uint32_t>(smp->gpu_id - 0x20000001ULL) : 0u;
            if (enc->fs_args.samplers[idx] != slot) {
                enc->fs_args.samplers[idx] = slot;
                enc->fs_args_dirty = true;
            }
        }));
    objc::register_method(g_cls_render_enc, "setFragmentSamplerStates:withRange:",
        reinterpret_cast<objc::IMP>(+[](CypMTLRenderCommandEncoder* enc, objc::SEL, ExtraMetalTypes::SamplerState* const* smps, NSRange r) {
            if (!enc) return;
            for (uint64_t i = 0; i < r.length && (r.location + i) < 16; ++i) {
                auto* s = smps ? smps[i] : nullptr;
                const uint32_t slot = (s && s->gpu_id >= 0x20000001ULL) ? static_cast<uint32_t>(s->gpu_id - 0x20000001ULL) : 0u;
                if (enc->fs_args.samplers[r.location + i] != slot) {
                    enc->fs_args.samplers[r.location + i] = slot;
                    enc->fs_args_dirty = true;
                }
            }
        }));
    objc::register_method(g_cls_render_enc, "drawPrimitives:vertexStart:vertexCount:", reinterpret_cast<objc::IMP>(&enc_draw_primitives));
    objc::register_method(g_cls_render_enc, "drawPrimitives:vertexStart:vertexCount:instanceCount:",
        reinterpret_cast<objc::IMP>(+[](CypMTLRenderCommandEncoder* enc, objc::SEL, uint64_t prim, uint64_t vs, uint64_t vc, uint64_t ic) {
            enc_draw_primitives_impl(enc, prim, vs, vc, ic, 0);
        }));
    objc::register_method(g_cls_render_enc, "drawPrimitives:vertexStart:vertexCount:instanceCount:baseInstance:",
        reinterpret_cast<objc::IMP>(+[](CypMTLRenderCommandEncoder* enc, objc::SEL, uint64_t prim, uint64_t vs, uint64_t vc, uint64_t ic, uint64_t bi) {
            enc_draw_primitives_impl(enc, prim, vs, vc, ic, bi);
        }));
    objc::register_method(g_cls_render_enc, "drawPrimitives:indirectBuffer:indirectBufferOffset:",
        reinterpret_cast<objc::IMP>(+[](CypMTLRenderCommandEncoder* enc, objc::SEL, uint64_t prim, CypMTLBuffer* ibuf, uint64_t ioff) {
            if (!enc || !enc->rec || enc->rec->cmd == VK_NULL_HANDLE || !enc->in_render_pass ||
                !ibuf || ibuf->vk_buf.buffer == VK_NULL_HANDLE) return;
            if (bisect_skip_render(enc)) return;
            liveness::on_draw(enc);
            VkPipeline pipe = enc->bound_pipeline ? enc->bound_pipeline : render_pso_main_pipeline(enc->active_pso);
            if (pipe == VK_NULL_HANDLE) return;
            bool ready = ensure_bindless_infra();
            PushConstantsData pc{};
            if (ready) {
                resolve_draw_push_constants(enc, pc);
                if (bd_pred_skip(enc, pc, 0)) return;
            }
            probe_log_draw(enc, "drawIndirect");
            RecGuard rg(enc->rec);
            if (ready) {
                bind_graphics_push_and_desc_locked(enc->rec, pc, enc);
            }
            if (!cmd_set_primitive_type(enc->rec, prim, enc->active_pso && !enc->active_pso->rasterization_enabled)) return;
            apply_raster_state_locked(enc);
            bind_vertex_buffers_locked(enc);
            const draw_fence::Decision fence = draw_fence_pre_locked(enc, false, draw_fence::kIndirect, 1);
            vkCmdDrawIndirect(enc->rec->cmd, ibuf->vk_buf.buffer, ioff, 1, 16);
            draw_fence_locked(enc, fence);
            draw_breadcrumb_locked(enc, "drawIndirect", 0, 0, 0, 0, nullptr, 0, 0);
            ++enc->prof_draws;
        }));
    objc::register_method(g_cls_render_enc, "drawIndexedPrimitives:indexCount:indexType:indexBuffer:indexBufferOffset:",
        reinterpret_cast<objc::IMP>(+[](CypMTLRenderCommandEncoder* enc, objc::SEL, uint64_t prim, uint64_t icnt, uint64_t itype, CypMTLBuffer* ibuf, uint64_t ioff) {
            enc_draw_indexed_impl(enc, prim, icnt, itype, ibuf, ioff, 1, 0, 0);
        }));
    objc::register_method(g_cls_render_enc, "drawIndexedPrimitives:indexCount:indexType:indexBuffer:indexBufferOffset:instanceCount:baseVertex:baseInstance:",
        reinterpret_cast<objc::IMP>(+[](CypMTLRenderCommandEncoder* enc, objc::SEL, uint64_t prim, uint64_t icnt, uint64_t itype, CypMTLBuffer* ibuf, uint64_t ioff, uint64_t inst, int64_t bv, uint64_t bi) {
            enc_draw_indexed_impl(enc, prim, icnt, itype, ibuf, ioff, inst, bv, bi);
        }));
    objc::register_method(g_cls_render_enc, "drawIndexedPrimitives:indexType:indexBuffer:indexBufferOffset:indirectBuffer:indirectBufferOffset:",
        reinterpret_cast<objc::IMP>(+[](CypMTLRenderCommandEncoder* enc, objc::SEL, uint64_t prim, uint64_t itype, CypMTLBuffer* ibuf, uint64_t ioff, CypMTLBuffer* indbuf, uint64_t indoff) {
            if (!enc || !enc->rec || enc->rec->cmd == VK_NULL_HANDLE || !enc->in_render_pass ||
                !ibuf || ibuf->vk_buf.buffer == VK_NULL_HANDLE ||
                !indbuf || indbuf->vk_buf.buffer == VK_NULL_HANDLE) return;
            if (bisect_skip_render(enc)) return;
            liveness::on_draw(enc);
            VkPipeline pipe = enc->bound_pipeline ? enc->bound_pipeline : render_pso_main_pipeline(enc->active_pso);
            if (pipe == VK_NULL_HANDLE) return;
            bool ready = ensure_bindless_infra();
            PushConstantsData pc{};
            if (ready) {
                resolve_draw_push_constants(enc, pc);
                if (bd_pred_skip(enc, pc, 0)) return;
            }
            VkIndexType vk_it = (itype == 0) ? VK_INDEX_TYPE_UINT16 : VK_INDEX_TYPE_UINT32;
            probe_log_draw(enc, "drawIndexedIndirect");
            RecGuard rg(enc->rec);
            if (ready) {
                bind_graphics_push_and_desc_locked(enc->rec, pc, enc);
            }
            if (!cmd_set_primitive_type(enc->rec, prim, enc->active_pso && !enc->active_pso->rasterization_enabled)) return;
            apply_raster_state_locked(enc);
            if (ioff >= ibuf->vk_buf.size) {
                g_oob_ib.fetch_add(1, std::memory_order_relaxed);
                return;
            }
            bind_index_buffer_locked(enc, ibuf->vk_buf.buffer, ioff, vk_it);
            bind_vertex_buffers_locked(enc);
            const draw_fence::Decision fence = draw_fence_pre_locked(enc, true, draw_fence::kIndirect, 1);
            vkCmdDrawIndexedIndirect(enc->rec->cmd, indbuf->vk_buf.buffer, indoff, 1, 20);
            // Count 0: the index count is in the indirect arguments; the dump still checks the index buffer is live.
            draw_fence_locked(enc, fence);
            draw_breadcrumb_locked(enc, "drawIndexedIndirect", 0, 0, 0, 0, ibuf, ioff,
                                   vk_it == VK_INDEX_TYPE_UINT16 ? 2u : 4u);
            ++enc->prof_draws;
        }));
    objc::register_method(g_cls_render_enc, "pushDebugGroup:", reinterpret_cast<objc::IMP>(+[](CypMTLRenderCommandEncoder*, objc::SEL, void*) {}));
    objc::register_method(g_cls_render_enc, "popDebugGroup", reinterpret_cast<objc::IMP>(+[](CypMTLRenderCommandEncoder*, objc::SEL) {}));
    objc::register_method(g_cls_render_enc, "setLabel:", reinterpret_cast<objc::IMP>(+[](CypMTLRenderCommandEncoder*, objc::SEL, void*) {}));
    objc::register_method(g_cls_render_enc, "endEncoding", reinterpret_cast<objc::IMP>(&enc_end_encoding));

    g_cls_compute_enc = objc::register_class("CypMTLComputeCommandEncoder", nsobj, sizeof(CypMTLComputeCommandEncoder));
    objc::register_method(g_cls_compute_enc, "setComputePipelineState:", reinterpret_cast<objc::IMP>(&cenc_set_pso));
    objc::register_method(g_cls_compute_enc, "useHeaps:count:", reinterpret_cast<objc::IMP>(+[](CypMTLComputeCommandEncoder*, objc::SEL, const void*, uint64_t) {}));
    objc::register_method(g_cls_compute_enc, "useResource:usage:", reinterpret_cast<objc::IMP>(+[](CypMTLComputeCommandEncoder*, objc::SEL, void*, uint64_t) {}));
    objc::register_method(g_cls_compute_enc, "setBuffer:offset:atIndex:",
        reinterpret_cast<objc::IMP>(+[](CypMTLComputeCommandEncoder* enc, objc::SEL, CypMTLBuffer* buf, uint64_t off, uint64_t idx) {
            if (!enc || idx >= 32) return;
            uint64_t base = buf ? buf->vk_buf.device_address : 0;
            enc->cs_buf_base[idx] = base;
            ubo_slot_set_buffer(enc->cs_ubo, idx, buf);
            cenc_set_buffer_slot(enc, idx, base ? (base + off) : 0);
        }));
    objc::register_method(g_cls_compute_enc, "setBufferOffset:atIndex:",
        reinterpret_cast<objc::IMP>(+[](CypMTLComputeCommandEncoder* enc, objc::SEL, uint64_t off, uint64_t idx) {
            if (!enc || idx >= 32 || !enc->cs_buf_base[idx]) return;
            cenc_set_buffer_slot(enc, idx, enc->cs_buf_base[idx] + off);
        }));
    objc::register_method(g_cls_compute_enc, "setBuffers:offsets:withRange:",
        reinterpret_cast<objc::IMP>(+[](CypMTLComputeCommandEncoder* enc, objc::SEL, CypMTLBuffer* const* bufs, const uint64_t* offs, NSRange r) {
            if (!enc) return;
            for (uint64_t i = 0; i < r.length && (r.location + i) < 32; ++i) {
                uint64_t idx = r.location + i;
                CypMTLBuffer* b = bufs ? bufs[i] : nullptr;
                uint64_t off = offs ? offs[i] : 0;
                uint64_t base = b ? b->vk_buf.device_address : 0;
                enc->cs_buf_base[idx] = base;
                ubo_slot_set_buffer(enc->cs_ubo, idx, b);
                cenc_set_buffer_slot(enc, idx, base ? (base + off) : 0);
            }
        }));
    objc::register_method(g_cls_compute_enc, "setBytes:length:atIndex:",
        reinterpret_cast<objc::IMP>(+[](CypMTLComputeCommandEncoder* enc, objc::SEL, const void* bytes, uint64_t len, uint64_t idx) {
            if (!enc || idx >= 32 || !bytes || len == 0) return;
            VkBuffer vb = VK_NULL_HANDLE;
            VkDeviceSize vo = 0;
            uint64_t bda = alloc_args_ring(enc->cmd_buf, enc->cmd_buf, bytes, static_cast<size_t>(len), &vb, &vo);
            enc->cs_buf_base[idx] = bda;
            ubo_slot_set_ring(enc->cs_ubo, idx, vb, bda, vo, kArgsRingBytes);
            cenc_set_buffer_slot(enc, idx, bda);
        }));
    objc::register_method(g_cls_compute_enc, "setTexture:atIndex:",
        reinterpret_cast<objc::IMP>(+[](CypMTLComputeCommandEncoder* enc, objc::SEL, CypMTLTexture* tex, uint64_t idx) {
            if (!enc || idx >= 64) return;
            cenc_set_table_word(enc, enc->cs_args.textures[idx],
                                (tex && tex->gpu_id >= 0x10000001ULL) ? static_cast<uint32_t>(tex->gpu_id - 0x10000001ULL)
                                                                      : 0u);
        }));
    objc::register_method(g_cls_compute_enc, "setTextures:withRange:",
        reinterpret_cast<objc::IMP>(+[](CypMTLComputeCommandEncoder* enc, objc::SEL, CypMTLTexture* const* texs, NSRange r) {
            if (!enc) return;
            for (uint64_t i = 0; i < r.length && (r.location + i) < 64; ++i) {
                CypMTLTexture* t = texs ? texs[i] : nullptr;
                cenc_set_table_word(enc, enc->cs_args.textures[r.location + i],
                                    (t && t->gpu_id >= 0x10000001ULL) ? static_cast<uint32_t>(t->gpu_id - 0x10000001ULL)
                                                                      : 0u);
            }
        }));
    objc::register_method(g_cls_compute_enc, "setSamplerState:atIndex:",
        reinterpret_cast<objc::IMP>(+[](CypMTLComputeCommandEncoder* enc, objc::SEL, ExtraMetalTypes::SamplerState* smp, uint64_t idx) {
            if (!enc || idx >= 16) return;
            cenc_set_table_word(enc, enc->cs_args.samplers[idx],
                                (smp && smp->gpu_id >= 0x20000001ULL) ? static_cast<uint32_t>(smp->gpu_id - 0x20000001ULL)
                                                                      : 0u);
        }));
    objc::register_method(g_cls_compute_enc, "setSamplerStates:withRange:",
        reinterpret_cast<objc::IMP>(+[](CypMTLComputeCommandEncoder* enc, objc::SEL, ExtraMetalTypes::SamplerState* const* smps, NSRange r) {
            if (!enc) return;
            for (uint64_t i = 0; i < r.length && (r.location + i) < 16; ++i) {
                auto* s = smps ? smps[i] : nullptr;
                cenc_set_table_word(enc, enc->cs_args.samplers[r.location + i],
                                    (s && s->gpu_id >= 0x20000001ULL) ? static_cast<uint32_t>(s->gpu_id - 0x20000001ULL)
                                                                      : 0u);
            }
        }));
    objc::register_method(g_cls_compute_enc, "setThreadgroupMemoryLength:atIndex:", reinterpret_cast<objc::IMP>(+[](CypMTLComputeCommandEncoder*, objc::SEL, uint64_t, uint64_t) {}));
    objc::register_method(g_cls_compute_enc, "dispatchThreadgroups:threadsPerThreadgroup:", reinterpret_cast<objc::IMP>(&cenc_dispatch));
    objc::register_method(g_cls_compute_enc, "dispatchThreads:threadsPerThreadgroup:", reinterpret_cast<objc::IMP>(&cenc_dispatch_threads));
    objc::register_method(g_cls_compute_enc, "dispatchThreadgroupsWithIndirectBuffer:indirectBufferOffset:threadsPerThreadgroup:",
        reinterpret_cast<objc::IMP>(+[](CypMTLComputeCommandEncoder* enc, objc::SEL, CypMTLBuffer* ibuf, uint64_t ioff, MTLSize tg) {
            if (!ibuf || ibuf->vk_buf.buffer == VK_NULL_HANDLE) return;
            static const uint32_t no_grid[3] = {0, 0, 0};
            PushConstantsData pc{};
            const VkPipeline pipe = cenc_prepare_dispatch_args(enc, tg, no_grid, pc);
            if (pipe == VK_NULL_HANDLE) return;
            const bool legacy = legacy_record_paths();
            if (legacy) {  // see cenc_dispatch
                RecGuard rg(enc->cmd_buf);
                if (!cenc_dispatch_prologue_locked(enc, pipe, pc, /*indirect=*/true)) return;
            }
            RecGuard rg(enc->cmd_buf);
            if (!legacy && !cenc_dispatch_prologue_locked(enc, pipe, pc, /*indirect=*/true)) return;
            cs_tg_stats::count_indirect(tg);
            vkCmdDispatchIndirect(enc->cmd_buf->cmd, ibuf->vk_buf.buffer, ioff);
            enc->cmd_buf->compute_finish_pending = true;
            if (g_bc_forensic) flush_compute_writes_locked(enc->cmd_buf);
            if (bc_wanted(enc->cmd_buf)) {
                breadcrumb(enc->cmd_buf, enc->cmd_buf->cmd,
                           "dispatchIndirect " + trace_fn_tag(enc->active_pso->fn) + " tg=" + std::to_string(tg.width) + "x" +
                               std::to_string(tg.height) + "x" + std::to_string(tg.depth),
                           ibuf->vk_buf.device_address + ioff);
            }
        }));
    objc::register_method(g_cls_compute_enc, "pushDebugGroup:", reinterpret_cast<objc::IMP>(+[](CypMTLComputeCommandEncoder*, objc::SEL, void*) {}));
    objc::register_method(g_cls_compute_enc, "popDebugGroup", reinterpret_cast<objc::IMP>(+[](CypMTLComputeCommandEncoder*, objc::SEL) {}));
    objc::register_method(g_cls_compute_enc, "setLabel:", reinterpret_cast<objc::IMP>(+[](CypMTLComputeCommandEncoder*, objc::SEL, void*) {}));
    objc::register_method(g_cls_compute_enc, "endEncoding", reinterpret_cast<objc::IMP>(&cenc_end_encoding));

    // Ray tracing (docs/raytracing.md): acceleration structures, linked functions, function tables. Last, because it
    // adds methods to the device, heap, library, command buffer, compute pipeline and compute encoder classes. The
    // classes exist on every device; they create nothing unless the Vulkan device has ray queries, and the game does
    // not ask while supportsRaytracing says NO.
    rt::register_classes(nsobj, ExtraMetalTypes::cls_heap());

    g_cls_layer = objc::lookup_class("CAMetalLayer");
    if (!g_cls_layer) {
        g_cls_layer = objc::register_class("CAMetalLayer", nsobj, sizeof(CypCAMetalLayer));
    } else {
        g_cls_layer->instance_size = std::max(g_cls_layer->instance_size, sizeof(CypCAMetalLayer));
    }
    objc::register_class_method(g_cls_layer, "layer", reinterpret_cast<objc::IMP>(+[](objc::ObjcClass* c, objc::SEL) -> void* {
        auto* l = static_cast<CypCAMetalLayer*>(objc::alloc_object(c, sizeof(CypCAMetalLayer)));
        l->pixel_format = 80;
        // macOS: drawableSize starts as the view's backing size, i.e. the (fullscreen) screen the game sees.
        const auto dc = frameworks::get_display_config();
        l->width = static_cast<uint32_t>(dc.width * dc.scale_factor);
        l->height = static_cast<uint32_t>(dc.height * dc.scale_factor);
        l->framebuffer_only = true;
        return l;
    }));
    objc::register_method(g_cls_layer, "setDevice:", reinterpret_cast<objc::IMP>(&layer_set_device));
    objc::register_method(g_cls_layer, "device", reinterpret_cast<objc::IMP>(+[](CypCAMetalLayer* l, objc::SEL) -> void* { return (l && l->device) ? l->device : g_default_device; }));
    objc::register_method(g_cls_layer, "setPixelFormat:", reinterpret_cast<objc::IMP>(&layer_set_fmt));
    objc::register_method(g_cls_layer, "pixelFormat", reinterpret_cast<objc::IMP>(+[](CypCAMetalLayer* l, objc::SEL) -> uint64_t { return l ? l->pixel_format : 80; }));
    objc::register_method(g_cls_layer, "setDrawableSize:", reinterpret_cast<objc::IMP>(&layer_set_size));
    objc::register_method(g_cls_layer, "nextDrawable", reinterpret_cast<objc::IMP>(&layer_next_drawable));
    objc::register_method(g_cls_layer, "setOpaque:", reinterpret_cast<objc::IMP>(+[](CypCAMetalLayer*, objc::SEL, bool) {}));
    objc::register_method(g_cls_layer, "isOpaque", reinterpret_cast<objc::IMP>(+[](CypCAMetalLayer*, objc::SEL) -> bool { return true; }));
    objc::register_method(g_cls_layer, "setFramebufferOnly:", reinterpret_cast<objc::IMP>(+[](CypCAMetalLayer* l, objc::SEL, bool v) { if (l) l->framebuffer_only = v; }));
    objc::register_method(g_cls_layer, "framebufferOnly", reinterpret_cast<objc::IMP>(+[](CypCAMetalLayer* l, objc::SEL) -> bool { return l ? l->framebuffer_only : true; }));
    objc::register_method(g_cls_layer, "setMagnificationFilter:", reinterpret_cast<objc::IMP>(+[](CypCAMetalLayer*, objc::SEL, void*) {}));
    objc::register_method(g_cls_layer, "setMinificationFilter:", reinterpret_cast<objc::IMP>(+[](CypCAMetalLayer*, objc::SEL, void*) {}));
    objc::register_method(g_cls_layer, "setContentsGravity:", reinterpret_cast<objc::IMP>(+[](CypCAMetalLayer*, objc::SEL, void*) {}));
    objc::register_method(g_cls_layer, "setBackgroundColor:", reinterpret_cast<objc::IMP>(+[](CypCAMetalLayer*, objc::SEL, void*) {}));
    objc::register_method(g_cls_layer, "setMaximumDrawableCount:", reinterpret_cast<objc::IMP>(+[](CypCAMetalLayer*, objc::SEL, uint64_t) {}));
    objc::register_method(g_cls_layer, "maximumDrawableCount", reinterpret_cast<objc::IMP>(+[](CypCAMetalLayer*, objc::SEL) -> uint64_t { return 3; }));
    objc::register_method(g_cls_layer, "setDisplaySyncEnabled:", reinterpret_cast<objc::IMP>(+[](CypCAMetalLayer*, objc::SEL, bool) {}));
    objc::register_method(g_cls_layer, "displaySyncEnabled", reinterpret_cast<objc::IMP>(+[](CypCAMetalLayer*, objc::SEL) -> bool { return true; }));
    objc::register_method(g_cls_layer, "setColorspace:", reinterpret_cast<objc::IMP>(+[](CypCAMetalLayer*, objc::SEL, void*) {}));
    objc::register_method(g_cls_layer, "setWantsExtendedDynamicRangeContent:", reinterpret_cast<objc::IMP>(+[](CypCAMetalLayer*, objc::SEL, bool) {}));
    objc::register_method(g_cls_layer, "setEDRMetadata:", reinterpret_cast<objc::IMP>(+[](CypCAMetalLayer*, objc::SEL, void*) {}));

    g_cls_drawable = objc::register_class("CypCAMetalDrawable", nsobj, sizeof(CypCAMetalDrawable));
    objc::register_method(g_cls_drawable, "texture", reinterpret_cast<objc::IMP>(&drawable_texture));
    objc::register_method(g_cls_drawable, "layer", reinterpret_cast<objc::IMP>(+[](CypCAMetalDrawable* d, objc::SEL) -> void* { return d ? d->layer : nullptr; }));
    objc::register_method(g_cls_drawable, "drawableID", reinterpret_cast<objc::IMP>(+[](CypCAMetalDrawable* d, objc::SEL) -> uint64_t { return d ? d->drawable_id : 0; }));
    objc::register_method(g_cls_drawable, "presentedTime", reinterpret_cast<objc::IMP>(+[](CypCAMetalDrawable* d, objc::SEL) -> double { return d ? d->presented_time : 0.0; }));
    objc::register_method(g_cls_drawable, "present", reinterpret_cast<objc::IMP>(+[](CypCAMetalDrawable*, objc::SEL) {}));
    objc::register_method(g_cls_drawable, "presentAtTime:", reinterpret_cast<objc::IMP>(+[](CypCAMetalDrawable*, objc::SEL, double) {}));
    objc::register_method(g_cls_drawable, "presentAfterMinimumDuration:", reinterpret_cast<objc::IMP>(+[](CypCAMetalDrawable*, objc::SEL, double) {}));
    objc::register_method(g_cls_drawable, "addPresentedHandler:", reinterpret_cast<objc::IMP>(&drawable_add_presented_handler));

    // Register Metal C entrypoints and descriptor classes in SymbolResolver
    auto reg_mtl = [&](const char* name, auto ptr) {
        resolver.register_host_library_symbol("Metal", name, reinterpret_cast<void*>(ptr));
    };
    reg_mtl("_MTLCreateSystemDefaultDevice", +[]() -> void* {
        CYP_LOGI(kTag, "MTLCreateSystemDefaultDevice() called");
        return mtl_create_system_default_device();
    });
    reg_mtl("_MTLCopyAllDevices", &mtl_copy_all_devices);
    reg_mtl("_MTLCopyAllDevicesWithObserver", &mtl_copy_all_devices_obs);
    reg_mtl("_MTLRemoveDeviceObserver", +[](void*) {});
    reg_mtl("_OBJC_CLASS_$_MTLTextureDescriptor", g_cls_tex_desc);
    reg_mtl("_OBJC_CLASS_$_MTLHeapDescriptor", ExtraMetalTypes::cls_heap_desc());
    reg_mtl("_OBJC_CLASS_$_MTLSamplerDescriptor", ExtraMetalTypes::cls_sampler_desc());
    reg_mtl("_OBJC_CLASS_$_MTLRenderPassDescriptor", g_cls_rp_desc);
    reg_mtl("_OBJC_CLASS_$_MTLRenderPipelineDescriptor", g_cls_pso_desc);
    reg_mtl("_OBJC_CLASS_$_MTLVertexDescriptor", g_cls_vtx_desc);
    reg_mtl("_OBJC_CLASS_$_MTLVertexAttributeDescriptor", g_cls_vtx_attr);
    reg_mtl("_OBJC_CLASS_$_MTLVertexBufferLayoutDescriptor", g_cls_vtx_layout);
    reg_mtl("_OBJC_CLASS_$_MTLComputePipelineDescriptor", ExtraMetalTypes::cls_compute_desc());
    reg_mtl("_OBJC_CLASS_$_MTLDepthStencilDescriptor", ExtraMetalTypes::cls_ds_desc());
    reg_mtl("_OBJC_CLASS_$_MTLStencilDescriptor", ExtraMetalTypes::cls_stencil_desc());

    // Autorelease is honoured for the Metal classes: their host code holds what it stores (functions, drawables,
    // events, encoders) and releases resources through the deferred queue, so an autoreleased instance can die
    // when its pool is popped, like an explicitly released one already does. Classes of the other shims keep the
    // old "autorelease does nothing" behaviour until their containers retain what they store (the "ObjC objects"
    // log line counts what that leaves behind). Marker file cyport_no_autorelease turns it off everywhere.
    const size_t managed = objc::set_pool_managed_by_prefix({"CypMTL", "MTL", "CypCAMetalDrawable"});
    CYP_LOGI(kTag, "Autorelease pools: %s; %zu Metal classes are pool-managed",
             objc::autorelease_enabled() ? "on" : "OFF (cyport_no_autorelease)", managed);
