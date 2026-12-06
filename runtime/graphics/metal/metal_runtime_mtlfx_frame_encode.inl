// --- Generator 3: LSFG on the game's frame without the interface (graphics/framegen/lsfg_host.hpp) -----------------
// The engine interpolates between the previous and the current HUD-free frame into a target of ours, copied into the
// interpolator's output; the game then draws its interface over it as over any generated frame. Present thread only;
// the present path's own use of the engine pauses while the game's frame generation runs (fg_present::plan).
constexpr uint32_t kLsfgTargetIndex = 4;  // the present path's targets use 0 / 1
vk::VkAllocatedImage g_lsfg_target{};
uint32_t g_lsfg_w = 0, g_lsfg_h = 0;
std::atomic<const char*> g_lsfg_why{nullptr};  // why the last frame did not come from LSFG (status line)

const char* interpolate_lsfg(CypMTLFXFrameInterpolator* f, CypMTLCommandBuffer* cb) {
    if (!framegen::armed()) return "no frame generation engine is loaded in this run";
    CypMTLTexture* cur = f->color;
    CypMTLTexture* out = f->output;
    if (layout_now(cur->vk_img) == VK_IMAGE_LAYOUT_UNDEFINED) return "the colour texture was never written";
    const uint32_t w = std::max(1u, cur->vk_img.width >> cur->view_base_mip);
    const uint32_t h = std::max(1u, cur->vk_img.height >> cur->view_base_mip);
    const VkFormat fmt = srgb_to_unorm(cur->vk_img.format);  // fed as stored (display-encoded values)
    uint32_t gen = framegen::begin_frame(g_vk, w, h, fmt, 1, 2);
    if (!framegen::chain_ready()) return "the engine is not ready (CYP_FG lines say why)";
    if (gen > 0 && (g_lsfg_target.image == VK_NULL_HANDLE || g_lsfg_w != w || g_lsfg_h != h)) {
        if (g_lsfg_target.image != VK_NULL_HANDLE) {
            std::lock_guard lk(fg_snap::g_mtx);
            VkImageView none = VK_NULL_HANDLE;
            fg_snap::bury_locked(g_lsfg_target, none);
            framegen::forget_targets();  // the engine's descriptor sets name the old view
        }
        g_lsfg_w = g_lsfg_h = 0;
        // LSFG writes its frame from a compute shader (STORAGE); the copy into the output reads it (TRANSFER_SRC).
        if (fgen::make_image(w, h, VK_FORMAT_R8G8B8A8_UNORM,
                             VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
                             g_lsfg_target, nullptr, "LSFG target")) {
            g_lsfg_w = w;
            g_lsfg_h = h;
        }
    }
    if (g_lsfg_target.image == VK_NULL_HANDLE) gen = 0;  // the frame is still fed to the engine below
    const uint32_t ow = std::max(1u, out->vk_img.width >> out->view_base_mip);
    const uint32_t oh = std::max(1u, out->vk_img.height >> out->view_base_mip);
    const VkFormat ofmt = srgb_to_unorm(out->vk_img.format);
    const bool copyable = ow == w && oh == h && (ofmt == VK_FORMAT_R8G8B8A8_UNORM || ofmt == VK_FORMAT_B8G8R8A8_UNORM);
    if (gen > 0 && !copyable && !(vk_format_features(out->vk_img.format) & VK_FORMAT_FEATURE_BLIT_DST_BIT)) gen = 0;

    RecGuard rg(cb);
    flush_compute_writes_locked(cb);
    VkCommandBuffer cmd = cb->cmd;
    const VkImageLayout home = layout_now(cur->vk_img);
    // The engine copies the frame out of the colour texture in GENERAL.
    cmd_transition_image(cmd, cur->vk_img.image, VK_IMAGE_ASPECT_COLOR_BIT, cur->vk_img.mip_levels,
                         cur->vk_img.array_layers, home, VK_IMAGE_LAYOUT_GENERAL);
    framegen::process(cmd, cur->vk_img.image, w, h, gen);
    if (gen > 0) {
        VkImageMemoryBarrier tb{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        tb.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        tb.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        tb.image = g_lsfg_target.image;
        tb.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        tb.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;  // the last copy out of it read it last
        tb.newLayout = VK_IMAGE_LAYOUT_GENERAL;
        tb.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        tb.dstAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr, 0,
                             nullptr, 1, &tb);
        framegen::generate(cmd, 0, kLsfgTargetIndex, g_lsfg_target.image, g_lsfg_target.view, w, h);
        // Into the interpolator's output (bytes as they are: both hold display-encoded values).
        cmd_transition_image(cmd, g_lsfg_target.image, VK_IMAGE_ASPECT_COLOR_BIT, 1, 1, VK_IMAGE_LAYOUT_GENERAL,
                             VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        const VkImageLayout out_home = tex_home_layout(out);
        cmd_transition_image(cmd, out->vk_img.image, VK_IMAGE_ASPECT_COLOR_BIT, out->vk_img.mip_levels,
                             out->vk_img.array_layers, layout_now(out->vk_img), VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        if (copyable) {
            VkImageCopy ic{};
            ic.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            ic.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, out->view_base_mip, out->view_base_layer, 1};
            ic.extent = {w, h, 1};
            vkCmdCopyImage(cmd, g_lsfg_target.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, out->vk_img.image,
                           VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &ic);
        } else {
            VkImageBlit ib{};
            ib.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            ib.srcOffsets[1] = {static_cast<int32_t>(w), static_cast<int32_t>(h), 1};
            ib.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, out->view_base_mip, out->view_base_layer, 1};
            ib.dstOffsets[1] = {static_cast<int32_t>(ow), static_cast<int32_t>(oh), 1};
            vkCmdBlitImage(cmd, g_lsfg_target.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, out->vk_img.image,
                           VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &ib, VK_FILTER_LINEAR);
        }
        cmd_transition_image(cmd, out->vk_img.image, VK_IMAGE_ASPECT_COLOR_BIT, out->vk_img.mip_levels,
                             out->vk_img.array_layers, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, out_home);
        set_layout(out->vk_img, out_home);
        g_lsfg_target.current_layout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    }
    cmd_transition_image(cmd, cur->vk_img.image, VK_IMAGE_ASPECT_COLOR_BIT, cur->vk_img.mip_levels,
                         cur->vk_img.array_layers, VK_IMAGE_LAYOUT_GENERAL, home);
    // The engine bound its own compute pipelines and descriptor sets.
    cb->graphics_desc_bound = false;
    cb->compute_desc_bound = false;
    cb->raster_owner = nullptr;
    if (gen == 0) {
        return "the engine is filling its history (the first frames after a start or a pause) or its pacer made no "
               "frame";
    }
    framegen::note_frame(1, 0);
    return nullptr;
}

