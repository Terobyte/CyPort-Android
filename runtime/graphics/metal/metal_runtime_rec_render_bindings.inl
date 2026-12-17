// Resolves the pipeline of `pso` for the encoder's pass (and, with g_static_depth_clamp, its depth clip mode) and binds
// it now or leaves it pending for the next draw.
void enc_bind_pso_pipeline(CypMTLRenderCommandEncoder* enc, CypMTLRenderPipelineState* pso) {
    VkPipeline target_pipe = resolve_pso_pipeline(enc, pso);
    // Same pipeline: already bound in rec->cmd if this encoder owns it (or pending, see below), and re-bound by
    // apply_raster_state_locked when the encoder takes ownership back.
    if (target_pipe == enc->bound_pipeline && target_pipe != VK_NULL_HANDLE) return;
    enc->bound_pipeline = target_pipe;
    enc->vb_pipe_rebound = true;
    if (enc->in_render_pass && target_pipe != VK_NULL_HANDLE && enc->rec) {
        if (!legacy_record_paths()) {
            // R5: bound by the next draw under its own recording lock (apply_raster_state_locked) instead of a lock
            // round here; a pipeline replaced before any draw is never bound at all.
            enc->pipe_pending = true;
            return;
        }
        RecGuard rg(enc->rec);
        if (enc->rec->raster_owner == enc) {
            vkCmdBindPipeline(enc->rec->cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, target_pipe);
            hot_add(kHotPipeBinds);
            enc->pipe_pending = false;
        }
    }
}

void enc_set_pso(CypMTLRenderCommandEncoder* enc, objc::SEL, CypMTLRenderPipelineState* pso) {
    if (!enc || !enc->cmd_buf || !pso) return;
    enc->active_pso = pso;
    if (g_rp_narrow && (!pso->vertex_fn || !pso->vertex_fn->spv_no_mem_writes ||
                        (pso->fragment_fn && !pso->fragment_fn->spv_no_mem_writes))) {
        // cyport_rp_narrow_deps: the next game render pass of this command buffer keeps its full dependency.
        enc->cmd_buf->rpn_pass_writes.store(true, std::memory_order_relaxed);
    }
    // The pass description (PSO list) is only read for GPU-profiled command buffers and frame-probe passes.
    const bool want_pass_desc = enc->probe_pass || bc_wanted(enc->cmd_buf);
    // Read first (no write while unchanged): parallel sub-encoders of one command buffer share this line. Nothing at
    // all once the trace is at its cap (trace_cb_full): no tag string, no write to the shared line.
    const bool new_trace = !trace_cb_full(enc->cmd_buf) &&
                           enc->cmd_buf->last_traced_pso.load(std::memory_order_relaxed) != pso &&
                           enc->cmd_buf->last_traced_pso.exchange(pso, std::memory_order_relaxed) != pso;
    if (new_trace || want_pass_desc) {
        const std::string tag = trace_fn_tag(pso->vertex_fn) + "+" + trace_fn_tag(pso->fragment_fn);
        if (new_trace) trace_cb(enc->cmd_buf, tag);
        if (want_pass_desc) {
            std::lock_guard lock(g_trace_mtx);
            CypMTLRenderCommandEncoder* trace_key = (enc->parallel_child && enc->parallel_root) ? enc->parallel_root : enc;
            std::string& pt = g_pass_trace[trace_key];
            if (pt.size() < 1500 && pt.find(tag) == std::string::npos) pt += (pt.empty() ? "" : " ") + tag;
            trace_key->pass_traced.store(true, std::memory_order_release);
        }
    }
    enc_bind_pso_pipeline(enc, pso);
}
void enc_set_viewport(CypMTLRenderCommandEncoder* enc, objc::SEL, MTLViewport vp) {
    if (!enc || !enc->rec || enc->rec->cmd == VK_NULL_HANDLE) return;
    CypMTLRenderCommandEncoder* root = (enc->parallel_child && enc->parallel_root) ? enc->parallel_root : enc;
    if (root->is_velocity_pass && vp.width >= 64.0 && vp.height >= 64.0) {
        fg_snap_note_velocity_viewport(static_cast<uint32_t>(std::lround(vp.width)),
                                       static_cast<uint32_t>(std::lround(vp.height)));
    }
    float h = static_cast<float>(vp.height);
    VkViewport v{
        static_cast<float>(vp.originX),
        h > 0.0f ? static_cast<float>(vp.originY + vp.height) : static_cast<float>(vp.originY),
        static_cast<float>(vp.width),
        h > 0.0f ? -h : h,
        static_cast<float>(vp.znear),
        static_cast<float>(vp.zfar)};
    // cur_vp is always either recorded (this encoder owns rec), pending (vp_pending: the next draw records it) or
    // recorded by apply_raster_state_locked when the encoder takes ownership back, so an unchanged viewport needs
    // neither the lock nor a command.
    if (std::memcmp(&enc->cur_vp, &v, sizeof(v)) == 0) return;
    enc->cur_vp = v;
    if (!legacy_record_paths()) {  // R5: recorded by the next draw (apply_raster_state_locked)
        enc->vp_pending = true;
        return;
    }
    RecGuard rg(enc->rec);
    if (enc->rec->raster_owner == enc) {
        vkCmdSetViewport(enc->rec->cmd, 0, 1, &v);
        hot_add(kHotDynCalls);
        enc->vp_pending = false;
    }
}
void enc_set_scissor(CypMTLRenderCommandEncoder* enc, objc::SEL, MTLScissorRect sr) {
    if (!enc || !enc->rec || enc->rec->cmd == VK_NULL_HANDLE) return;
    VkRect2D r{{static_cast<int32_t>(sr.x), static_cast<int32_t>(sr.y)},
               {static_cast<uint32_t>(sr.width), static_cast<uint32_t>(sr.height)}};
    if (std::memcmp(&enc->cur_sc, &r, sizeof(r)) == 0) return;  // see enc_set_viewport
    enc->cur_sc = r;
    if (!legacy_record_paths()) {  // R5: recorded by the next draw (apply_raster_state_locked)
        enc->sc_pending = true;
        return;
    }
    RecGuard rg(enc->rec);
    if (enc->rec->raster_owner == enc) {
        vkCmdSetScissor(enc->rec->cmd, 0, 1, &r);
        hot_add(kHotDynCalls);
        enc->sc_pending = false;
    }
}
// Records a vertex-stage buffer both as a device address (argument buffers / vertex pulling) and as
// VkBuffer + offset (fixed-function vertex input of PSOs with an MTLVertexDescriptor).
void enc_set_vertex_buffer(CypMTLRenderCommandEncoder* enc, CypMTLBuffer* buf, uint64_t off, uint64_t idx) {
    if (!enc || idx >= 32) return;
    uint64_t base = buf ? buf->vk_buf.device_address : 0;
    uint64_t bda = base ? (base + off) : 0;
    if (enc->vs_args.buffers[idx] != bda) {
        enc->vs_args.buffers[idx] = bda;
        if (stage_args_slot_in_table(idx)) enc->vs_args_dirty = true;
    }
    enc->vs_buf_base[idx] = base;
    ubo_slot_set_buffer(enc->vs_ubo, idx, buf);
    enc->vb_buf[idx] = buf ? buf->vk_buf.buffer : VK_NULL_HANDLE;
    enc->vb_base_off[idx] = 0;
    enc->vb_end[idx] = buf ? buf->vk_buf.size : 0;
    enc->vb_off[idx] = off;
    enc->vb_stride[idx] = 0;
}
// attributeStride of the *:attributeStride: setters; MTLAttributeStrideStatic (UINT64_MAX) = the PSO's stride.
void enc_set_vertex_stride(CypMTLRenderCommandEncoder* enc, uint64_t stride, uint64_t idx) {
    if (!enc || idx >= 32) return;
    enc->vb_stride[idx] = (stride == UINT64_MAX) ? 0 : stride;
}

