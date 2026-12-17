    ExtraMetalTypes::cls_blit_enc() = objc::register_class("CypMTLBlitCommandEncoder", nsobj, sizeof(ExtraMetalTypes::BlitEncoder));
    // Buffer blits run on the GPU in command order (earlier builds did them with memcpy/memset at encode
    // time: before the GPU work that produces the source, and racing with in-flight readers of the
    // destination). Caller records into `cmd` under g_vk_cmd_mtx (either mode).
    static auto transfer_barrier_in = +[](VkCommandBuffer cmd) {
        VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        mb.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
        mb.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &mb, 0,
                             nullptr, 0, nullptr);
        count_barrier(kBarXferIn);
    };
    // Image copies / texture-buffer copies only; buffer copies and fills defer it (xfer_begin_locked).
    static auto transfer_barrier_out = +[](VkCommandBuffer cmd) {
        VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        mb.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT | VK_ACCESS_HOST_READ_BIT;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT,
                             VK_PIPELINE_STAGE_ALL_COMMANDS_BIT | VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, nullptr, 0,
                             nullptr);
        count_barrier(kBarComputeFinish);
    };
    // cyport_bufcopy_batch: records the pending regions. Caller holds the recording lock of be->cmd_buf.
    static auto bufcopy_flush_locked = +[](ExtraMetalTypes::BlitEncoder* be) {
        if (!be->pend_n) return;
        vkCmdCopyBuffer(be->cmd_buf->cmd, be->last_src, be->last_dst, be->pend_n, be->pend);
        bufcopy_stats::g_calls.fetch_add(1, std::memory_order_relaxed);
        be->pend_n = 0;
    };
    // Every other blit command starts with this: the pending copies keep their place in the command order.
    static auto bufcopy_flush = +[](ExtraMetalTypes::BlitEncoder* be) {
        if (!be || !be->pend_n || !be->cmd_buf || be->cmd_buf->cmd == VK_NULL_HANDLE) return;
        RecGuard rg(be->cmd_buf);
        bufcopy_flush_locked(be);
    };
    objc::register_method(ExtraMetalTypes::cls_blit_enc(), "copyFromBuffer:sourceOffset:toBuffer:destinationOffset:size:",
        reinterpret_cast<objc::IMP>(+[](ExtraMetalTypes::BlitEncoder* be, objc::SEL, CypMTLBuffer* src, uint64_t soff, CypMTLBuffer* dst, uint64_t doff, uint64_t sz) {
            if (!src || !dst || sz == 0 || soff + sz > src->vk_buf.size || doff + sz > dst->vk_buf.size) {
                static std::atomic<uint32_t> s_warn{0};
                if (sz && s_warn.fetch_add(1, std::memory_order_relaxed) < 5) {
                    CYP_LOGW(kTag, "blit copyFromBuffer: invalid range src=%p+%llu dst=%p+%llu size=%llu (skipped)",
                             static_cast<void*>(src), static_cast<unsigned long long>(soff), static_cast<void*>(dst),
                             static_cast<unsigned long long>(doff), static_cast<unsigned long long>(sz));
                }
                return;
            }
            if (!be || !be->cmd_buf || be->cmd_buf->cmd == VK_NULL_HANDLE || src->vk_buf.buffer == VK_NULL_HANDLE ||
                dst->vk_buf.buffer == VK_NULL_HANDLE) {
                if (src->vk_buf.mapped && dst->vk_buf.mapped) {
                    std::memmove(static_cast<uint8_t*>(dst->vk_buf.mapped) + doff,
                                 static_cast<const uint8_t*>(src->vk_buf.mapped) + soff, sz);
                }
                return;
            }
            uint64_t rb, re, wb, we;
            xfer_range(src->vk_buf, soff, sz, rb, re);
            xfer_range(dst->vk_buf, doff, sz, wb, we);
            // Recording mode: xfer_begin_locked and the copy only touch this command buffer (130-150 buffer copies
            // per frame took the lock exclusively until 0.1.95, each one stopping all recording threads).
            RecGuard rg(be->cmd_buf);
            CypMTLCommandBuffer* cb = be->cmd_buf;
            const bool same_pair = be->last_src == src->vk_buf.buffer && be->last_dst == dst->vk_buf.buffer;
            // Turnip copies in blocks of 16, 4 or 1 bytes, the smallest of a call's regions: one class per call.
            const uint64_t al = sz | (src->vk_buf.device_address + soff) | (dst->vk_buf.device_address + doff);
            const uint8_t cls = !(al & 15) ? 16 : !(al & 3) ? 4 : 1;
            if (be->pend_n) {
                // The barrier xfer_begin_locked is about to record (or a full table) must come after the pending copies.
                constexpr uint8_t kSlots = static_cast<uint8_t>(sizeof(cb->xfer_ranges) / sizeof(cb->xfer_ranges[0]));
                bool hazard = !cb->xfer_pending || cb->xfer_n + 2 > kSlots;
                for (uint8_t i = 0; i < cb->xfer_n && !hazard; ++i) {
                    const auto& r = cb->xfer_ranges[i];
                    if (wb < we && wb < r.end && r.begin < we) hazard = true;
                    if (r.write && rb < re && rb < r.end && r.begin < re) hazard = true;
                }
                if (hazard || !same_pair || cls != be->pend_cls ||
                    be->pend_n >= sizeof(be->pend) / sizeof(be->pend[0]) || !bufcopy_stats::batch_on()) {
                    bufcopy_flush_locked(be);
                }
            }
            xfer_begin_locked(cb, rb, re, wb, we);
            VkBufferCopy bc{soff, doff, sz};
            bufcopy_stats::count_copy(dst->vk_buf.device_address + doff, sz, !same_pair);
            be->last_src = src->vk_buf.buffer;
            be->last_dst = dst->vk_buf.buffer;
            ++be->buf_copies;
            if (bufcopy_stats::batch_on()) {
                be->pend[be->pend_n++] = bc;
                be->pend_cls = cls;
            } else {
                vkCmdCopyBuffer(cb->cmd, src->vk_buf.buffer, dst->vk_buf.buffer, 1, &bc);
                bufcopy_stats::g_calls.fetch_add(1, std::memory_order_relaxed);
            }
        }));
    objc::register_method(ExtraMetalTypes::cls_blit_enc(), "fillBuffer:range:value:",
        reinterpret_cast<objc::IMP>(+[](ExtraMetalTypes::BlitEncoder* be, objc::SEL, CypMTLBuffer* buf, NSRange range, uint8_t val) {
            bufcopy_flush(be);  // cyport_bufcopy_batch: pending buffer copies keep their place
            if (!buf || range.length == 0 || range.location + range.length > buf->vk_buf.size) return;
            if (!be || !be->cmd_buf || be->cmd_buf->cmd == VK_NULL_HANDLE || buf->vk_buf.buffer == VK_NULL_HANDLE) {
                if (buf->vk_buf.mapped) std::memset(static_cast<uint8_t*>(buf->vk_buf.mapped) + range.location, val, range.length);
                return;
            }
            // vkCmdFillBuffer needs 4-byte aligned offset/size: the unaligned head/tail bytes are copied
            // from a pattern buffer holding every byte value 4 times.
            static vk::VkAllocatedBuffer s_pattern{};
            static std::once_flag s_once;
            std::call_once(s_once, [] {
                if (g_vk->create_buffer(1024, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                                        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, s_pattern) &&
                    s_pattern.mapped) {
                    auto* p = static_cast<uint8_t*>(s_pattern.mapped);
                    for (uint32_t i = 0; i < 1024; ++i) p[i] = static_cast<uint8_t>(i / 4);
                }
            });
            const uint64_t begin = range.location, end = range.location + range.length;
            constexpr uint64_t kAlignMask = ~static_cast<uint64_t>(3);
            const uint64_t a_begin = std::min<uint64_t>(end, (begin + 3) & kAlignMask);
            const uint64_t a_end = std::max<uint64_t>(a_begin, end & kAlignMask);
            uint64_t wb, we;
            xfer_range(buf->vk_buf, begin, end - begin, wb, we);
            RecGuard rg(be->cmd_buf);  // recording mode: only this command buffer is touched
            VkCommandBuffer cmd = be->cmd_buf->cmd;
            xfer_begin_locked(be->cmd_buf, 0, 0, wb, we);  // the edge pattern buffer is never written after setup
            if (a_end > a_begin) {
                vkCmdFillBuffer(cmd, buf->vk_buf.buffer, a_begin, a_end - a_begin, 0x01010101u * val);
            }
            VkBufferCopy edges[2];
            uint32_t ne = 0;
            if (a_begin > begin) edges[ne++] = {static_cast<VkDeviceSize>(val) * 4, begin, a_begin - begin};
            if (end > a_end && a_end >= a_begin) edges[ne++] = {static_cast<VkDeviceSize>(val) * 4, a_end, end - a_end};
            if (ne && s_pattern.buffer != VK_NULL_HANDLE) {
                vkCmdCopyBuffer(cmd, s_pattern.buffer, buf->vk_buf.buffer, ne, edges);
            }
        }));
    // Texture buffers (MTLTextureTypeTextureBuffer) have no VkImage: blits to/from them are linear copies
    // of `elems` elements over the backing buffer memory (Metal: origin.x / size.width in elements).
    static auto tbuf_copy = +[](ExtraMetalTypes::BlitEncoder* be, const char* what, VkBuffer src, uint64_t soff,
                                uint64_t src_limit, VkBuffer dst, uint64_t doff, uint64_t dst_limit, uint64_t bytes) {
        if (!be || !be->cmd_buf || be->cmd_buf->cmd == VK_NULL_HANDLE || src == VK_NULL_HANDLE ||
            dst == VK_NULL_HANDLE || bytes == 0 || soff + bytes > src_limit || doff + bytes > dst_limit) {
            static std::atomic<uint32_t> s_warn{0};
            if (s_warn.fetch_add(1, std::memory_order_relaxed) < 8) {
                CYP_LOGW(kTag, "blit %s (texture buffer): invalid copy src+%llu/%llu dst+%llu/%llu %llu bytes, skipped",
                         what, static_cast<unsigned long long>(soff), static_cast<unsigned long long>(src_limit),
                         static_cast<unsigned long long>(doff), static_cast<unsigned long long>(dst_limit),
                         static_cast<unsigned long long>(bytes));
            }
            return;
        }
        static std::atomic<uint32_t> s_log{0};
        if (s_log.fetch_add(1, std::memory_order_relaxed) < 8) {
            CYP_LOGI(kTag, "blit %s (texture buffer): %llu bytes", what, static_cast<unsigned long long>(bytes));
        }
        // Recording mode (blit_needs_exclusive): only this command buffer is touched.
        RecOrExclusive cmd_lock(be->cmd_buf, blit_needs_exclusive(nullptr), kExBlitTexBuf);
        flush_compute_writes_locked(be->cmd_buf);  // deferred buffer copies: ordered like before
        transfer_barrier_in(be->cmd_buf->cmd);
        VkBufferCopy bc{soff, doff, bytes};
        vkCmdCopyBuffer(be->cmd_buf->cmd, src, dst, 1, &bc);
        transfer_barrier_out(be->cmd_buf->cmd);
    };
    static auto blit_buf_to_tex = +[](
        ExtraMetalTypes::BlitEncoder* be, CypMTLBuffer* src, uint64_t soff, uint64_t sbpr, uint64_t sbpi,
        MTLSize ssize, CypMTLTexture* dst, uint64_t dslice, uint64_t dlevel, MTLOrigin dorig) {
        if (dst && dst->tbuf_vk != VK_NULL_HANDLE && src) {
            const uint64_t bpp = dst->tbuf_bpp ? dst->tbuf_bpp : 1;
            tbuf_copy(be, "copyFromBuffer->TexBuf", src->vk_buf.buffer, soff, src->vk_buf.size, dst->tbuf_vk,
                      dst->tbuf_vk_off + dorig.x * bpp, dst->tbuf_vk_off + dst->tbuf_bytes, ssize.width * bpp);
            return;
        }
        if (!be || !be->cmd_buf || be->cmd_buf->cmd == VK_NULL_HANDLE ||
            !src || src->vk_buf.buffer == VK_NULL_HANDLE ||
            !dst || dst->vk_img.image == VK_NULL_HANDLE ||
            ssize.width == 0 || ssize.height == 0) {
            return;
        }
        // BC texture stored decoded (driver without BC, metal_runtime_bcn.inl): the blocks are decoded into a
        // temporary Private buffer first, which then is the source of the copy below (texels, not blocks).
        if (bcn::Kind bk; bcn::upload_kind(dst, bk)) {
            const uint32_t dn = dst->vk_img.depth > 1 ? static_cast<uint32_t>(std::max<uint64_t>(1, ssize.depth)) : 1u;
            bcn::Job job;
            uint64_t in_bytes = 0;
            const uint64_t out_bytes = bcn::plan(bk, src->vk_buf.device_address + soff, sbpr, sbpi, ssize.width,
                                                 ssize.height, dn, job, in_bytes);
            if (out_bytes == 0) return;  // logged
            if (soff + in_bytes > src->vk_buf.size) {
                bcn::g_stat_skipped.fetch_add(1, std::memory_order_relaxed);
                static std::atomic<uint32_t> s_warn{0};
                if (s_warn.fetch_add(1, std::memory_order_relaxed) < 10) {
                    CYP_LOGW(kTag, "blit copyFromBuffer->Tex (BC decode): %llu bytes at +%llu past the buffer (%llu), "
                             "skipped", static_cast<unsigned long long>(in_bytes),
                             static_cast<unsigned long long>(soff), static_cast<unsigned long long>(src->vk_buf.size));
                }
                return;
            }
            const VkPipeline pipe = bcn::pipeline();
            // Private, not zeroed (the shader writes every byte). zero_from != 0 keeps a host mapping (new_mtl_buffer);
            // on the phones this path is for (Mali) that memory type is device-local as well.
            CypMTLBuffer* dec = pipe != VK_NULL_HANDLE ? new_mtl_buffer(dst->device, out_bytes, 0x20, out_bytes)
                                                       : nullptr;
            if (!dec || dec->vk_buf.buffer == VK_NULL_HANDLE || dec->vk_buf.device_address == 0) {
                if (dec) objc::release_object(dec);
                bcn::g_stat_skipped.fetch_add(1, std::memory_order_relaxed);
                return;  // pipeline failure logged; a failed allocation is logged by new_mtl_buffer
            }
            job.dst_addr = dec->vk_buf.device_address;
            {
                RecOrExclusive cmd_lock(be->cmd_buf, blit_needs_exclusive(dst), kExBlitUpload);
                flush_compute_writes_locked(be->cmd_buf);  // closes an open upload run, flushes deferred work
                bcn::record(be->cmd_buf->cmd, pipe, job);
                adopt_cb_transient(be->cmd_buf, dec, /*returned_to_game=*/false);  // freed once the buffer completed
            }
            bcn::note("blit", bk, job, in_bytes, out_bytes,
                      bcn::g_stat_blits.fetch_add(1, std::memory_order_relaxed) + 1);
            src = dec;
            soff = 0;
            sbpr = job.dst_row;
            sbpi = job.dst_slice;
        }
        uint32_t blk_bytes = 4, blk_dim = 1;
        vk_format_block_info(dst->vk_img.format, blk_bytes, blk_dim);
        uint64_t row_blocks = std::max<uint64_t>(1, (ssize.width + blk_dim - 1) / blk_dim);
        uint64_t packed_bpr = row_blocks * blk_bytes;

        VkBufferImageCopy bic{};
        bic.bufferOffset = soff;
        if (sbpr >= packed_bpr && (sbpr % blk_bytes) == 0) {
            bic.bufferRowLength = static_cast<uint32_t>((sbpr / blk_bytes) * blk_dim);
        }
        const bool is_3d_img = dst->vk_img.depth > 1;
        const uint32_t depth_n = is_3d_img ? static_cast<uint32_t>(std::max<uint64_t>(1, ssize.depth)) : 1u;
        if (depth_n > 1 && sbpr > 0 && sbpi > 0 && (sbpi % sbpr) == 0) {
            bic.bufferImageHeight = static_cast<uint32_t>((sbpi / sbpr) * blk_dim);
        }
        // Level and slice are relative to `dst`, which may be a view (until 0.1.184 they addressed its parent image).
        if (dst->view_base_mip || dst->view_base_layer) {
            g_stat_tex_copy[kTcUploadViews].fetch_add(1, std::memory_order_relaxed);
        }
        bic.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, dst->view_base_mip + static_cast<uint32_t>(dlevel),
                                is_3d_img ? 0u : dst->view_base_layer + static_cast<uint32_t>(dslice), 1};
        bic.imageOffset = {static_cast<int32_t>(dorig.x), static_cast<int32_t>(dorig.y),
                           is_3d_img ? static_cast<int32_t>(dorig.z) : 0};
        bic.imageExtent = {static_cast<uint32_t>(ssize.width), static_cast<uint32_t>(ssize.height), depth_n};

        {
            // Recording mode unless dst is a swapchain image (blit_needs_exclusive).
            RecOrExclusive cmd_lock(be->cmd_buf, blit_needs_exclusive(dst), kExBlitUpload);
            CypMTLCommandBuffer* cb = be->cmd_buf;
            g_stat_uploads.fetch_add(1, std::memory_order_relaxed);
            if (cb->last_upload_image == dst->vk_img.image) {
                g_stat_uploads_same_image.fetch_add(1, std::memory_order_relaxed);
            }
            cb->last_upload_image = dst->vk_img.image;
            // The engine uploads a texture as a series of copies (one per mip level / slice). The series shares one
            // transition into TRANSFER_DST and one back (upload_run_close_locked) as long as its copies write
            // disjoint regions and nothing else is waiting to be flushed (the source may come from a deferred
            // buffer copy or a dispatch).
            const CypMTLCommandBuffer::UploadBox box{
                bic.imageSubresource.mipLevel, bic.imageSubresource.baseArrayLayer,
                bic.imageOffset.x, bic.imageOffset.y, bic.imageOffset.z,
                bic.imageOffset.x + static_cast<int32_t>(bic.imageExtent.width),
                bic.imageOffset.y + static_cast<int32_t>(bic.imageExtent.height),
                bic.imageOffset.z + static_cast<int32_t>(bic.imageExtent.depth)};
            constexpr uint8_t kBoxes = static_cast<uint8_t>(sizeof(cb->upload_boxes) / sizeof(cb->upload_boxes[0]));
            bool joins = cb->upload_image == dst->vk_img.image && !cb->compute_finish_pending && !cb->xfer_pending &&
                         cb->upload_n < kBoxes;
            for (uint8_t i = 0; joins && i < cb->upload_n; ++i) {
                const auto& b = cb->upload_boxes[i];
                if (b.mip == box.mip && b.layer == box.layer && box.x0 < b.x1 && b.x0 < box.x1 && box.y0 < b.y1 &&
                    b.y0 < box.y1 && box.z0 < b.z1 && b.z0 < box.z1) {
                    joins = false;  // writes over an earlier copy of the run: keep them ordered
                }
            }
            if (!joins) {
                flush_compute_writes_locked(cb);  // closes the previous run; flushes deferred dispatches / buffer copies
                cmd_transition_image(cb->cmd, dst->vk_img.image, VK_IMAGE_ASPECT_COLOR_BIT, dst->vk_img.mip_levels,
                                     dst->vk_img.array_layers, layout_now(dst->vk_img),
                                     VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
                g_stat_layout_site[kLaySiteUpload].fetch_add(1, std::memory_order_relaxed);
                cb->upload_image = dst->vk_img.image;
                cb->upload_home = tex_home_layout(dst);
                cb->upload_mips = dst->vk_img.mip_levels;
                cb->upload_layers = dst->vk_img.array_layers;
                cb->upload_n = 0;
                // What the image is in once this command buffer has run (the run is always closed inside it).
                set_layout(dst->vk_img, cb->upload_home);
            }
            cb->upload_boxes[cb->upload_n++] = box;
            vkCmdCopyBufferToImage(cb->cmd, src->vk_buf.buffer, dst->vk_img.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                   1, &bic);
        }
        log_video_sized_upload("blit copyFromBuffer->Tex", dst, ssize.width, ssize.height,
                               src->vk_buf.mapped ? static_cast<const uint8_t*>(src->vk_buf.mapped) + soff : nullptr, sbpr);

        uint64_t uc = g_upload_log_count.fetch_add(1, std::memory_order_relaxed) + 1;
        if (uc <= 5) {
            CYP_LOGI(kTag, "Upload #%llu: blit copyFromBuffer->Tex %llux%llu mip=%llu slice=%llu",
                     static_cast<unsigned long long>(uc),
                     static_cast<unsigned long long>(ssize.width),
                     static_cast<unsigned long long>(ssize.height),
                     static_cast<unsigned long long>(dlevel),
                     static_cast<unsigned long long>(dslice));
        }
    };
    objc::register_method(ExtraMetalTypes::cls_blit_enc(), "copyFromBuffer:sourceOffset:sourceBytesPerRow:sourceBytesPerImage:sourceSize:toTexture:destinationSlice:destinationLevel:destinationOrigin:",
        reinterpret_cast<objc::IMP>(+[](ExtraMetalTypes::BlitEncoder* be, objc::SEL, CypMTLBuffer* s, uint64_t soff, uint64_t sbpr, uint64_t sbpi, MTLSize ssz, CypMTLTexture* dst, uint64_t dsl, uint64_t dlvl, MTLOrigin dorig) {
            bufcopy_flush(be);  // cyport_bufcopy_batch: pending buffer copies keep their place
            if (be) liveness::on_texture_use(be->cmd_buf, dst);
            blit_buf_to_tex(be, s, soff, sbpr, sbpi, ssz, dst, dsl, dlvl, dorig);
        }));
    objc::register_method(ExtraMetalTypes::cls_blit_enc(), "copyFromBuffer:sourceOffset:sourceBytesPerRow:sourceBytesPerImage:sourceSize:toTexture:destinationSlice:destinationLevel:destinationOrigin:options:",
        reinterpret_cast<objc::IMP>(+[](ExtraMetalTypes::BlitEncoder* be, objc::SEL, CypMTLBuffer* s, uint64_t soff, uint64_t sbpr, uint64_t sbpi, MTLSize ssz, CypMTLTexture* dst, uint64_t dsl, uint64_t dlvl, MTLOrigin dorig, uint64_t) {
            bufcopy_flush(be);  // cyport_bufcopy_batch: pending buffer copies keep their place
            if (be) liveness::on_texture_use(be->cmd_buf, dst);
            blit_buf_to_tex(be, s, soff, sbpr, sbpi, ssz, dst, dsl, dlvl, dorig);
        }));
    // Texture -> buffer readback (GPU copy in command order; the CPU reads the buffer after completion).
    static auto blit_tex_to_buf = +[](
        ExtraMetalTypes::BlitEncoder* be, CypMTLTexture* src, uint64_t sslice, uint64_t slevel, MTLOrigin sorig,
        MTLSize ssize, CypMTLBuffer* dst, uint64_t doff, uint64_t dbpr, uint64_t dbpi) {
        if (be) liveness::on_texture_use(be->cmd_buf, src);
        if (src && src->tbuf_vk != VK_NULL_HANDLE && dst) {
            const uint64_t bpp = src->tbuf_bpp ? src->tbuf_bpp : 1;
            tbuf_copy(be, "copyFromTexBuf->Buffer", src->tbuf_vk, src->tbuf_vk_off + sorig.x * bpp,
                      src->tbuf_vk_off + src->tbuf_bytes, dst->vk_buf.buffer, doff, dst->vk_buf.size,
                      ssize.width * bpp);
            return;
        }
        if (bcn::refuse_readback(src, "blit copyFromTexture:toBuffer:")) return;  // decoded BC texture (logged)
        if (!be || !be->cmd_buf || be->cmd_buf->cmd == VK_NULL_HANDLE || !src || src->vk_img.image == VK_NULL_HANDLE ||
            !dst || dst->vk_buf.buffer == VK_NULL_HANDLE || ssize.width == 0 || ssize.height == 0) {
            static std::atomic<uint32_t> s_warn{0};
            if (s_warn.fetch_add(1, std::memory_order_relaxed) < 5) {
                CYP_LOGW(kTag, "blit copyFromTexture:toBuffer: skipped (src=%p img=%d dst=%p size=%llux%llu)",
                         static_cast<void*>(src), src && src->vk_img.image != VK_NULL_HANDLE ? 1 : 0,
                         static_cast<void*>(dst), static_cast<unsigned long long>(ssize.width),
                         static_cast<unsigned long long>(ssize.height));
            }
            return;
        }
        const VkFormat fmt = src->vk_img.format;
        uint32_t blk_bytes = 4, blk_dim = 1;
        vk_format_block_info(fmt, blk_bytes, blk_dim);
        const uint64_t row_blocks = std::max<uint64_t>(1, (ssize.width + blk_dim - 1) / blk_dim);
        const bool is_3d_img = src->vk_img.depth > 1;
        const uint32_t depth_n = is_3d_img ? static_cast<uint32_t>(std::max<uint64_t>(1, ssize.depth)) : 1u;
        const uint64_t rows = (ssize.height + blk_dim - 1) / blk_dim;
        const uint64_t bpr = dbpr ? dbpr : row_blocks * blk_bytes;
        const uint64_t need = doff + bpr * (rows - 1) + row_blocks * blk_bytes +
                              (depth_n > 1 ? (dbpi ? dbpi : bpr * rows) * (depth_n - 1) : 0);
        if (need > dst->vk_buf.size) {
            CYP_LOGW(kTag, "blit copyFromTexture:toBuffer: destination too small (%llu > %llu), skipped "
                     "(tex %ux%u VkFormat %d, region %llux%llux%u at %llu,%llu, doff=%llu bpr=%llu bpi=%llu)",
                     static_cast<unsigned long long>(need), static_cast<unsigned long long>(dst->vk_buf.size),
                     src->vk_img.width, src->vk_img.height, static_cast<int>(fmt),
                     static_cast<unsigned long long>(ssize.width), static_cast<unsigned long long>(ssize.height), depth_n,
                     static_cast<unsigned long long>(sorig.x), static_cast<unsigned long long>(sorig.y),
                     static_cast<unsigned long long>(doff), static_cast<unsigned long long>(dbpr),
                     static_cast<unsigned long long>(dbpi));
            return;
        }
        VkBufferImageCopy bic{};
        bic.bufferOffset = doff;
        if (dbpr >= row_blocks * blk_bytes && (dbpr % blk_bytes) == 0) {
            bic.bufferRowLength = static_cast<uint32_t>((dbpr / blk_bytes) * blk_dim);
        }
        if (depth_n > 1 && dbpr > 0 && dbpi > 0 && (dbpi % dbpr) == 0) {
            bic.bufferImageHeight = static_cast<uint32_t>((dbpi / dbpr) * blk_dim);
        }
        const VkImageAspectFlags aspect =
            vk_format_is_depth(fmt) ? (fmt == VK_FORMAT_S8_UINT ? VK_IMAGE_ASPECT_STENCIL_BIT : VK_IMAGE_ASPECT_DEPTH_BIT)
                                    : VK_IMAGE_ASPECT_COLOR_BIT;
        const uint32_t mip = src->view_base_mip + static_cast<uint32_t>(slevel);
        const uint32_t layer = src->view_base_layer + static_cast<uint32_t>(sslice);
        bic.imageSubresource = {aspect, mip, is_3d_img ? 0u : layer, 1};
        bic.imageOffset = {static_cast<int32_t>(sorig.x), static_cast<int32_t>(sorig.y),
                           is_3d_img ? static_cast<int32_t>(sorig.z) : 0};
        bic.imageExtent = {static_cast<uint32_t>(ssize.width), static_cast<uint32_t>(ssize.height), depth_n};
        VkImageAspectFlags bar_aspect = aspect;
        if (fmt == VK_FORMAT_D24_UNORM_S8_UINT || fmt == VK_FORMAT_D32_SFLOAT_S8_UINT) {
            bar_aspect = VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
        }
        // Recording mode unless src is a swapchain image (blit_needs_exclusive).
        RecOrExclusive cmd_lock(be->cmd_buf, blit_needs_exclusive(src), kExBlitReadback);
        g_stat_layout_site[kLaySiteReadback].fetch_add(2, std::memory_order_relaxed);
        flush_compute_writes_locked(be->cmd_buf);  // deferred buffer copies: ordered like before
        VkCommandBuffer cmd = be->cmd_buf->cmd;
        transfer_barrier_in(cmd);
        cmd_transition_image(cmd, src->vk_img.image, bar_aspect, src->vk_img.mip_levels, src->vk_img.array_layers,
                             layout_now(src->vk_img), VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        vkCmdCopyImageToBuffer(cmd, src->vk_img.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, dst->vk_buf.buffer, 1, &bic);
        const VkImageLayout back = tex_home_layout(src);
        cmd_transition_image(cmd, src->vk_img.image, bar_aspect, src->vk_img.mip_levels, src->vk_img.array_layers,
                             VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, back);
        set_layout(src->vk_img, back);
        transfer_barrier_out(cmd);
        static std::atomic<uint32_t> s_log{0};
        if (s_log.fetch_add(1, std::memory_order_relaxed) < 5) {
            CYP_LOGI(kTag, "Readback: copyFromTexture(%llux%llu fmt=%d mip=%u layer=%u) -> buffer+%llu",
                     static_cast<unsigned long long>(ssize.width), static_cast<unsigned long long>(ssize.height),
                     static_cast<int>(fmt), mip, layer, static_cast<unsigned long long>(doff));
        }
    };
    objc::register_method(ExtraMetalTypes::cls_blit_enc(), "copyFromTexture:sourceSlice:sourceLevel:sourceOrigin:sourceSize:toBuffer:destinationOffset:destinationBytesPerRow:destinationBytesPerImage:",
        reinterpret_cast<objc::IMP>(+[](ExtraMetalTypes::BlitEncoder* be, objc::SEL, CypMTLTexture* s, uint64_t ssl, uint64_t slvl, MTLOrigin so, MTLSize ssz, CypMTLBuffer* d, uint64_t doff, uint64_t dbpr, uint64_t dbpi) {
            bufcopy_flush(be);  // cyport_bufcopy_batch: pending buffer copies keep their place
            blit_tex_to_buf(be, s, ssl, slvl, so, ssz, d, doff, dbpr, dbpi);
        }));
    objc::register_method(ExtraMetalTypes::cls_blit_enc(), "copyFromTexture:sourceSlice:sourceLevel:sourceOrigin:sourceSize:toBuffer:destinationOffset:destinationBytesPerRow:destinationBytesPerImage:options:",
        reinterpret_cast<objc::IMP>(+[](ExtraMetalTypes::BlitEncoder* be, objc::SEL, CypMTLTexture* s, uint64_t ssl, uint64_t slvl, MTLOrigin so, MTLSize ssz, CypMTLBuffer* d, uint64_t doff, uint64_t dbpr, uint64_t dbpi, uint64_t) {
            bufcopy_flush(be);  // cyport_bufcopy_batch: pending buffer copies keep their place
            blit_tex_to_buf(be, s, ssl, slvl, so, ssz, d, doff, dbpr, dbpi);
        }));
    // Texture -> texture copy, every Metal variant. Levels and slices are relative to each texture: a view starts at
    // view_base_mip / view_base_layer of its image (until 0.1.184 they addressed the parent image). ssz == {0,0,0}:
    // whole surfaces, `level_cnt` levels x `slice_cnt` slices, where Metal requires each source level to be the same
    // size as its destination level and the same pixel format (no scaling). Only the swapchain copy may scale (our
    // swapchain image can differ from the drawable the game describes); a format the copy cannot reinterpret goes
    // through vkCmdBlitImage. Until 0.1.184 a size mismatch made the whole copy one scaled blit of the first level,
    // leaving every other level of the destination unwritten.
    static auto blit_tex_to_tex = +[](
        ExtraMetalTypes::BlitEncoder* be, size_t kind,
        CypMTLTexture* src, uint64_t sslice, uint64_t slevel, MTLOrigin sorig, MTLSize ssz,
        CypMTLTexture* dst, uint64_t dslice, uint64_t dlevel, MTLOrigin dorig,
        uint64_t slice_cnt, uint64_t level_cnt) {
        static constexpr const char* kKindName[] = {"region", "surfaces", "whole"};
        g_stat_tex_copy[kind].fetch_add(1, std::memory_order_relaxed);
        if (be) {
            liveness::on_texture_use(be->cmd_buf, src);
            liveness::on_texture_use(be->cmd_buf, dst);
        }
        if (src && dst && src->tbuf_vk != VK_NULL_HANDLE && dst->tbuf_vk != VK_NULL_HANDLE) {
            const uint64_t bpp = src->tbuf_bpp ? src->tbuf_bpp : 1;
            const uint64_t elems = ssz.width ? ssz.width : std::min(src->width, dst->width);
            tbuf_copy(be, "copyFromTexBuf->TexBuf", src->tbuf_vk, src->tbuf_vk_off + sorig.x * bpp,
                      src->tbuf_vk_off + src->tbuf_bytes, dst->tbuf_vk, dst->tbuf_vk_off + dorig.x * bpp,
                      dst->tbuf_vk_off + dst->tbuf_bytes, elems * bpp);
            return;
        }
        if (!be || !be->cmd_buf || be->cmd_buf->cmd == VK_NULL_HANDLE ||
            !src || src->vk_img.image == VK_NULL_HANDLE ||
            !dst || dst->vk_img.image == VK_NULL_HANDLE) {
            g_stat_tex_copy[kTcSkipped].fetch_add(1, std::memory_order_relaxed);
            static std::atomic<uint32_t> s_warn{0};
            if ((src || dst) && s_warn.fetch_add(1, std::memory_order_relaxed) < 5) {
                CYP_LOGW(kTag, "blit copyFromTexture (%s) skipped (src img=%d tbuf=%d, dst img=%d tbuf=%d)", kKindName[kind],
                         src && src->vk_img.image != VK_NULL_HANDLE ? 1 : 0, src && src->tbuf_vk ? 1 : 0,
                         dst && dst->vk_img.image != VK_NULL_HANDLE ? 1 : 0, dst && dst->tbuf_vk ? 1 : 0);
            }
            return;
        }
        auto& si = src->vk_img;
        auto& di = dst->vk_img;
        const bool s3d = si.depth > 1, d3d = di.depth > 1;
        const bool whole = ssz.width == 0 && ssz.height == 0 && ssz.depth == 0;
        const uint32_t smip = src->view_base_mip + static_cast<uint32_t>(slevel);
        const uint32_t dmip = dst->view_base_mip + static_cast<uint32_t>(dlevel);
        const uint32_t slayer = s3d ? 0u : src->view_base_layer + static_cast<uint32_t>(sslice);
        const uint32_t dlayer = d3d ? 0u : dst->view_base_layer + static_cast<uint32_t>(dslice);
        uint32_t lcnt = whole ? std::max<uint32_t>(1u, static_cast<uint32_t>(level_cnt)) : 1u;
        uint32_t scnt = (s3d || d3d) ? 1u : std::max<uint32_t>(1u, static_cast<uint32_t>(slice_cnt));
        const bool views = src->view_base_mip || src->view_base_layer || dst->view_base_mip || dst->view_base_layer;
        if (views) g_stat_tex_copy[kTcViews].fetch_add(1, std::memory_order_relaxed);

        // One line with everything about a copy (the first ones of each unusual kind, and every problem up to a cap).
        auto describe = [&](const char* what, bool warn) {
            char line[512];
            std::snprintf(line, sizeof(line),
                     "CopyTex %s (%s): src id=0x%llx fmt=%d %ux%ux%u mips=%u layers=%u view@%u/%u level %llu slice %llu "
                     "-> dst id=0x%llx fmt=%d %ux%ux%u mips=%u layers=%u view@%u/%u level %llu slice %llu | %u levels x %u "
                     "slices, size %llux%llux%llu",
                     what, kKindName[kind], static_cast<unsigned long long>(src->gpu_id), static_cast<int>(si.format),
                     si.width, si.height, si.depth, si.mip_levels, si.array_layers, src->view_base_mip, src->view_base_layer,
                     static_cast<unsigned long long>(slevel), static_cast<unsigned long long>(sslice),
                     static_cast<unsigned long long>(dst->gpu_id), static_cast<int>(di.format), di.width, di.height, di.depth,
                     di.mip_levels, di.array_layers, dst->view_base_mip, dst->view_base_layer,
                     static_cast<unsigned long long>(dlevel), static_cast<unsigned long long>(dslice), lcnt, scnt,
                     static_cast<unsigned long long>(ssz.width), static_cast<unsigned long long>(ssz.height),
                     static_cast<unsigned long long>(ssz.depth));
            if (warn) {
                CYP_LOGW(kTag, "%s", line);
            } else {
                CYP_LOGI(kTag, "%s", line);
            }
        };
        static std::atomic<uint32_t> s_problems{0}, s_notes{0};
        auto problem = [&](const char* what) {
            if (s_problems.fetch_add(1, std::memory_order_relaxed) < 40) describe(what, true);
        };
        if ((views || lcnt > 1) && s_notes.fetch_add(1, std::memory_order_relaxed) < 12) {
            describe(views ? "with a view" : "of several levels", false);
        }

        const uint32_t lfit = (smip < si.mip_levels && dmip < di.mip_levels)
                                  ? std::min(si.mip_levels - smip, di.mip_levels - dmip) : 0u;
        const uint32_t sfit = (s3d || d3d) ? 1u
                              : (slayer < si.array_layers && dlayer < di.array_layers)
                                  ? std::min(si.array_layers - slayer, di.array_layers - dlayer) : 0u;
        if (lfit < lcnt || sfit < scnt) {
            problem("outside the textures, clamped");
            lcnt = std::min(lcnt, lfit);
            scnt = std::min(scnt, sfit);
            if (!lcnt || !scnt) {
                g_stat_tex_copy[kTcSkipped].fetch_add(1, std::memory_order_relaxed);
                return;
            }
        }

        uint32_t sbb = 4, sbd = 1, dbb = 4, dbd = 1;
        vk_format_block_info(si.format, sbb, sbd);
        vk_format_block_info(di.format, dbb, dbd);
        const bool s_depth = vk_format_is_depth(si.format), d_depth = vk_format_is_depth(di.format);
        // vkCmdCopyImage reinterprets size-compatible formats (Metal copies need the same format anyway).
        const bool copy_ok = si.format == di.format || (sbb == dbb && sbd == dbd && !s_depth && !d_depth);
        const bool blit_ok = !s_depth && !d_depth &&
                             (vk_format_features(si.format) & VK_FORMAT_FEATURE_BLIT_SRC_BIT) &&
                             (vk_format_features(di.format) & VK_FORMAT_FEATURE_BLIT_DST_BIT);
        const VkImageAspectFlags saspect = vk_attachment_aspect(si.format);
        const VkImageAspectFlags daspect = vk_attachment_aspect(di.format);

        uint64_t ctc = g_copy_tex_log_count.fetch_add(1, std::memory_order_relaxed) + 1;
        if (ctc <= 5 || dst->is_swapchain_image) {
            static std::atomic<uint64_t> swap_ct{0};
            if (!dst->is_swapchain_image || swap_ct.fetch_add(1, std::memory_order_relaxed) < 5) {
                CYP_LOGI(kTag, "CopyTex #%llu: src(%ux%u fmt=%d swap=%d) -> dst(%ux%u fmt=%d swap=%d)",
                         static_cast<unsigned long long>(ctc), si.width, si.height, static_cast<int>(si.format),
                         src->is_swapchain_image ? 1 : 0, di.width, di.height, static_cast<int>(di.format),
                         dst->is_swapchain_image ? 1 : 0);
            }
        }

        // Copies between levels of one image (two views of it, or a texture and its view) keep it in GENERAL.
        const bool same_image = si.image == di.image;
        const VkImageLayout src_xfer = same_image ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        const VkImageLayout dst_xfer = same_image ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        const VkImageLayout src_after = tex_home_layout(src);
        const VkImageLayout dst_after = same_image ? src_after : tex_home_layout(dst);

        // Recording mode unless either texture is a swapchain image (blit_needs_exclusive).
        RecOrExclusive cmd_lock(be->cmd_buf, blit_needs_exclusive(src, dst), kExBlitTexCopy);
        if (dst->is_swapchain_image) {
            // A command buffer field: set under the lock (up to 0.1.214 before taking it).
            be->cmd_buf->swapchain_transitioned = true;
        }
        VkCommandBuffer cmd = be->cmd_buf->cmd;
        g_stat_layout_site[kLaySiteTexCopy].fetch_add(same_image ? 2 : 4, std::memory_order_relaxed);
        flush_compute_writes_locked(be->cmd_buf);  // deferred buffer copies: ordered like before
        cmd_transition_image(cmd, si.image, saspect, si.mip_levels, si.array_layers, layout_now(si), src_xfer);
        if (!same_image) {
            cmd_transition_image(cmd, di.image, daspect, di.mip_levels, di.array_layers, layout_now(di), dst_xfer);
        }
        auto lvl = [](uint32_t v, uint32_t m) { return std::max(1u, v >> m); };
        for (uint32_t l = 0; l < lcnt; ++l) {
            const uint32_t sm = smip + l, dm = dmip + l;
            uint32_t sw, sh, sd, dw, dh, dd;
            if (whole) {
                sw = lvl(si.width, sm), sh = lvl(si.height, sm), sd = s3d ? lvl(si.depth, sm) : 1u;
                dw = lvl(di.width, dm), dh = lvl(di.height, dm), dd = d3d ? lvl(di.depth, dm) : 1u;
            } else {
                sw = dw = static_cast<uint32_t>(ssz.width);
                sh = dh = static_cast<uint32_t>(ssz.height);
                sd = dd = (s3d || d3d) ? std::max<uint32_t>(1u, static_cast<uint32_t>(ssz.depth)) : 1u;
            }
            const bool same_size = sw == dw && sh == dh && sd == dd;
            if (copy_ok && (same_size || !dst->is_swapchain_image)) {
                VkImageCopy ic{};
                ic.srcSubresource = {saspect, sm, slayer, scnt};
                ic.srcOffset = {static_cast<int32_t>(sorig.x), static_cast<int32_t>(sorig.y),
                                s3d ? static_cast<int32_t>(sorig.z) : 0};
                ic.dstSubresource = {daspect, dm, dlayer, scnt};
                ic.dstOffset = {static_cast<int32_t>(dorig.x), static_cast<int32_t>(dorig.y),
                                d3d ? static_cast<int32_t>(dorig.z) : 0};
                ic.extent = {std::min(sw, dw), std::min(sh, dh), std::min(sd, dd)};
                if (!same_size) {
                    // Invalid in Metal; copy the overlap, in whole blocks for compressed formats.
                    g_stat_tex_copy[kTcSizeMismatch].fetch_add(1, std::memory_order_relaxed);
                    problem("levels of different size, overlap copied");
                    if (sbd > 1 && (ic.extent.width % sbd || ic.extent.height % sbd)) {
                        ic.extent.width -= ic.extent.width % sbd;
                        ic.extent.height -= ic.extent.height % sbd;
                    }
                    if (!ic.extent.width || !ic.extent.height) continue;
                }
                vkCmdCopyImage(cmd, si.image, src_xfer, di.image, dst_xfer, 1, &ic);
                g_stat_tex_copy[kTcLevels].fetch_add(1, std::memory_order_relaxed);
            } else if (blit_ok) {
                VkImageBlit ib{};
                ib.srcSubresource = {saspect, sm, slayer, scnt};
                ib.srcOffsets[0] = {static_cast<int32_t>(sorig.x), static_cast<int32_t>(sorig.y),
                                    s3d ? static_cast<int32_t>(sorig.z) : 0};
                ib.srcOffsets[1] = {ib.srcOffsets[0].x + static_cast<int32_t>(sw),
                                    ib.srcOffsets[0].y + static_cast<int32_t>(sh),
                                    ib.srcOffsets[0].z + static_cast<int32_t>(sd)};
                ib.dstSubresource = {daspect, dm, dlayer, scnt};
                ib.dstOffsets[0] = {static_cast<int32_t>(dorig.x), static_cast<int32_t>(dorig.y),
                                    d3d ? static_cast<int32_t>(dorig.z) : 0};
                ib.dstOffsets[1] = {ib.dstOffsets[0].x + static_cast<int32_t>(dw),
                                    ib.dstOffsets[0].y + static_cast<int32_t>(dh),
                                    ib.dstOffsets[0].z + static_cast<int32_t>(dd)};
                vkCmdBlitImage(cmd, si.image, src_xfer, di.image, dst_xfer, 1, &ib, VK_FILTER_LINEAR);
                g_stat_tex_copy[kTcBlit].fetch_add(1, std::memory_order_relaxed);
                g_stat_tex_copy[kTcLevels].fetch_add(1, std::memory_order_relaxed);
                if (!dst->is_swapchain_image) problem("formats differ, converted by a blit");
            } else {
                g_stat_tex_copy[kTcSkipped].fetch_add(1, std::memory_order_relaxed);
                problem("formats can be neither copied nor blitted, level skipped");
            }
        }
        cmd_transition_image(cmd, si.image, saspect, si.mip_levels, si.array_layers, src_xfer, src_after);
        if (!same_image) {
            cmd_transition_image(cmd, di.image, daspect, di.mip_levels, di.array_layers, dst_xfer, dst_after);
        }
        set_layout(si, src_after);
        set_layout(di, dst_after);
    };
    objc::register_method(ExtraMetalTypes::cls_blit_enc(), "copyFromTexture:sourceSlice:sourceLevel:sourceOrigin:sourceSize:toTexture:destinationSlice:destinationLevel:destinationOrigin:",
        reinterpret_cast<objc::IMP>(+[](ExtraMetalTypes::BlitEncoder* be, objc::SEL, CypMTLTexture* src, uint64_t ssl, uint64_t slvl, MTLOrigin sorig, MTLSize ssz, CypMTLTexture* dst, uint64_t dsl, uint64_t dlvl, MTLOrigin dorig) {
            bufcopy_flush(be);  // cyport_bufcopy_batch: pending buffer copies keep their place
            if (ssz.width == 0 || ssz.height == 0) return;  // empty region (and {0,0,0} means whole surfaces below)
            blit_tex_to_tex(be, kTcRegion, src, ssl, slvl, sorig, ssz, dst, dsl, dlvl, dorig, 1, 1);
        }));
    objc::register_method(ExtraMetalTypes::cls_blit_enc(), "copyFromTexture:sourceSlice:sourceLevel:toTexture:destinationSlice:destinationLevel:sliceCount:levelCount:",
        reinterpret_cast<objc::IMP>(+[](ExtraMetalTypes::BlitEncoder* be, objc::SEL, CypMTLTexture* src, uint64_t ssl, uint64_t slvl, CypMTLTexture* dst, uint64_t dsl, uint64_t dlvl, uint64_t scnt, uint64_t lcnt) {
            bufcopy_flush(be);  // cyport_bufcopy_batch: pending buffer copies keep their place
            if (scnt == 0 || lcnt == 0) return;
            blit_tex_to_tex(be, kTcSurfaces, src, ssl, slvl, {0, 0, 0}, {0, 0, 0}, dst, dsl, dlvl, {0, 0, 0}, scnt, lcnt);
        }));
    // Metal pairs the levels of equal size: the source level as large as the destination's first level, or the
    // destination level as large as the source's first one (a texture grown by one level gets the old levels at level 1
    // and up), then copies min(remaining levels) x min(slices). Until 0.1.184 this copied level 0 to level 0.
    objc::register_method(ExtraMetalTypes::cls_blit_enc(), "copyFromTexture:toTexture:",
        reinterpret_cast<objc::IMP>(+[](ExtraMetalTypes::BlitEncoder* be, objc::SEL, CypMTLTexture* src, CypMTLTexture* dst) {
            bufcopy_flush(be);  // cyport_bufcopy_batch: pending buffer copies keep their place
            if (!src || !dst) return;
            if (be) {
                liveness::on_texture_use(be->cmd_buf, src);
                liveness::on_texture_use(be->cmd_buf, dst);
            }
            if (src->tbuf_vk != VK_NULL_HANDLE || dst->tbuf_vk != VK_NULL_HANDLE || src->vk_img.image == VK_NULL_HANDLE ||
                dst->vk_img.image == VK_NULL_HANDLE) {
                blit_tex_to_tex(be, kTcWhole, src, 0, 0, {0, 0, 0}, {0, 0, 0}, dst, 0, 0, {0, 0, 0}, 1, 1);
                return;
            }
            auto dims = [](const CypMTLTexture* t, uint32_t l) {
                const auto& img = t->vk_img;
                const uint32_t m = t->view_base_mip + l;
                return std::array<uint32_t, 3>{std::max(1u, img.width >> m), std::max(1u, img.height >> m),
                                               img.depth > 1 ? std::max(1u, img.depth >> m) : 1u};
            };
            const uint32_t sn = tex_level_span(src), dn = tex_level_span(dst);
            uint32_t sl = 0, dl = 0;
            bool found = dims(src, 0) == dims(dst, 0);
            for (uint32_t m = 1; !found && m < sn; ++m) {
                if (dims(src, m) == dims(dst, 0)) sl = m, found = true;
            }
            for (uint32_t m = 1; !found && m < dn; ++m) {
                if (dims(dst, m) == dims(src, 0)) dl = m, found = true;
            }
            const uint32_t sc = std::min(tex_layer_span(src), tex_layer_span(dst));
            if (!found) {
                if (dst->is_swapchain_image) {  // presentation copy into a swapchain image of another size: scaled
                    blit_tex_to_tex(be, kTcWhole, src, 0, 0, {0, 0, 0}, {0, 0, 0}, dst, 0, 0, {0, 0, 0}, sc, 1);
                    return;
                }
                g_stat_tex_copy[kTcWhole].fetch_add(1, std::memory_order_relaxed);
                g_stat_tex_copy[kTcSkipped].fetch_add(1, std::memory_order_relaxed);
                static std::atomic<uint32_t> s_warn{0};
                if (s_warn.fetch_add(1, std::memory_order_relaxed) < 20) {
                    const auto s0 = dims(src, 0), d0 = dims(dst, 0);
                    CYP_LOGW(kTag, "copyFromTexture:toTexture: no level of equal size (src id=0x%llx %ux%ux%u %u levels, "
                             "dst id=0x%llx %ux%ux%u %u levels): nothing copied",
                             static_cast<unsigned long long>(src->gpu_id), s0[0], s0[1], s0[2], sn,
                             static_cast<unsigned long long>(dst->gpu_id), d0[0], d0[1], d0[2], dn);
                }
                return;
            }
            if (sl || dl) {
                g_stat_tex_copy[kTcShifted].fetch_add(1, std::memory_order_relaxed);
                static std::atomic<uint32_t> s_note{0};
                if (s_note.fetch_add(1, std::memory_order_relaxed) < 12) {
                    const auto s0 = dims(src, 0), d0 = dims(dst, 0);
                    CYP_LOGI(kTag, "copyFromTexture:toTexture: src id=0x%llx %ux%u (%u levels) level %u -> dst id=0x%llx "
                             "%ux%u (%u levels) level %u, %u levels x %u slices (fmt %d -> %d)",
                             static_cast<unsigned long long>(src->gpu_id), s0[0], s0[1], sn, sl,
                             static_cast<unsigned long long>(dst->gpu_id), d0[0], d0[1], dn, dl,
                             std::min(sn - sl, dn - dl), sc, static_cast<int>(src->vk_img.format),
                             static_cast<int>(dst->vk_img.format));
                }
            }
            blit_tex_to_tex(be, kTcWhole, src, 0, sl, {0, 0, 0}, {0, 0, 0}, dst, 0, dl, {0, 0, 0}, sc,
                            std::min(sn - sl, dn - dl));
        }));
    // Mip chain by successive linear blits (each level from the previous one), like Metal's box filter.
    objc::register_method(ExtraMetalTypes::cls_blit_enc(), "generateMipmapsForTexture:",
        reinterpret_cast<objc::IMP>(+[](ExtraMetalTypes::BlitEncoder* be, objc::SEL, CypMTLTexture* t) {
            bufcopy_flush(be);  // cyport_bufcopy_batch: pending buffer copies keep their place
            if (!be || !be->cmd_buf || be->cmd_buf->cmd == VK_NULL_HANDLE || !t || t->vk_img.image == VK_NULL_HANDLE) return;
            liveness::on_texture_use(be->cmd_buf, t);
            const auto& img = t->vk_img;
            if (img.mip_levels <= 1) return;
            const VkFormatFeatureFlags ff = vk_format_features(img.format);
            const VkFormatFeatureFlags need = VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT;
            if (vk_format_is_depth(img.format) || (ff & need) != need) {
                static std::atomic<uint32_t> s_warn{0};
                if (s_warn.fetch_add(1, std::memory_order_relaxed) < 5) {
                    CYP_LOGW(kTag, "generateMipmapsForTexture: VkFormat %d cannot be blitted, mips left as they are",
                             static_cast<int>(img.format));
                }
                return;
            }
            const VkFilter filter = (ff & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT) ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
            const uint32_t layers = std::max(1u, img.array_layers);
            // Recording mode unless t is a swapchain image (blit_needs_exclusive).
            RecOrExclusive cmd_lock(be->cmd_buf, blit_needs_exclusive(t), kExMipmap);
            g_stat_layout_site[kLaySiteMipmap].fetch_add(1, std::memory_order_relaxed);
            flush_compute_writes_locked(be->cmd_buf);  // deferred buffer copies: ordered like before
            VkCommandBuffer cmd = be->cmd_buf->cmd;
            transfer_barrier_in(cmd);
            cmd_transition_image(cmd, img.image, VK_IMAGE_ASPECT_COLOR_BIT, img.mip_levels, layers, layout_now(img),
                                 VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
            auto mip_barrier = [&](uint32_t mip, uint32_t count, VkImageLayout from, VkImageLayout to, VkAccessFlags sa,
                                   VkAccessFlags da, VkPipelineStageFlags ss, VkPipelineStageFlags ds) {
                VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
                b.oldLayout = from;
                b.newLayout = to;
                b.srcAccessMask = sa;
                b.dstAccessMask = da;
                b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                b.image = img.image;
                b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, mip, count, 0, layers};
                vkCmdPipelineBarrier(cmd, ss, ds, 0, 0, nullptr, 0, nullptr, 1, &b);
            };
            const bool is_3d = img.depth > 1;
            for (uint32_t i = 1; i < img.mip_levels; ++i) {
                mip_barrier(i - 1, 1, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                            VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                            VK_PIPELINE_STAGE_TRANSFER_BIT);
                VkImageBlit ib{};
                ib.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, i - 1, 0, layers};
                ib.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, i, 0, layers};
                ib.srcOffsets[1] = {static_cast<int32_t>(std::max(1u, img.width >> (i - 1))),
                                    static_cast<int32_t>(std::max(1u, img.height >> (i - 1))),
                                    is_3d ? static_cast<int32_t>(std::max(1u, img.depth >> (i - 1))) : 1};
                ib.dstOffsets[1] = {static_cast<int32_t>(std::max(1u, img.width >> i)),
                                    static_cast<int32_t>(std::max(1u, img.height >> i)),
                                    is_3d ? static_cast<int32_t>(std::max(1u, img.depth >> i)) : 1};
                vkCmdBlitImage(cmd, img.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, img.image,
                               VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &ib, filter);
            }
            const VkImageLayout home = tex_home_layout(t);
            const VkPipelineStageFlags all = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
            const VkAccessFlags rw = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
            mip_barrier(0, img.mip_levels - 1, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, home, VK_ACCESS_TRANSFER_READ_BIT, rw,
                        VK_PIPELINE_STAGE_TRANSFER_BIT, all);
            mip_barrier(img.mip_levels - 1, 1, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, home, VK_ACCESS_TRANSFER_WRITE_BIT, rw,
                        VK_PIPELINE_STAGE_TRANSFER_BIT, all);
            set_layout(t->vk_img, home);
            static std::atomic<uint32_t> s_log{0};
            if (s_log.fetch_add(1, std::memory_order_relaxed) < 3) {
                CYP_LOGI(kTag, "generateMipmapsForTexture: %ux%u fmt=%d mips=%u layers=%u (%s)", img.width, img.height,
                         static_cast<int>(img.format), img.mip_levels, layers, filter == VK_FILTER_LINEAR ? "linear" : "nearest");
            }
        }));
    objc::register_method(ExtraMetalTypes::cls_blit_enc(), "synchronizeResource:",
        reinterpret_cast<objc::IMP>(+[](ExtraMetalTypes::BlitEncoder*, objc::SEL, void*) {}));
    objc::register_method(ExtraMetalTypes::cls_blit_enc(), "synchronizeTexture:slice:level:",
        reinterpret_cast<objc::IMP>(+[](ExtraMetalTypes::BlitEncoder*, objc::SEL, void*, uint64_t, uint64_t) {}));
    objc::register_method(ExtraMetalTypes::cls_blit_enc(), "optimizeContentsForGPUAccess:",
        reinterpret_cast<objc::IMP>(+[](ExtraMetalTypes::BlitEncoder*, objc::SEL, void*) {}));
    objc::register_method(ExtraMetalTypes::cls_blit_enc(), "optimizeContentsForCPUAccess:",
        reinterpret_cast<objc::IMP>(+[](ExtraMetalTypes::BlitEncoder*, objc::SEL, void*) {}));
    objc::register_method(ExtraMetalTypes::cls_blit_enc(), "pushDebugGroup:",
        reinterpret_cast<objc::IMP>(+[](ExtraMetalTypes::BlitEncoder*, objc::SEL, void*) {}));
    objc::register_method(ExtraMetalTypes::cls_blit_enc(), "popDebugGroup",
        reinterpret_cast<objc::IMP>(+[](ExtraMetalTypes::BlitEncoder*, objc::SEL) {}));
    objc::register_method(ExtraMetalTypes::cls_blit_enc(), "setLabel:",
        reinterpret_cast<objc::IMP>(+[](ExtraMetalTypes::BlitEncoder*, objc::SEL, void*) {}));
    objc::register_method(ExtraMetalTypes::cls_blit_enc(), "endEncoding",
        reinterpret_cast<objc::IMP>(+[](ExtraMetalTypes::BlitEncoder* be, objc::SEL) {
            // The encoder's last run of texture uploads ends here: the image is back in its home layout before any
            // other encoder of the command buffer can use it. (Deferred buffer copies stay deferred, as before.)
            if (!be || !be->cmd_buf) return;
            RecGuard rg(be->cmd_buf);
            if (be->cmd_buf->cmd != VK_NULL_HANDLE) bufcopy_flush_locked(be);
            upload_run_close_locked(be->cmd_buf);
            if (be->buf_copies) {
                bufcopy_stats::g_encoders.fetch_add(1, std::memory_order_relaxed);
                // GPU profile: the copies become a unit of their own instead of adding to the unit after them.
                if (bc_wanted(be->cmd_buf)) breadcrumb(be->cmd_buf, be->cmd_buf->cmd, "blit buffer copies");
                be->buf_copies = 0;
                be->last_src = be->last_dst = VK_NULL_HANDLE;
            }
        }));