// Records the reprojection into the output texture. Returns nullptr when done, else why it could not run (nothing
// recorded; the caller then copies the current frame). pv: the previous colour.
const char* interpolate_reproject(CypMTLFXFrameInterpolator* f, CypMTLCommandBuffer* cb, const CameraWarp& w,
                                  const DepthSrc& ds, const PrevSrc& pv) {
    CypMTLTexture* cur = f->color;
    CypMTLTexture* out = f->output;
    if (cur->array_view == VK_NULL_HANDLE) return "color texture has no sampling view";
    if (pv.view == VK_NULL_HANDLE) return "no previous color texture";
    if (ds.view == VK_NULL_HANDLE) return "no depth texture";
    if (!out->storage || out->storage_view == VK_NULL_HANDLE) return "output is not a storage texture";
    if (out->vk_img.image == pv.image || (ds.live && out->vk_img.image == ds.live->vk_img.image)) {
        return "output is also an input";
    }
    if (!ensure_interp_pipeline()) return "reprojection pipeline unavailable";

    InterpPush pc{};
    std::memcpy(pc.cur_to_mid, w.cur_to_mid, sizeof(pc.cur_to_mid));
    std::memcpy(pc.cur_to_prev, w.cur_to_prev, sizeof(pc.cur_to_prev));
    // Near plane: the projection's own (z_clip = near * w_view, column 3 row 2), the game's value otherwise.
    const float proj_near = f->view_to_clip[14];
    pc.params[0] = proj_near > 0.0f ? proj_near : f->near_plane;
    pc.params[1] = kNearFieldM;
    // Sampling an sRGB view decodes to linear: the store (through the UNORM storage view) encodes again, so the
    // output bytes are in the same encoding as the input's.
    pc.params[2] = srgb_to_unorm(cur->vk_img.format) != cur->vk_img.format ? 1.0f : 0.0f;
    pc.params[3] = 1.0f;  // reproject + blend the previous frame's colour
    const uint32_t ow = std::max(1u, out->vk_img.width >> out->view_base_mip);
    const uint32_t oh = std::max(1u, out->vk_img.height >> out->view_base_mip);
    pc.sizes[0] = static_cast<float>(ow);
    pc.sizes[1] = static_cast<float>(oh);
    pc.sizes[2] = ds.uv_scale[0];
    pc.sizes[3] = ds.uv_scale[1];
    pc.extra[0] = static_cast<float>(w.prev_weight);

    RecGuard rg(cb);
    flush_compute_writes_locked(cb);
    VkCommandBuffer cmd = cb->cmd;
    interp_to_home(cmd, cur);
    if (pv.tex) interp_to_home(cmd, pv.tex);
    if (ds.live) interp_to_home(cmd, ds.live);
    interp_to_home(cmd, out);

    const uint32_t slot = g_fi_set_next.fetch_add(1, std::memory_order_relaxed) % kSetRing;
    VkDescriptorSet set = g_fi_sets[slot];
    const VkDescriptorImageInfo ii[4] = {
        {g_fi_linear, cur->array_view, tex_home_layout(cur)},
        {g_fi_linear, pv.view, pv.layout},
        {g_fi_nearest, ds.view, ds.layout},
        {VK_NULL_HANDLE, out->storage_view, VK_IMAGE_LAYOUT_GENERAL},
    };
    VkWriteDescriptorSet wr[4]{};
    for (uint32_t i = 0; i < 4; ++i) {
        wr[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        wr[i].dstSet = set;
        wr[i].dstBinding = i;
        wr[i].descriptorCount = 1;
        wr[i].descriptorType = i < 3 ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
        wr[i].pImageInfo = &ii[i];
    }
    vkUpdateDescriptorSets(g_vk->device(), 4, wr, 0, nullptr);

    // Earlier writes of the frame (colour, depth, compute, copies) before the reads; earlier reads of the output
    // (the previous generated frame's composite) before the writes.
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
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, g_fi_pipe);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, g_fi_layout, 0, 1, &set, 0, nullptr);
    vkCmdPushConstants(cmd, g_fi_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), &pc);
    vkCmdDispatch(cmd, (ow + 7) / 8, (oh + 7) / 8, 1);
    cb->compute_desc_bound = false;
    cenc_finish_dispatch(cmd);
    if (bc_wanted(cb)) {
        char d[96];
        std::snprintf(d, sizeof(d), "MetalFX frame generation, camera reprojection %ux%u", ow, oh);
        breadcrumb(cb, cmd, d);  // its own unit in the GPU profile
    }
    return nullptr;
}