// Applies the encoder's pipeline, viewport and scissor (R5: left pending by the setters) and its depth/stencil/cull/
// winding/bias/blend-color state as dynamic state (caller holds the recording lock of enc->rec). Every game pipeline
// declares the same dynamic set (metal_runtime_pso_library.inl), so the state survives pipeline switches and is only
// looked at when a setter changed it (each encoder starts dirty). Since 2026-11-30 (R4, docs/runtime-audit.md) only
// the values that differ from what this encoder last sent (dyn_sent) go to the driver, and only while that is known
// (dyn_valid). Everything is sent again when it is not known:
// - a new encoder (dyn_valid starts false; cb_render_encoder_impl makes it the raster owner after its pass begin);
// - rec->raster_owner is not this encoder: another encoder or an internal pass recorded into rec->cmd since. Every
//   event that disturbs a target's dynamic state clears the owner: vkBeginCommandBuffer (queue_command_buffer), a
//   split into a fresh VkCommandBuffer (split_cmd_buf_after_heavy_compute_locked), a parallel sub-encoder's secondary
//   start and the vkCmdExecuteCommands that runs the secondaries, a parallel root's pass begin, and the internal passes
//   that bind graphics pipelines or dynamic state (drawable composite, frame generation, MetalFX upscaling and its
//   copy). Dispatches, ray tracing and probe copies bind no graphics state;
// - legacy_record_paths: all of it on any change, as up to 0.1.224.
// A sub-encoder's secondary command buffer starts with no state at all (raster_owner == nullptr): its first draw sends
// everything.
void apply_raster_state_locked(CypMTLRenderCommandEncoder* enc) CYP_REQUIRES_SHARED(g_vk_cmd_mtx) {
    EncoderRasterState& r = enc->raster;
    VkCommandBuffer cmd = enc->rec->cmd;
    const bool owner_changed = (enc->rec->raster_owner != enc);
    uint32_t calls = 0;  // dynamic-state commands (kHotDynCalls)
    if (owner_changed) {
        // Another encoder (or an internal pass) recorded into rec->cmd since: its buffer bindings, pipeline and dynamic
        // state replaced ours.
        enc->vb_cache_valid = false;
        enc->ib_cache_valid = false;
        enc->dyn_valid = false;
        if (enc->bound_pipeline != VK_NULL_HANDLE) {
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, enc->bound_pipeline);
            hot_add(kHotPipeBinds);
        }
        vkCmdSetViewport(cmd, 0, 1, &enc->cur_vp);
        vkCmdSetScissor(cmd, 0, 1, &enc->cur_sc);
        calls += 2;
        enc->pipe_pending = enc->vp_pending = enc->sc_pending = false;
    } else {
        // R5: what the setters left for this draw. Flushed in either mode, so a mode switch leaves nothing behind.
        if (enc->pipe_pending) {
            if (enc->bound_pipeline != VK_NULL_HANDLE) {
                vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, enc->bound_pipeline);
                hot_add(kHotPipeBinds);
            }
            enc->pipe_pending = false;
        }
        if (enc->vp_pending) {
            vkCmdSetViewport(cmd, 0, 1, &enc->cur_vp);
            ++calls;
            enc->vp_pending = false;
        }
        if (enc->sc_pending) {
            vkCmdSetScissor(cmd, 0, 1, &enc->cur_sc);
            ++calls;
            enc->sc_pending = false;
        }
    }
    enc->rec->raster_owner = enc;
    if (!g_dyn_ds.ok || (!r.dirty && !owner_changed && enc->dyn_valid)) {
        if (calls) hot_add(kHotDynCalls, calls);
        return;
    }
    r.dirty = false;
    const RtSignature& sig = enc->active_sig;
    const bool has_d = vk_format_has_depth(sig.ds);
    const bool has_s = vk_format_has_stencil(sig.ds);
    const DepthStencilValues& ds = r.ds;
    // The values to be in rec->cmd. Metal always runs the depth test (Always + no write == off); Vulkan only writes
    // depth with the test on. MTLCullMode None/Front/Back; MTLWinding Clockwise/CounterClockwise: facing is evaluated
    // in window coordinates on both APIs and the flipped viewport keeps Metal's window positions, so they map 1:1.
    DynRasterValues v{};
    v.depth_test = (has_d && (ds.depth_cmp != 7 || ds.depth_write)) ? 1 : 0;
    v.depth_write = (has_d && ds.depth_write) ? 1 : 0;
    v.depth_cmp = static_cast<uint8_t>(ds.depth_cmp & 7);
    v.stencil_test = (has_s && (ds.front.active() || ds.back.active())) ? 1 : 0;
    const StencilFace* faces[2] = {&ds.front, &ds.back};
    const uint32_t refs[2] = {r.stencil_ref_front, r.stencil_ref_back};
    for (uint32_t f = 0; f < 2; ++f) {
        v.st_op[f][0] = faces[f]->fail;
        v.st_op[f][1] = faces[f]->pass;
        v.st_op[f][2] = faces[f]->depth_fail;
        v.st_op[f][3] = faces[f]->cmp;
        v.st_cmp_mask[f] = faces[f]->read_mask;
        v.st_write_mask[f] = faces[f]->write_mask;
        v.st_ref[f] = refs[f];
    }
    v.cull = static_cast<uint8_t>(r.cull == 1 ? VK_CULL_MODE_FRONT_BIT : (r.cull == 2 ? VK_CULL_MODE_BACK_BIT : VK_CULL_MODE_NONE));
    v.front_face = static_cast<uint8_t>(r.winding == 1 ? VK_FRONT_FACE_COUNTER_CLOCKWISE : VK_FRONT_FACE_CLOCKWISE);
    v.bias_enable = (has_d && (r.bias != 0.0f || r.bias_slope != 0.0f)) ? 1 : 0;
    v.bias[0] = r.bias;
    v.bias[1] = g_vk->depth_bias_clamp_enabled() ? r.bias_clamp : 0.0f;
    v.bias[2] = r.bias_slope;
    std::memcpy(v.blend, r.blend_color, sizeof(v.blend));
    v.clamp = (r.depth_clip_mode == 1 && g_depth_clamp_allowed.load(std::memory_order_relaxed)) ? 1 : 0;

    const bool all = !enc->dyn_valid || legacy_record_paths();
    const DynRasterValues& o = enc->dyn_sent;
    if (all || v.depth_test != o.depth_test) {
        g_dyn_ds.depth_test(cmd, v.depth_test ? VK_TRUE : VK_FALSE);
        ++calls;
    }
    if (all || v.depth_write != o.depth_write) {
        g_dyn_ds.depth_write(cmd, v.depth_write ? VK_TRUE : VK_FALSE);
        ++calls;
    }
    if (all || v.depth_cmp != o.depth_cmp) {
        g_dyn_ds.depth_cmp(cmd, static_cast<VkCompareOp>(v.depth_cmp));
        ++calls;
    }
    if (all) {  // constant
        g_dyn_ds.depth_bounds(cmd, VK_FALSE);
        ++calls;
    }
    if (all || v.stencil_test != o.stencil_test) {
        g_dyn_ds.stencil_test(cmd, v.stencil_test ? VK_TRUE : VK_FALSE);
        ++calls;
    }
    for (uint32_t f = 0; f < 2; ++f) {
        const VkStencilFaceFlags ff = f == 0 ? VK_STENCIL_FACE_FRONT_BIT : VK_STENCIL_FACE_BACK_BIT;
        if (all || std::memcmp(v.st_op[f], o.st_op[f], sizeof(v.st_op[f])) != 0) {
            g_dyn_ds.stencil_op(cmd, ff, static_cast<VkStencilOp>(v.st_op[f][0]), static_cast<VkStencilOp>(v.st_op[f][1]),
                                static_cast<VkStencilOp>(v.st_op[f][2]), static_cast<VkCompareOp>(v.st_op[f][3]));
            ++calls;
        }
    }
    // Compare mask, write mask and reference: a value that has to go out for both faces and is the same on both is
    // one call for VK_STENCIL_FACE_FRONT_AND_BACK. The legacy paths keep one call per face.
    const bool both_faces = !legacy_record_paths();
    auto send_faces = [&](void (VKAPI_PTR* set)(VkCommandBuffer, VkStencilFaceFlags, uint32_t), const uint32_t* nv,
                          const uint32_t* ov) {
        const bool front = all || nv[0] != ov[0], back = all || nv[1] != ov[1];
        if (front && back && nv[0] == nv[1] && both_faces) {
            set(cmd, VK_STENCIL_FACE_FRONT_AND_BACK, nv[0]);
            ++calls;
            return;
        }
        if (front) {
            set(cmd, VK_STENCIL_FACE_FRONT_BIT, nv[0]);
            ++calls;
        }
        if (back) {
            set(cmd, VK_STENCIL_FACE_BACK_BIT, nv[1]);
            ++calls;
        }
    };
    send_faces(vkCmdSetStencilCompareMask, v.st_cmp_mask, o.st_cmp_mask);
    send_faces(vkCmdSetStencilWriteMask, v.st_write_mask, o.st_write_mask);
    send_faces(vkCmdSetStencilReference, v.st_ref, o.st_ref);
    if (all || v.cull != o.cull) {
        g_dyn_ds.cull(cmd, static_cast<VkCullModeFlags>(v.cull));
        ++calls;
    }
    if (all || v.front_face != o.front_face) {
        g_dyn_ds.front_face(cmd, static_cast<VkFrontFace>(v.front_face));
        ++calls;
    }
    if (all || v.bias_enable != o.bias_enable) {
        g_dyn_ds.depth_bias_enable(cmd, v.bias_enable ? VK_TRUE : VK_FALSE);
        ++calls;
    }
    if (all || std::memcmp(v.bias, o.bias, sizeof(v.bias)) != 0) {
        vkCmdSetDepthBias(cmd, v.bias[0], v.bias[1], v.bias[2]);
        ++calls;
    }
    if (all || std::memcmp(v.blend, o.blend, sizeof(v.blend)) != 0) {
        vkCmdSetBlendConstants(cmd, v.blend);
        ++calls;
    }
    if (r.depth_clip_mode == 1) hot_add(kHotDepthClampStates);
    if (g_dyn_ds.depth_clamp_enable && (all || v.clamp != o.clamp)) {
        g_dyn_ds.depth_clamp_enable(cmd, v.clamp ? VK_TRUE : VK_FALSE);
        ++calls;
    }
    enc->dyn_sent = v;
    enc->dyn_valid = true;
    if (calls) hot_add(kHotDynCalls, calls);
}

// Binds the vertex buffers the active PSO's vertex input reads (caller holds g_vk_cmd_mtx). Bindings without a
// buffer get the zero-filled null buffer, so a missing setVertexBuffer: reads zeros instead of faulting.
void bind_vertex_buffers_locked(CypMTLRenderCommandEncoder* enc) CYP_REQUIRES_SHARED(g_vk_cmd_mtx) {
    const VertexInputState* vi = enc->active_pso ? enc->active_pso->vertex_input : nullptr;
    if (!vi || vi->bindings.empty()) return;
    // With VK_DYNAMIC_STATE_VERTEX_INPUT_BINDING_STRIDE every binding's stride comes from the bind call.
    const bool dyn = vi->dyn_stride_mask != 0 && g_pfn_bind_vb2;
    // Binding a pipeline whose stride is static disturbs the dynamic stride state, so with dynamic strides the
    // cached bindings only hold while no other pipeline was bound in between.
    if (!enc->vb_cache_valid || (dyn && enc->vb_pipe_rebound)) {
        for (uint32_t i = 0; i < 32; ++i) enc->vb_last_buf[i] = VK_NULL_HANDLE;
        enc->vb_cache_valid = true;
    }
    enc->vb_pipe_rebound = false;
    constexpr VkDeviceSize kVbStrideStatic = ~VkDeviceSize{0};
    // Bindings (< 32) whose buffer, offset or stride differs from what this encoder last bound. They go to the
    // driver in runs of consecutive indices after the loop instead of one call each: Turnip rewrites the base and
    // size registers of every binding up to the highest bound one on each call (tu_CmdBindVertexBuffers2), so a
    // mesh with four streams wrote that block four times per draw.
    uint32_t changed = 0;
    for (const auto& b : vi->bindings) {
        VkBuffer vb = VK_NULL_HANDLE;
        VkDeviceSize vo = 0;
        if (b.binding < 32 && b.binding != kZeroVertexBinding) {
            vb = enc->vb_buf[b.binding];
            vo = enc->vb_off[b.binding];
            // Turnip computes the fetch size as buffer size - offset: an offset past the end wraps it to ~2^64 and
            // the vertex fetch walks off into unmapped memory (GPU page fault -> DEVICE_LOST). Bind zeros instead.
            if (vb != VK_NULL_HANDLE && enc->vb_end[b.binding] != 0 && vo >= enc->vb_end[b.binding]) {
                g_oob_vb.fetch_add(1, std::memory_order_relaxed);
                vb = VK_NULL_HANDLE;
            }
        }
        if (vb == VK_NULL_HANDLE) {
            if (b.binding != kZeroVertexBinding) {
                static std::atomic<uint32_t> s_warn{0};
                if (s_warn.fetch_add(1, std::memory_order_relaxed) < 8) {
                    CYP_LOGW(kTag, "Draw with vertex descriptor: no vertex buffer at index %u (vs=%s), binding zeros",
                             b.binding, fn_name_or(enc->active_pso->vertex_fn, "?"));
                }
            }
            vb = g_null_buf.buffer;
            vo = 0;
        }
        if (vb == VK_NULL_HANDLE) continue;
        const bool cacheable = b.binding < 32;
        if (!dyn) {
            if (cacheable && enc->vb_last_buf[b.binding] == vb && enc->vb_last_off[b.binding] == vo &&
                enc->vb_last_stride[b.binding] == kVbStrideStatic) {
                continue;
            }
            if (cacheable) {
                enc->vb_last_buf[b.binding] = vb;
                enc->vb_last_off[b.binding] = vo;
                enc->vb_last_stride[b.binding] = kVbStrideStatic;
                changed |= 1u << b.binding;
            } else {
                vkCmdBindVertexBuffers(enc->rec->cmd, b.binding, 1, &vb, &vo);
            }
            continue;
        }
        VkDeviceSize stride = b.stride;
        if (b.binding < 32 && (vi->dyn_stride_mask & (1u << b.binding))) {
            stride = (vb == g_null_buf.buffer) ? 0 : enc->vb_stride[b.binding];
            if (stride == 0 && vb != g_null_buf.buffer) {
                static std::atomic<uint32_t> s_warn{0};
                if (s_warn.fetch_add(1, std::memory_order_relaxed) < 8) {
                    CYP_LOGW(kTag, "Draw with dynamic vertex stride: buffer %u bound without attributeStride (vs=%s), "
                             "stride 0", b.binding, fn_name_or(enc->active_pso->vertex_fn, "?"));
                }
            }
        }
        if (cacheable && enc->vb_last_buf[b.binding] == vb && enc->vb_last_off[b.binding] == vo &&
            enc->vb_last_stride[b.binding] == stride) {
            continue;
        }
        if (cacheable) {
            enc->vb_last_buf[b.binding] = vb;
            enc->vb_last_off[b.binding] = vo;
            enc->vb_last_stride[b.binding] = stride;
            changed |= 1u << b.binding;
        } else {
            g_pfn_bind_vb2(enc->rec->cmd, b.binding, 1, &vb, &vo, nullptr, &stride);
        }
    }
    // One call per run of consecutive changed bindings, straight from the cache arrays just updated.
    if (changed) {
        ThreadStatSlot* ts = thread_stat();
        ts->add(ts->hot[kHotVbBindings], static_cast<uint64_t>(__builtin_popcount(changed)));
        // Calls: one per run of consecutive set bits (a run starts at every set bit whose lower neighbour is clear).
        ts->add(ts->hot[kHotVbCalls], static_cast<uint64_t>(__builtin_popcount(changed & ~(changed << 1))));
    }
    while (changed) {
        const uint32_t first = static_cast<uint32_t>(__builtin_ctz(changed));
        const uint32_t rest = ~(changed >> first);  // 0 only when all 32 bindings changed
        const uint32_t n = rest ? static_cast<uint32_t>(__builtin_ctz(rest)) : 32u;
        if (dyn) {
            g_pfn_bind_vb2(enc->rec->cmd, first, n, &enc->vb_last_buf[first], &enc->vb_last_off[first], nullptr,
                           &enc->vb_last_stride[first]);
        } else {
            vkCmdBindVertexBuffers(enc->rec->cmd, first, n, &enc->vb_last_buf[first], &enc->vb_last_off[first]);
        }
        changed &= ~((n >= 32 ? ~0u : ((1u << n) - 1u)) << first);
    }
}