void interpolate_copy(CypMTLFXFrameInterpolator* f, CypMTLCommandBuffer* cb);

void interpolate_encode(CypMTLFXFrameInterpolator* f, CypMTLCommandBuffer* cb) {
    const uint64_t n = f->encodes++;
    g_stat_mtlfx_interp.fetch_add(1, std::memory_order_relaxed);
    const int64_t now = mono_now_ns();
    const double since_ms = f->last_encode_ns ? static_cast<double>(now - f->last_encode_ns) / 1e6 : 0.0;
    f->last_encode_ns = now;
    if (n < 6 || (n & 511) == 0) {
        char c[64], p[64], d[64], m[64], o[64], u[64], sc[64], sd[64];
        const CypMTLFXScaler* s = f->desc.scaler;
        CYP_LOGI(kTag,
                 "MTLFX frame interpolation #%llu (interpolator %llu, %.1f ms since the last): color=%s prev=%s depth=%s "
                 "motion=%s output=%s ui=%s | dt=%.4f near=%.3f far=%.1f fov=%.4f aspect=%.4f mvscale=(%.1f,%.1f) "
                 "jitter=(%.3f,%.3f) reset=%d depthReversed=%d uiComposited=%d matrices=%d/%d | descriptor: in=%llux%llu "
                 "out=%llux%llu fmt color=%llu depth=%llu motion=%llu out=%llu ui=%llu | scaler: %s (motion=%s depth=%s "
                 "mvscale=(%.1f,%.1f) depthReversed=%d)",
                 static_cast<unsigned long long>(n), static_cast<unsigned long long>(f->id), since_ms,
                 tex_desc(f->color, c, sizeof(c)), tex_desc(f->prev_color, p, sizeof(p)), tex_desc(f->depth, d, sizeof(d)),
                 tex_desc(f->motion, m, sizeof(m)), tex_desc(f->output, o, sizeof(o)), tex_desc(f->ui, u, sizeof(u)),
                 f->delta_time, f->near_plane, f->far_plane, f->fov, f->aspect, f->mv_scale_x, f->mv_scale_y,
                 f->jitter_x, f->jitter_y, f->reset ? 1 : 0, f->depth_reversed ? 1 : 0, f->ui_composited ? 1 : 0,
                 f->has_world_to_view ? 1 : 0, f->has_view_to_clip ? 1 : 0,
                 static_cast<unsigned long long>(interp_in_w(f)), static_cast<unsigned long long>(interp_in_h(f)),
                 static_cast<unsigned long long>(interp_out_w(f)), static_cast<unsigned long long>(interp_out_h(f)),
                 static_cast<unsigned long long>(f->desc.color_fmt), static_cast<unsigned long long>(f->desc.depth_fmt),
                 static_cast<unsigned long long>(f->desc.motion_fmt), static_cast<unsigned long long>(f->desc.output_fmt),
                 static_cast<unsigned long long>(f->desc.ui_fmt), s ? (s->temporal ? "temporal" : "spatial") : "none",
                 s ? tex_desc(s->motion, sc, sizeof(sc)) : "-", s ? tex_desc(s->depth, sd, sizeof(sd)) : "-",
                 s ? s->mv_scale_x : 0.0f, s ? s->mv_scale_y : 0.0f, s && s->depth_reversed ? 1 : 0);
    }
    // The camera matrices (simd_float4x4: four columns), for the reprojection of stage 3: a few consecutive frames at
    // the start and every 256 frames, so that both a still and a moving camera are seen.
    if ((n < 6 || (n & 255) < 3) && (f->has_world_to_view || f->has_view_to_clip)) {
        auto cols = [](const float* m, char* buf, size_t len) {
            std::snprintf(buf, len, "[%.4f %.4f %.4f %.4f | %.4f %.4f %.4f %.4f | %.4f %.4f %.4f %.4f | %.4f %.4f %.4f %.4f]",
                          m[0], m[1], m[2], m[3], m[4], m[5], m[6], m[7], m[8], m[9], m[10], m[11], m[12], m[13], m[14],
                          m[15]);
            return buf;
        };
        char wv[256], vc[256];
        CYP_LOGI(kTag, "MTLFX frame interpolation #%llu matrices (columns): worldToView %s viewToClip %s",
                 static_cast<unsigned long long>(n), cols(f->world_to_view, wv, sizeof(wv)),
                 cols(f->view_to_clip, vc, sizeof(vc)));
    }
    // Back from the background (apply_surface_changes): the previous frame is from before it, treated as the game's own
    // history reset.
    const bool reset = f->reset || g_fg_stale_game.exchange(false, std::memory_order_relaxed);
    f->reset = false;
    game_fg::note_encode(now, f->delta_time);
    fg_snap::register_interp(f);  // after note_encode: the snapshots run while the frame generation is active

    static std::atomic<uint32_t> s_err{0};
    auto fail = [&](const char* why) {
        if (s_err.fetch_add(1, std::memory_order_relaxed) < 16) {
            CYP_LOGE(kTag, "MTLFX frame interpolation #%llu skipped: %s", static_cast<unsigned long long>(n), why);
        }
    };
    if (!cb || cb->cmd == VK_NULL_HANDLE) return fail("no command buffer");
    CypMTLTexture* src = f->color;
    CypMTLTexture* dst = f->output;
    if (!src || src->vk_img.image == VK_NULL_HANDLE) return fail("no color texture");
    if (!dst || dst->vk_img.image == VK_NULL_HANDLE) return fail("no output texture");
    if (src->vk_img.image == dst->vk_img.image) return fail("color and output are the same image");

    // The generator of this frame (0.1.201, set_game_fg). Every generator interpolates (the MetalFX behaviour; the
    // extrapolation mode was removed in 0.1.235): `back` - how far back from the current frame towards the previous one
    // the generated frame lies, at the time it is shown.
    const uint32_t engine = game_fg::g_engine.load(std::memory_order_relaxed);
    const bool lsfg = engine == game_fg::kEngineLsfg;
    const double back = game_fg::interpolation_back();

    // The camera of this frame; it becomes the previous one for the next encode whatever happens below.
    const bool has_cam = f->has_world_to_view && f->has_view_to_clip;
    CameraWarp warp;
    const char* cam_why = nullptr;
    if (!has_cam) {
        cam_why = "no camera matrices";
    } else if (reset) {
        cam_why = "history reset by the game";
    } else if (!f->has_prev) {
        cam_why = "first frame of this interpolator";
    } else if (!camera_warp(f, warp, back)) {
        cam_why = warp.why;
    }
    // A cut (or odd matrices) between the frames: no generator has anything to go on.
    const bool cut = has_cam && f->has_prev && !reset && cam_why != nullptr;
    if (has_cam) {
        std::memcpy(f->prev_world_to_view, f->world_to_view, sizeof(f->world_to_view));
        std::memcpy(f->prev_view_to_clip, f->view_to_clip, sizeof(f->view_to_clip));
    }
    f->has_prev = has_cam;
    // When MetalFX Upscaler is off (FSR 2.1 / XeSS / TAA / no upscaler), snapshot depth + the velocity render pass's
    // RG16Float motion-vector texture (0x15eab19c) now so the motion-vector scatter + gather pipeline runs here too.
    fg_snap::from_interpolator(f, cb, n);
    // The depth / motion snapshot of this frame.
    fg_snap::View sv;
    const bool snap = fg_snap::lookup(f, n, src->vk_img.image, sv);
    // The previous colour of interpolation: our copy of the last encode's (0.1.205), else the game's texture.
    const PrevSrc pv = prev_source(f, n, reset);

    uint32_t made = 0;  // game_fg::Engine of what made the frame, 0 = a copy
    const char* why_copy = nullptr;
    auto note_fallback = [&](const char* what, const char* why) {
        static std::atomic<uint64_t> s_n{0};
        const uint64_t c = s_n.fetch_add(1, std::memory_order_relaxed) + 1;
        if (c <= 8 || (c & (c - 1)) == 0) {
            CYP_LOGI(kTag, "MTLFX frame interpolation #%llu: %s not used (%s; x%llu)", static_cast<unsigned long long>(n),
                     what, why, static_cast<unsigned long long>(c));
        }
    };
    if (reset || cut) {
        why_copy = cam_why;
        if (lsfg) framegen::reset_history();
    } else {
        if (lsfg) {
            const char* why = interpolate_lsfg(f, cb);
            g_lsfg_why.store(why, std::memory_order_relaxed);
            if (!why) {
                made = game_fg::kEngineLsfg;
            } else {
                game_fg::g_lsfg_fallbacks.fetch_add(1, std::memory_order_relaxed);
                note_fallback(framegen::engine_name(), why);
            }
        }
        if (!made && engine != game_fg::kEngineCamera && snap && sv.has_mv) {
            const char* why = interpolate_vectors(f, cb, sv, back, pv);
            if (!why) {
                made = game_fg::kEngineVectors;
            } else {
                note_fallback("motion vectors", why);
            }
        } else if (!made && engine == game_fg::kEngineVectors) {
            note_fallback("motion vectors", snap ? "the frame has no motion vectors (MetalFX upscaler off)"
                                                 : "no depth / motion snapshot of the frame");
        }
        if (!made) {
            if (cam_why) {
                why_copy = cam_why;
            } else {
                why_copy = interpolate_reproject(f, cb, warp, depth_source(f, snap ? &sv : nullptr), pv);
                if (!why_copy) made = game_fg::kEngineCamera;
            }
        }
    }
    // Interpolation reads this frame's colour as the previous one at the next encode (fg_hist).
    if (made == game_fg::kEngineVectors || made == game_fg::kEngineCamera) {
        (pv.own ? game_fg::g_prev_own : game_fg::g_prev_game).fetch_add(1, std::memory_order_relaxed);
    }
    auto remember = [&] {
        if (!lsfg) fg_hist::remember(f, cb, n);
    };
    if (made) {
        game_fg::g_made[made].fetch_add(1, std::memory_order_relaxed);
        game_fg::g_last_made.store(made, std::memory_order_relaxed);
        game_fg::trace_camera(game_fg::current_frame(), cam_why ? 0.0 : warp.move_m, cam_why ? 0.0 : warp.angle_deg,
                              back);
        g_stat_mtlfx_interp_warped.fetch_add(1, std::memory_order_relaxed);
        if (n < 6 || (n & 511) == 0) {
            static const char* const kBy[game_fg::kEngines] = {"copy", "camera reprojection", "motion vectors", "LSFG"};
            char sd[96];
            if (!snap) {
                std::snprintf(sd, sizeof(sd), "none (live textures)");
            } else {
                std::snprintf(sd, sizeof(sd), "%s (scaler encode %llu)", sv.tagged ? "of its own frame" : "newest",
                              static_cast<unsigned long long>(sv.index));
            }
            CYP_LOGI(kTag, "MTLFX frame interpolation #%llu: made by %s, between the frames, back from the real one "
                     "(%.2f of the step; turn %.2f deg, move %.3f m between the frames; present step %.1f ms) | "
                     "depth/motion snapshot: %s | previous colour: %s",
                     static_cast<unsigned long long>(n), kBy[made], back, cam_why ? 0.0 : warp.angle_deg,
                     cam_why ? 0.0 : warp.move_m, static_cast<double>(game_fg::present_step_ns()) / 1e6, sd,
                     made == game_fg::kEngineLsfg ? "not read"
                     : pv.own                     ? "our copy of the last frame"
                                                  : "the game's texture");
        }
        remember();
        return;
    }
    game_fg::g_made[0].fetch_add(1, std::memory_order_relaxed);
    game_fg::g_last_made.store(0, std::memory_order_relaxed);
    {
        // Why a frame is a copy: the first 8 times, then at powers of two.
        static std::atomic<uint64_t> s_copies{0};
        const uint64_t c = s_copies.fetch_add(1, std::memory_order_relaxed) + 1;
        if (c <= 8 || (c & (c - 1)) == 0) {
            CYP_LOGI(kTag, "MTLFX frame interpolation #%llu: copy of the current frame (%s; copies so far %llu)",
                     static_cast<unsigned long long>(n), why_copy, static_cast<unsigned long long>(c));
        }
    }
    interpolate_copy(f, cb);
    remember();
}