// Binds the index buffer unless this encoder already bound the same one (caller holds g_vk_cmd_mtx; call after
// apply_raster_state_locked, which drops the cache when another encoder recorded into rec->cmd).
void bind_index_buffer_locked(CypMTLRenderCommandEncoder* enc, VkBuffer buf, VkDeviceSize off, VkIndexType type)
    CYP_REQUIRES_SHARED(g_vk_cmd_mtx) {
    if (enc->ib_cache_valid && enc->ib_last_buf == buf && enc->ib_last_off == off && enc->ib_last_type == type) return;
    vkCmdBindIndexBuffer(enc->rec->cmd, buf, off, type);
    enc->ib_cache_valid = true;
    enc->ib_last_buf = buf;
    enc->ib_last_off = off;
    enc->ib_last_type = type;
}

// CYP_RESOLVE_PTRS: the pointers fn's preamble would chase from its [[buffer(n)]] roots, read through the host
// mappings now (the argument buffers are written before the draw is encoded). A hop the guard would send to the null
// buffer gives 0, as on the GPU; a hop the CPU cannot read (no mapping) also gives 0 and is counted as a miss.
std::atomic<uint64_t> g_resolve_draws{0}, g_resolve_ptrs{0}, g_resolve_misses{0};
void resolve_stage_pointers(CypMTLRenderCommandEncoder* enc, const CypMTLFunction* f, const uint64_t* roots,
                            uint64_t* inline_out, uint32_t n_inline, uint64_t& table_bda) {
    if (f == nullptr || f->resolve.empty()) return;
    const uint64_t hi_limit = wild_addr_limit_hi();
    auto guard_ok = [&](uint64_t p) {
        const uint64_t hi = p >> 32;
        return hi < hi_limit && (hi != 0 || (p & 0xFFFFFFFFu) >= 524288u);
    };
    uint64_t vals[kResolvedMax];
    const size_t n = std::min<size_t>(f->resolve.size(), kResolvedMax);
    uint32_t misses = 0;
    for (size_t k = 0; k < n; ++k) {
        const ResolveChain& c = f->resolve[k];
        uint64_t p = roots[c.slot];
        for (uint32_t d = 0; d < c.depth; ++d) {
            if (!guard_ok(p)) {
                p = 0;
                break;
            }
            if (!read_gpu_qword_fast(p + c.off[d], p)) {
                p = 0;
                ++misses;
                break;
            }
        }
        vals[k] = p;
    }
    std::memcpy(inline_out, vals, std::min<size_t>(n, n_inline) * 8);
    if (n > n_inline) {
        const uint64_t bda = alloc_args_ring(enc->rec, enc->cmd_buf, vals + n_inline, (n - n_inline) * 8);
        if (bda) table_bda = bda;
    }
    const uint64_t draws = g_resolve_draws.fetch_add(1, std::memory_order_relaxed);
    g_resolve_ptrs.fetch_add(n, std::memory_order_relaxed);
    if (misses) g_resolve_misses.fetch_add(misses, std::memory_order_relaxed);
    if ((draws & 0x3FFFFu) == 0) {
        CYP_LOGI("CYP_MTL", "resolve_ptrs: %llu stage draws, %llu pointers, %llu unreadable hops",
                 static_cast<unsigned long long>(draws + 1),
                 static_cast<unsigned long long>(g_resolve_ptrs.load(std::memory_order_relaxed)),
                 static_cast<unsigned long long>(g_resolve_misses.load(std::memory_order_relaxed)));
    }
}

void resolve_draw_push_constants(CypMTLRenderCommandEncoder* enc, PushConstantsData& pc) {
    if (enc->vs_args_dirty || enc->vs_args_bda == 0) {
        enc->vs_args_bda = alloc_stage_args(enc->rec, enc->cmd_buf, &enc->vs_args);
        enc->vs_args_dirty = false;
    }
    if (enc->fs_args_dirty || enc->fs_args_bda == 0) {
        enc->fs_args_bda = alloc_stage_args(enc->rec, enc->cmd_buf, &enc->fs_args);
        enc->fs_args_dirty = false;
    }
    pc.vs_args_bda = enc->vs_args_bda;
    pc.fs_args_bda = enc->fs_args_bda;
    std::memcpy(pc.bufs_a, enc->vs_args.buffers, sizeof(pc.bufs_a));
    std::memcpy(pc.bufs_b, enc->fs_args.buffers, sizeof(pc.bufs_b));
    if (enc->active_pso) {
        resolve_stage_pointers(enc, enc->active_pso->vertex_fn, pc.bufs_a, pc.resolved_a, kPcResolvedInlineA,
                               pc.resolved_bda_a);
        resolve_stage_pointers(enc, enc->active_pso->fragment_fn, pc.bufs_b, pc.resolved_b, kPcResolvedInlineB,
                               pc.resolved_bda_b);
    }
}