// The generated frame = the current frame (no reprojection possible). Caller checked color / output.
void interpolate_copy(CypMTLFXFrameInterpolator* f, CypMTLCommandBuffer* cb) {
    CypMTLTexture* src = f->color;
    CypMTLTexture* dst = f->output;
    const uint32_t sw = std::max(1u, src->vk_img.width >> src->view_base_mip);
    const uint32_t sh = std::max(1u, src->vk_img.height >> src->view_base_mip);
    const uint32_t dw = std::max(1u, dst->vk_img.width >> dst->view_base_mip);
    const uint32_t dh = std::max(1u, dst->vk_img.height >> dst->view_base_mip);
    const VkImageLayout src_after = tex_home_layout(src);
    const VkImageLayout dst_after = tex_home_layout(dst);
    RecGuard rg(cb);
    flush_compute_writes_locked(cb);
    VkCommandBuffer cmd = cb->cmd;
    cmd_transition_image(cmd, src->vk_img.image, VK_IMAGE_ASPECT_COLOR_BIT, src->vk_img.mip_levels,
                         src->vk_img.array_layers, layout_now(src->vk_img), VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    cmd_transition_image(cmd, dst->vk_img.image, VK_IMAGE_ASPECT_COLOR_BIT, dst->vk_img.mip_levels,
                         dst->vk_img.array_layers, layout_now(dst->vk_img), VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    if (src->vk_img.format == dst->vk_img.format && sw == dw && sh == dh) {
        VkImageCopy ic{};
        ic.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, src->view_base_mip, src->view_base_layer, 1};
        ic.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, dst->view_base_mip, dst->view_base_layer, 1};
        ic.extent = {sw, sh, 1};
        vkCmdCopyImage(cmd, src->vk_img.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, dst->vk_img.image,
                       VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &ic);
    } else {
        VkImageBlit ib{};
        ib.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, src->view_base_mip, src->view_base_layer, 1};
        ib.srcOffsets[1] = {static_cast<int32_t>(sw), static_cast<int32_t>(sh), 1};
        ib.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, dst->view_base_mip, dst->view_base_layer, 1};
        ib.dstOffsets[1] = {static_cast<int32_t>(dw), static_cast<int32_t>(dh), 1};
        vkCmdBlitImage(cmd, src->vk_img.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, dst->vk_img.image,
                       VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &ib, VK_FILTER_LINEAR);
    }
    cmd_transition_image(cmd, src->vk_img.image, VK_IMAGE_ASPECT_COLOR_BIT, src->vk_img.mip_levels,
                         src->vk_img.array_layers, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, src_after);
    cmd_transition_image(cmd, dst->vk_img.image, VK_IMAGE_ASPECT_COLOR_BIT, dst->vk_img.mip_levels,
                         dst->vk_img.array_layers, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, dst_after);
    set_layout(src->vk_img, src_after);
    set_layout(dst->vk_img, dst_after);
    cb->raster_owner = nullptr;
    g_stat_mtlfx_interp_copied.fetch_add(1, std::memory_order_relaxed);
}

}  // namespace mtlfx