// CYP_BD_PRED (experiment P13): vs:d8628bfe459d (braindance particles, ~4.7M vertices / 3.2 ms on AS-12) sends every
// vertex to NaN unless float@(*(*(buffer(2)+24)+0)+20) > 0. That chain is read here through the host mappings
// (CPU-written argument data, as CYP_RESOLVE_PTRS assumes). count: tally how many draws are dead; on: also skip them.
// A chain the CPU cannot read never skips.
std::atomic<uint64_t> g_bdp_draws{0}, g_bdp_dead{0}, g_bdp_miss{0}, g_bdp_verts{0}, g_bdp_dead_verts{0};
int bd_pred_mode() {
    static const int m = [] {
        const char* e = ::getenv("CYP_BD_PRED");
        if (!e || !*e) return 0;
        return std::strcmp(e, "on") == 0 ? 2 : 1;
    }();
    return m;
}
bool bd_pred_skip(CypMTLRenderCommandEncoder* enc, const PushConstantsData& pc, uint64_t verts) {
    const int mode = bd_pred_mode();
    if (mode == 0) return false;
    const CypMTLFunction* vf = enc->active_pso ? enc->active_pso->vertex_fn : nullptr;
    if (!vf || std::strncmp(vf->trace_tag, "vs:d8628bfe459d", 15) != 0) return false;
    uint64_t p = pc.bufs_a[2], q = 0;
    bool ok = p != 0 && read_gpu_qword_fast(p + 24, p) && p != 0 && read_gpu_qword_fast(p, p) && p != 0 &&
              read_gpu_qword_fast(p + 16, q);
    float v = 0.0f;
    if (ok) {
        const uint32_t hi = static_cast<uint32_t>(q >> 32);
        std::memcpy(&v, &hi, 4);
    }
    const bool dead = ok && !(v > 0.0f);  // NaN too: `> 0` is false on the GPU as well
    const uint64_t n = g_bdp_draws.fetch_add(1, std::memory_order_relaxed) + 1;
    g_bdp_verts.fetch_add(verts, std::memory_order_relaxed);
    if (!ok) g_bdp_miss.fetch_add(1, std::memory_order_relaxed);
    if (dead) {
        g_bdp_dead.fetch_add(1, std::memory_order_relaxed);
        g_bdp_dead_verts.fetch_add(verts, std::memory_order_relaxed);
    }
    if (n <= 8 || (n & 0x3FFu) == 0) {
        CYP_LOGI("CYP_MTL", "bd_pred(%s): %llu draws (%llu verts), dead %llu (%llu verts), unreadable %llu; last v=%g ok=%d",
                 mode == 2 ? "on" : "count", static_cast<unsigned long long>(n),
                 static_cast<unsigned long long>(g_bdp_verts.load(std::memory_order_relaxed)),
                 static_cast<unsigned long long>(g_bdp_dead.load(std::memory_order_relaxed)),
                 static_cast<unsigned long long>(g_bdp_dead_verts.load(std::memory_order_relaxed)),
                 static_cast<unsigned long long>(g_bdp_miss.load(std::memory_order_relaxed)), v, ok ? 1 : 0);
    }
    return mode == 2 && dead;
}

// CYP_DEAD_WORK (marker cyport_dead_work): draws that cannot produce a fragment on Metal. A zero vertex / index /
// instance count draws nothing there, but the instanced paths draw max(1, instances); a zero-area scissor clips
// everything. count: tally them (per kind); on: skip them before any state is recorded.
std::atomic<uint64_t> g_dw_draws{0}, g_dw_zero{0}, g_dw_inst0{0}, g_dw_scissor{0};
int dead_work_mode() {
    static const int m = [] {
        const char* e = ::getenv("CYP_DEAD_WORK");
        if (!e || !*e) return 0;
        return std::strcmp(e, "on") == 0 ? 2 : 1;
    }();
    return m;
}
bool dead_work_skip(CypMTLRenderCommandEncoder* enc, uint64_t count, uint64_t inst_count) {
    const int mode = dead_work_mode();
    if (mode == 0) return false;
    const bool zero = count == 0, inst0 = inst_count == 0;
    const bool sc = enc->cur_sc.extent.width == 0 || enc->cur_sc.extent.height == 0;
    const uint64_t n = g_dw_draws.fetch_add(1, std::memory_order_relaxed) + 1;
    if (zero) g_dw_zero.fetch_add(1, std::memory_order_relaxed);
    else if (inst0) g_dw_inst0.fetch_add(1, std::memory_order_relaxed);
    else if (sc) g_dw_scissor.fetch_add(1, std::memory_order_relaxed);
    if ((n & 0xFFFFu) == 0) {
        CYP_LOGI("CYP_MTL", "dead_work(%s): %llu draws, zero count %llu, zero instances %llu, empty scissor %llu",
                 mode == 2 ? "on" : "count", static_cast<unsigned long long>(n),
                 static_cast<unsigned long long>(g_dw_zero.load(std::memory_order_relaxed)),
                 static_cast<unsigned long long>(g_dw_inst0.load(std::memory_order_relaxed)),
                 static_cast<unsigned long long>(g_dw_scissor.load(std::memory_order_relaxed)));
    }
    return mode == 2 && (zero || inst0 || sc);
}