namespace {  // the same unnamed namespace as their declarations in metal_runtime.cpp (cb_render_encoder_impl)
bool fg_snap_on() { return mtlfx::fg_snap::active(); }
bool fg_snap_watched(VkImage img) { return mtlfx::fg_snap::watched(img); }
void fg_snap_tag(CypMTLCommandBuffer* cb, VkImage color) { mtlfx::fg_snap::tag_color(cb, color); }
void fg_snap_note_velocity(CypMTLTexture* depth, CypMTLTexture* motion) { mtlfx::fg_snap::note_velocity(depth, motion); }
void fg_snap_note_velocity_viewport(uint32_t cw, uint32_t ch) { mtlfx::fg_snap::note_velocity_viewport(cw, ch); }
}  // namespace

std::string game_fg_status_text() {
    uint64_t made[game_fg::kEngines];
    uint64_t total = 0;
    for (uint32_t i = 0; i < game_fg::kEngines; ++i) {
        made[i] = game_fg::g_made[i].load(std::memory_order_relaxed);
        total += made[i];
    }
    if (total == 0) return "";
    // The fourth generator is LSFG (WFG and Win-FG could take its place 0.1.209-0.1.234).
    static const char* const kNow[game_fg::kEngines] = {"frame copy (nothing to generate)", "from the camera",
                                                        "from the game's motion vectors", nullptr};
    const uint32_t last = game_fg::g_last_made.load(std::memory_order_relaxed);
    const char* fg_name = framegen::engine_name();
    char buf[320];
    int len = std::snprintf(buf, sizeof(buf), "Now: %s%s. Total: camera %llu, vectors %llu, %s %llu, copies %llu",
                            last == game_fg::kEngineLsfg ? fg_name : kNow[last < game_fg::kEngines ? last : 0],
                            last == 0 ? "" : ", in between",
                            static_cast<unsigned long long>(made[1]), static_cast<unsigned long long>(made[2]), fg_name,
                            static_cast<unsigned long long>(made[3]), static_cast<unsigned long long>(made[0]));
    if (game_fg::g_engine.load(std::memory_order_relaxed) == game_fg::kEngineLsfg && last != game_fg::kEngineLsfg) {
        const char* why = mtlfx::g_lsfg_why.load(std::memory_order_relaxed);
        if (why && len > 0 && static_cast<size_t>(len) < sizeof(buf)) {
            std::snprintf(buf + len, sizeof(buf) - static_cast<size_t>(len), ". %s: %s", fg_name, why);
        }
    }
    return buf;
}