// EXP kExpQcomUboCbuffers (metal_shaders.hpp kUboSet): pushes the uniform buffers a pipeline's shaders read. `mask`
// bit b = binding b; bindings 0-7 are slots 0-7 of `lo` (vertex or compute stage, addresses `lo_bda`), 8-15 those of
// `hi` (fragment stage). Each is bound at its address rounded down to kUboAlign, as the shaders expect. A slot whose
// buffer is unknown or not bound gets the null buffer (reads zero, like a nil pointer through the address guard).
// `cache` (render encoders): skip the push when it would write what this encoder last pushed into `cmd`; the caller
// clears cache->valid when it is not known what set kUboSet holds.
void push_ubo_descriptors_locked(VkCommandBuffer cmd, VkPipelineBindPoint bp, uint32_t mask, const UboSlot* lo,
                                 const uint64_t* lo_bda, const UboSlot* hi, const uint64_t* hi_bda,
                                 UboPushCache* cache = nullptr) {
    if (mask == 0 || cmd == VK_NULL_HANDLE || !g_vk->push_descriptor_set()) return;
    VkDescriptorBufferInfo infos[2 * kPcInlineBufs];
    VkWriteDescriptorSet writes[2 * kPcInlineBufs];
    uint32_t n = 0;
    for (uint32_t m = mask; m != 0; m &= m - 1) {
        const uint32_t b = static_cast<uint32_t>(__builtin_ctz(m));
        if (b >= 2 * kPcInlineBufs) break;
        const bool frag = b >= kPcInlineBufs;
        const uint32_t s = frag ? b - kPcInlineBufs : b;
        const UboSlot& u = frag ? hi[s] : lo[s];
        const uint64_t bda = frag ? hi_bda[s] : lo_bda[s];
        const uint64_t aligned = bda & ~static_cast<uint64_t>(kUboAlign - 1);
        VkDescriptorBufferInfo& di = infos[n];
        if (bda != 0 && u.buf != VK_NULL_HANDLE && aligned >= u.start && bda < u.start + u.size) {
            di.buffer = u.buf;
            di.offset = aligned - u.start;
            di.range = std::min<VkDeviceSize>(kUboWords * 4ull, u.size - di.offset);
        } else {
            if (bda != 0) {
                g_stat_ubo_unknown.fetch_add(1, std::memory_order_relaxed);
                if (g_ubo_unknown_warn.fetch_add(1, std::memory_order_relaxed) < 16) {
                    CYP_LOGW(kTag, "Constant buffers as UBOs: %s slot %u at 0x%llx has %s; the null buffer is bound "
                             "(the shader reads zeros)", frag ? "fragment" : "vertex/compute", s,
                             static_cast<unsigned long long>(bda),
                             u.buf == VK_NULL_HANDLE ? "no known VkBuffer"
                                                     : (aligned < u.start ? "a start that is not 256-byte aligned"
                                                                          : "an address outside its VkBuffer"));
                }
            }
            di.buffer = g_null_buf.buffer;
            di.offset = 0;
            di.range = std::min<VkDeviceSize>(kUboWords * 4ull, g_null_buf.size);
        }
        VkWriteDescriptorSet& w = writes[n];
        w = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        w.dstBinding = b;
        w.descriptorCount = 1;
        w.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
        w.pBufferInfo = &di;
        ++n;
    }
    if (n == 0) return;
    ThreadStatSlot* ts = thread_stat();
    if (cache) {
        bool same = cache->valid && cache->cmd == cmd && cache->mask == mask;
        for (uint32_t i = 0; same && i < n; ++i) {
            const uint32_t b = writes[i].dstBinding;
            same = cache->buf[b] == infos[i].buffer && cache->off[b] == infos[i].offset &&
                   cache->range[b] == infos[i].range;
        }
        if (same) {
            ts->add(ts->hot[kHotUboSkipped], 1);
            return;
        }
        cache->valid = true;
        cache->cmd = cmd;
        cache->mask = mask;
        for (uint32_t i = 0; i < n; ++i) {
            const uint32_t b = writes[i].dstBinding;
            cache->buf[b] = infos[i].buffer;
            cache->off[b] = infos[i].offset;
            cache->range[b] = infos[i].range;
        }
    }
    g_vk->push_descriptor_set()(cmd, bp, g_shared_pipeline_layout, kUboSet, n, writes);
    // Per-thread counters (several recording threads push per draw; one shared atomic kept its line moving).
    ts->add(ts->hot[kHotUboPushes], 1);
    ts->add(ts->hot[kHotUboBindings], n);
}

void bind_graphics_push_and_desc_locked(CypMTLCommandBuffer* cb, const PushConstantsData& pc,
                                        const CypMTLRenderCommandEncoder* enc = nullptr)
    CYP_REQUIRES_SHARED(g_vk_cmd_mtx) {
    vkCmdPushConstants(cb->cmd, g_shared_pipeline_layout, VK_SHADER_STAGE_ALL, 0, sizeof(pc), &pc);
    if (enc && enc->active_pso && ubo_cbuffers()) {
        const CypMTLFunction* vf = enc->active_pso->vertex_fn;
        const CypMTLFunction* ff = enc->active_pso->fragment_fn;
        const uint32_t mask = ((vf ? vf->ubo_mask : 0u) & 0xFFu) | ((ff ? ff->ubo_mask : 0u) & 0xFF00u);
        // Called before apply_raster_state_locked takes the target over: another owner since the last draw (another
        // encoder, an internal pass) may have replaced set kUboSet.
        auto* e = const_cast<CypMTLRenderCommandEncoder*>(enc);
        if (cb->raster_owner != enc || legacy_record_paths()) e->ubo_pushed.valid = false;
        push_ubo_descriptors_locked(cb->cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, mask, enc->vs_ubo, pc.bufs_a,
                                    enc->fs_ubo, pc.bufs_b, &e->ubo_pushed);
    }
    if (!cb->graphics_desc_bound) {
        vkCmdBindDescriptorSets(cb->cmd, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                g_shared_pipeline_layout, 0, 1, &g_bindless_set, 0, nullptr);
        cb->graphics_desc_bound = true;
    }
}
