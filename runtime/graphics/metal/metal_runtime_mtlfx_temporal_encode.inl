// --- SGSR 2: the second implementation of the temporal scaler (0.1.237) --------------------------------------------
// Snapdragon Game Super Resolution 2 (Qualcomm, BSD-3-Clause, THIRD_PARTY_NOTICES.md), its two-pass compute variant:
// shaders/sgsr2_convert.comp (input size: dilated motion, depth clip, simple tonemap, packed YCoCg) and
// shaders/sgsr2_upscale.comp (output size: 5-sample reconstruction, history clamp and blend); the changes made for the
// game are listed in their headers. Qualcomm's compute variant is the one built for HDR input (the game's colour is
// linear HDR); the fragment variant clamps with fixed offsets meant for 0..1 colour. No sharpening pass follows.
// The player picks it in the launcher or the in-game panel (set_mtlfx_upscaler); ours stays the default. Per scaler
// its images are made on the first SGSR 2 encode and kept, so switching back and forth costs nothing; images replaced
// after a size change go to the deferred release four SGSR 2 encodes later.
namespace sgsr2 {

constexpr uint32_t kConvertSpv[] = {
#include "shaders/sgsr2_convert.spv.inc"
};
constexpr uint32_t kUpscaleSpv[] = {
#include "shaders/sgsr2_upscale.spv.inc"
};

struct ConvertPush {
    float content[2], depth_rcp[2], mv_scale[2], mv_texel[2];
    float depth_mode, depth_sep, pre_exposure, pad;
};
static_assert(sizeof(ConvertPush) == 48, "push constant block must match sgsr2_convert.comp");

struct UpscalePush {
    float render[2], inter_rcp[2], display[2], jitter[2];
    float pre_exposure, min_lerp, reset, pad;
};
static_assert(sizeof(UpscalePush) == 48, "push constant block must match sgsr2_upscale.comp");

// Values of the original's uniform block that the MetalFX scaler is not given (docs/workarounds.md):
//   Kfov = tan(horizontal field of view / 2): MetalFX passes no camera; the game's default 80 degrees is assumed. It
//          only scales the depth-clip threshold.
//   preExposure = 1: the original wants previous / current pre-exposure; the game sets 1.0 every frame
//          (logs 194215, 212611, 213434), so the ratio is 1.
//   MinLerpContribution = 0.3: how much unclamped history a pixel without motion keeps; Qualcomm gives no value.
constexpr float kKsep = 1.37e-05f;  // the original's constant
constexpr float kKfov = 0.8391f;    // tan(40 degrees)
constexpr float kPreExposure = 1.0f;
constexpr float kMinLerp = 0.3f;

enum Pass : uint32_t { kConvert = 0, kUpscale = 1, kPasses = 2 };

std::mutex g_pmtx;
VkDevice g_dev = VK_NULL_HANDLE;
bool g_ready = false, g_failed = false;
VkDescriptorSetLayout g_dsl = VK_NULL_HANDLE;
VkPipelineLayout g_layout = VK_NULL_HANDLE;
VkPipeline g_pipe[kPasses]{};
VkDescriptorPool g_pool = VK_NULL_HANDLE;
VkDescriptorSet g_sets[kPasses][kSetRing]{};
std::atomic<uint32_t> g_set_next{0};

struct Retired {
    vk::VkAllocatedImage img;
    VkImageView view;
    uint64_t epoch;
};
std::mutex g_rmtx;
std::vector<Retired> g_retired;
std::atomic<uint64_t> g_epoch{0};  // SGSR 2 encodes so far

// Both passes: bindings 0-2 sampled images, 3-4 storage images; one push block of 48 bytes. Needs ensure_pipeline()
// (its samplers) first.
bool ensure() {
    std::lock_guard lock(g_pmtx);
    VkDevice dev = g_vk->device();
    if (g_dev != dev) {
        g_dev = dev;
        g_ready = g_failed = false;
        g_dsl = VK_NULL_HANDLE;
        g_layout = VK_NULL_HANDLE;
        g_pool = VK_NULL_HANDLE;
        for (VkPipeline& p : g_pipe) p = VK_NULL_HANDLE;
        g_set_next.store(0, std::memory_order_relaxed);
    }
    if (g_ready) return true;
    if (g_failed) return false;
    g_failed = true;  // until everything below succeeds
    const VkFormatFeatureFlags need = VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT;
    const VkFormatFeatureFlags u32 = vk_format_features(VK_FORMAT_R32_UINT);
    const VkFormatFeatureFlags f16 = vk_format_features(VK_FORMAT_R16G16B16A16_SFLOAT);
    if ((u32 & need) != need || (f16 & need) != need || !(f16 & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT)) {
        CYP_LOGE(kTag, "MTLFX SGSR 2: R32_UINT / RGBA16F lack storage or sampling (features 0x%x / 0x%x); the "
                 "temporal scaler stays ours", static_cast<unsigned>(u32), static_cast<unsigned>(f16));
        return false;
    }
    VkDescriptorSetLayoutBinding b[5]{};
    VkDescriptorBindingFlags bf[5]{};
    for (uint32_t i = 0; i < 5; ++i) {
        b[i] = {i, i < 3 ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1,
                VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
        bf[i] = VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT;
    }
    VkDescriptorSetLayoutBindingFlagsCreateInfo dbf{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO};
    dbf.bindingCount = 5;
    dbf.pBindingFlags = bf;
    VkDescriptorSetLayoutCreateInfo dlci{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    dlci.pNext = &dbf;
    dlci.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT;
    dlci.bindingCount = 5;
    dlci.pBindings = b;
    bool ok = vkCreateDescriptorSetLayout(dev, &dlci, nullptr, &g_dsl) == VK_SUCCESS;
    if (ok) {
        VkPushConstantRange pcr{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(ConvertPush)};
        VkPipelineLayoutCreateInfo plci{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, nullptr, 0, 1, &g_dsl, 1, &pcr};
        ok = vkCreatePipelineLayout(dev, &plci, nullptr, &g_layout) == VK_SUCCESS;
    }
    VkShaderModule sm[kPasses]{};
    if (ok) {
        const uint32_t* code[kPasses] = {kConvertSpv, kUpscaleSpv};
        const size_t size[kPasses] = {sizeof(kConvertSpv), sizeof(kUpscaleSpv)};
        for (uint32_t i = 0; i < kPasses && ok; ++i) {
            VkShaderModuleCreateInfo smci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
            smci.codeSize = size[i];
            smci.pCode = code[i];
            ok = vkCreateShaderModule(dev, &smci, nullptr, &sm[i]) == VK_SUCCESS;
        }
    }
    if (ok) {
        VkComputePipelineCreateInfo cpci[kPasses]{};
        for (uint32_t i = 0; i < kPasses; ++i) {
            cpci[i].sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
            cpci[i].stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT,
                             sm[i], "main", nullptr};
            cpci[i].layout = g_layout;
        }
        ok = vkCreateComputePipelines(dev, g_vk->pipeline_cache(), kPasses, cpci, nullptr, g_pipe) == VK_SUCCESS;
    }
    for (VkShaderModule m : sm) {
        if (m != VK_NULL_HANDLE) vkDestroyShaderModule(dev, m, nullptr);
    }
    if (ok) {
        const VkDescriptorPoolSize ps[2] = {{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 3 * kPasses * kSetRing},
                                            {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 2 * kPasses * kSetRing}};
        VkDescriptorPoolCreateInfo dpci{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        dpci.flags = VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT;
        dpci.maxSets = kPasses * kSetRing;
        dpci.poolSizeCount = 2;
        dpci.pPoolSizes = ps;
        ok = vkCreateDescriptorPool(dev, &dpci, nullptr, &g_pool) == VK_SUCCESS;
    }
    for (uint32_t i = 0; i < kPasses && ok; ++i) {
        VkDescriptorSetLayout layouts[kSetRing];
        for (VkDescriptorSetLayout& l : layouts) l = g_dsl;
        VkDescriptorSetAllocateInfo dsai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, nullptr, g_pool, kSetRing, layouts};
        ok = vkAllocateDescriptorSets(dev, &dsai, g_sets[i]) == VK_SUCCESS;
    }
    if (!ok) {
        CYP_LOGE(kTag, "MTLFX SGSR 2: Vulkan pipeline / descriptor setup failed; the temporal scaler stays ours");
        return false;
    }
    g_failed = false;
    g_ready = true;
    CYP_LOGI(kTag, "MTLFX SGSR 2: 2-pass compute pipeline ready (convert %zu + upscale %zu bytes of SPIR-V)",
             sizeof(kConvertSpv), sizeof(kUpscaleSpv));
    return true;
}

// An image (layout UNDEFINED) with a 2D-array view for the shaders.
bool make_image(uint32_t w, uint32_t h, VkFormat fmt, VkImageUsageFlags usage, vk::VkAllocatedImage& img,
                VkImageView& view, const char* what) {
    if (!g_vk->create_image(w, h, 1, 1, fmt, usage, VK_IMAGE_ASPECT_COLOR_BIT, img)) {
        CYP_LOGE(kTag, "MTLFX SGSR 2: %s image %ux%u (VkFormat %d) creation failed", what, w, h, static_cast<int>(fmt));
        img = {};
        return false;
    }
    img.current_layout = VK_IMAGE_LAYOUT_UNDEFINED;
    view = create_2d_array_view(img.image, fmt, VK_IMAGE_ASPECT_COLOR_BIT, 1, 1);
    if (view == VK_NULL_HANDLE) {
        CYP_LOGE(kTag, "MTLFX SGSR 2: %s view creation failed", what);
        return false;  // the image stays in `img` and is retired with it later
    }
    return true;
}

// Hands an image to the deferred release (it goes once the command buffers submitted so far are done).
void release_now(Retired& r) {
    DeferredRelease d;
    d.ticket = make_retire_ticket();
    d.image = r.img.image;
    d.owner.memory = r.img.memory;
    d.owner.alloc_bytes = r.img.alloc_bytes;
    d.owner.suballoc = r.img.suballoc;
    if (r.img.view != VK_NULL_HANDLE) d.owner.views.push_back(r.img.view);
    if (r.view != VK_NULL_HANDLE) d.owner.views.push_back(r.view);
    std::lock_guard lock(g_release_mtx);
    g_releases.push_back(std::move(d));
}

// A replaced image may still be used by a command buffer that is being recorded: it waits four encodes.
void retire(vk::VkAllocatedImage& img, VkImageView& view) {
    if (img.image != VK_NULL_HANDLE) {
        std::lock_guard lock(g_rmtx);
        g_retired.push_back({img, view, g_epoch.load(std::memory_order_relaxed)});
    }
    img = {};
    view = VK_NULL_HANDLE;
}

void sweep() {
    const uint64_t e = g_epoch.fetch_add(1, std::memory_order_relaxed) + 1;
    std::lock_guard lock(g_rmtx);
    for (size_t i = 0; i < g_retired.size();) {
        if (g_retired[i].epoch + 4 <= e) {
            release_now(g_retired[i]);
            g_retired[i] = g_retired.back();
            g_retired.pop_back();
        } else {
            ++i;
        }
    }
}

// The scaler's images for an input frame of up to in_w x in_h texels (one more column / row is added here) and an
// output of out_w x out_h; `need_out` = the output texture is no storage texture.
bool ensure_images(CypMTLFXScaler* s, uint32_t in_w, uint32_t in_h, uint32_t out_w, uint32_t out_h, bool need_out) {
    const VkImageUsageFlags st = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    if (s->sg_hist[0].image == VK_NULL_HANDLE || s->sg_hist[1].image == VK_NULL_HANDLE ||
        s->sg_hist_view[0] == VK_NULL_HANDLE || s->sg_hist_view[1] == VK_NULL_HANDLE || s->sg_hist_w != out_w ||
        s->sg_hist_h != out_h) {
        for (int i = 0; i < 2; ++i) retire(s->sg_hist[i], s->sg_hist_view[i]);
        s->sg_hist_valid = false;
        s->sg_hist_w = s->sg_hist_h = 0;
        for (int i = 0; i < 2; ++i) {
            if (!make_image(out_w, out_h, VK_FORMAT_R16G16B16A16_SFLOAT, st | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                            s->sg_hist[i], s->sg_hist_view[i], "history")) {
                return false;
            }
        }
        s->sg_hist_w = out_w;
        s->sg_hist_h = out_h;
    }
    const uint32_t iw = in_w + 1, ih = in_h + 1;
    if (s->sg_mdc.image == VK_NULL_HANDLE || s->sg_luma.image == VK_NULL_HANDLE || s->sg_mdc_view == VK_NULL_HANDLE ||
        s->sg_luma_view == VK_NULL_HANDLE || s->sg_in_w < iw || s->sg_in_h < ih) {
        const uint32_t nw = std::max(iw, s->sg_in_w), nh = std::max(ih, s->sg_in_h);
        retire(s->sg_mdc, s->sg_mdc_view);
        retire(s->sg_luma, s->sg_luma_view);
        s->sg_in_w = s->sg_in_h = 0;
        if (!make_image(nw, nh, VK_FORMAT_R16G16B16A16_SFLOAT, st, s->sg_mdc, s->sg_mdc_view, "motion / depth clip") ||
            !make_image(nw, nh, VK_FORMAT_R32_UINT, st, s->sg_luma, s->sg_luma_view, "YCoCg colour")) {
            return false;
        }
        s->sg_in_w = nw;
        s->sg_in_h = nh;
    }
    if (need_out && (s->sg_out.image == VK_NULL_HANDLE || s->sg_out_view == VK_NULL_HANDLE || s->sg_out_w != out_w ||
                     s->sg_out_h != out_h)) {
        retire(s->sg_out, s->sg_out_view);
        s->sg_out_w = s->sg_out_h = 0;
        if (!make_image(out_w, out_h, VK_FORMAT_R16G16B16A16_SFLOAT,
                        VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
                        s->sg_out, s->sg_out_view, "output")) {
            return false;
        }
        s->sg_out_w = out_w;
        s->sg_out_h = out_h;
    }
    return true;
}

void to_general(VkCommandBuffer cmd, vk::VkAllocatedImage& img) {
    if (img.image == VK_NULL_HANDLE || img.current_layout == VK_IMAGE_LAYOUT_GENERAL) return;
    cmd_transition_image(cmd, img.image, VK_IMAGE_ASPECT_COLOR_BIT, 1, 1, VK_IMAGE_LAYOUT_UNDEFINED,
                         VK_IMAGE_LAYOUT_GENERAL);
    img.current_layout = VK_IMAGE_LAYOUT_GENERAL;
}

// Records SGSR 2 for a temporal scaler with motion vectors. False = nothing recorded (pipeline or images could not be
// made): the caller then runs ours for this frame.
bool encode(CypMTLFXScaler* s, CypMTLCommandBuffer* cb, CypMTLTexture* motion, CypMTLTexture* depth, bool direct_out,
            uint32_t cw, uint32_t ch, uint32_t out_w, uint32_t out_h) {
    if (!ensure()) return false;
    sweep();
    if (!ensure_images(s, cw, ch, out_w, out_h, !direct_out)) return false;
    const bool use_depth = depth && depth->array_view != VK_NULL_HANDLE && depth->width > 0 && depth->height > 0;
    const bool reset = s->reset || !s->sg_hist_valid;

    // Full-size motion vectors (motion texture of the output's size, not the colour's): as in mtlfx_upscale.comp.
    const bool mv_fullres = std::abs(static_cast<float>(motion->width) - static_cast<float>(out_w)) < 1.0f &&
                            std::abs(static_cast<float>(motion->height) - static_cast<float>(out_h)) < 1.0f &&
                            std::abs(static_cast<float>(motion->width) - static_cast<float>(s->color->width)) > 1.0f;
    ConvertPush cp{};
    cp.content[0] = static_cast<float>(cw);
    cp.content[1] = static_cast<float>(ch);
    cp.depth_rcp[0] = use_depth ? 1.0f / static_cast<float>(depth->width) : 1.0f;
    cp.depth_rcp[1] = use_depth ? 1.0f / static_cast<float>(depth->height) : 1.0f;
    cp.mv_scale[0] = s->mv_scale_x;
    cp.mv_scale[1] = s->mv_scale_y;
    cp.mv_texel[0] = mv_fullres ? static_cast<float>(out_w) / static_cast<float>(cw) : 1.0f;
    cp.mv_texel[1] = mv_fullres ? static_cast<float>(out_h) / static_cast<float>(ch) : 1.0f;
    cp.depth_mode = use_depth ? (s->depth_reversed ? 1.0f : -1.0f) : 0.0f;
    cp.depth_sep = kKsep * kKfov * std::sqrt(static_cast<float>(cw) * cw + static_cast<float>(ch) * ch);
    cp.pre_exposure = kPreExposure;

    UpscalePush up{};
    up.render[0] = static_cast<float>(cw);
    up.render[1] = static_cast<float>(ch);
    up.inter_rcp[0] = 1.0f / static_cast<float>(s->sg_in_w);
    up.inter_rcp[1] = 1.0f / static_cast<float>(s->sg_in_h);
    up.display[0] = static_cast<float>(out_w);
    up.display[1] = static_cast<float>(out_h);
    // MetalFX's jitter is where the input texel was sampled (texel centre + jitter); SGSR's (FSR 2's) is the shift of
    // the image (texel centre - jitter): the same offset with the opposite sign. mtlfx_upscale.comp reads it the
    // MetalFX way (docs/workarounds.md).
    up.jitter[0] = -s->jitter_x;
    up.jitter[1] = -s->jitter_y;
    up.pre_exposure = kPreExposure;
    up.min_lerp = kMinLerp;
    up.reset = reset ? 1.0f : 0.0f;

    const uint64_t n = s->encodes++;
    g_stat_mtlfx_temporal.fetch_add(1, std::memory_order_relaxed);
    if (n < 4 || (n & 1023) == 0) {
        char c[64], m[64], d[64], o[64];
        CYP_LOGI(kTag,
                 "MTLFX encode #%llu temporal SGSR 2: color=%s depth=%s(rev=%d) motion=%s%s output=%s content=%ux%u "
                 "out=%ux%u jitter=(%.3f,%.3f) mvscale=(%.3f,%.3f) preExposure(game)=%.3f reset=%d write=%s",
                 static_cast<unsigned long long>(n), tex_desc(s->color, c, sizeof(c)), tex_desc(depth, d, sizeof(d)),
                 s->depth_reversed ? 1 : 0, tex_desc(motion, m, sizeof(m)), mv_fullres ? "(full size)" : "",
                 tex_desc(s->output, o, sizeof(o)), cw, ch, out_w, out_h, s->jitter_x, s->jitter_y, s->mv_scale_x,
                 s->mv_scale_y, s->pre_exposure, reset ? 1 : 0, direct_out ? "storage" : "blit");
    }

    const uint32_t slot = g_set_next.fetch_add(1, std::memory_order_relaxed) % kSetRing;
    VkDescriptorSet set_c = g_sets[kConvert][slot];
    VkDescriptorSet set_u = g_sets[kUpscale][slot];
    const uint32_t rd = s->sg_hist_cur;
    const uint32_t wr = rd ^ 1u;
    const VkDescriptorImageInfo color_ii{g_nearest_sampler, s->color->array_view, tex_home_layout(s->color)};
    VkDescriptorImageInfo ii[10]{};
    ii[0] = color_ii;
    ii[1] = use_depth ? VkDescriptorImageInfo{g_nearest_sampler, depth->array_view, tex_home_layout(depth)} : color_ii;
    ii[2] = {g_nearest_sampler, motion->array_view, tex_home_layout(motion)};
    ii[3] = {VK_NULL_HANDLE, s->sg_mdc_view, VK_IMAGE_LAYOUT_GENERAL};
    ii[4] = {VK_NULL_HANDLE, s->sg_luma_view, VK_IMAGE_LAYOUT_GENERAL};
    ii[5] = {g_linear_sampler, s->sg_hist_view[rd], VK_IMAGE_LAYOUT_GENERAL};
    ii[6] = {g_linear_sampler, s->sg_mdc_view, VK_IMAGE_LAYOUT_GENERAL};
    ii[7] = {g_nearest_sampler, s->sg_luma_view, VK_IMAGE_LAYOUT_GENERAL};
    ii[8] = {VK_NULL_HANDLE, direct_out ? s->output->storage_view : s->sg_out_view, VK_IMAGE_LAYOUT_GENERAL};
    ii[9] = {VK_NULL_HANDLE, s->sg_hist_view[wr], VK_IMAGE_LAYOUT_GENERAL};
    VkWriteDescriptorSet writes[10]{};
    for (uint32_t i = 0; i < 10; ++i) {
        const uint32_t binding = i % 5;
        writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[i].dstSet = i < 5 ? set_c : set_u;
        writes[i].dstBinding = binding;
        writes[i].descriptorCount = 1;
        writes[i].descriptorType = binding < 3 ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
        writes[i].pImageInfo = &ii[i];
    }
    vkUpdateDescriptorSets(g_vk->device(), 10, writes, 0, nullptr);

    RecGuard rg(cb);
    upload_run_close_locked(cb);
    VkCommandBuffer cmd = cb->cmd;
    interp_to_home(cmd, s->color);
    interp_to_home(cmd, motion);
    if (use_depth) interp_to_home(cmd, depth);
    if (direct_out) interp_to_home(cmd, s->output);
    to_general(cmd, s->sg_mdc);
    to_general(cmd, s->sg_luma);
    if (!direct_out) to_general(cmd, s->sg_out);
    for (int i = 0; i < 2; ++i) to_general(cmd, s->sg_hist[i]);
    if (!s->sg_hist_valid) {
        // New history: its weight channel (w) is read before anything is written there, so it starts at zero.
        const VkClearColorValue zero{};
        const VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        for (int i = 0; i < 2; ++i) {
            vkCmdClearColorImage(cmd, s->sg_hist[i].image, VK_IMAGE_LAYOUT_GENERAL, &zero, 1, &range);
        }
    }

    // Earlier command-buffer writes (the game's inputs, the clear) before pass 1.
    VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    mb.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |
                       VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT | VK_ACCESS_HOST_WRITE_BIT;
    mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
    vkCmdPipelineBarrier(cmd,
                         VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT |
                             VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT |
                             VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_HOST_BIT,
                         VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);

    // Pass 1, Convert: the frame plus one column and row.
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, g_pipe[kConvert]);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, g_layout, 0, 1, &set_c, 0, nullptr);
    vkCmdPushConstants(cmd, g_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(cp), &cp);
    vkCmdDispatch(cmd, (cw + 1 + 7) / 8, (ch + 1 + 7) / 8, 1);

    VkMemoryBarrier mb2{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    mb2.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    mb2.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &mb2, 0,
                         nullptr, 0, nullptr);

    // Pass 2, Upscale: output and history.
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, g_pipe[kUpscale]);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, g_layout, 0, 1, &set_u, 0, nullptr);
    vkCmdPushConstants(cmd, g_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(up), &up);
    vkCmdDispatch(cmd, (out_w + 7) / 8, (out_h + 7) / 8, 1);

    cb->compute_desc_bound = false;
    if (!direct_out) copy_to_output(cmd, s->sg_out.image, s->output, out_w, out_h);
    cenc_finish_dispatch(cmd);
    // Its own row in the GPU profile ("GPU top"), apart from ours.
    if (bc_wanted(cb)) {
        char d[96];
        std::snprintf(d, sizeof(d), "MetalFX temporal upscale SGSR 2 %ux%u->%ux%u", cw, ch, out_w, out_h);
        breadcrumb(cb, cmd, d);
    }
    s->sg_hist_cur = wr;
    s->sg_hist_valid = true;
    s->reset = false;
    return true;
}

}  // namespace sgsr2

void encode(CypMTLFXScaler* s, CypMTLCommandBuffer* cb) {
    static std::atomic<uint32_t> s_err{0};
    auto fail = [&](const char* why) {
        if (s_err.fetch_add(1, std::memory_order_relaxed) < 16) {
            CYP_LOGE(kTag, "MTLFX encodeToCommandBuffer skipped (%s scaler, encode %llu): %s",
                     s->temporal ? "temporal" : "spatial", static_cast<unsigned long long>(s->encodes), why);
        }
    };
    if (!cb || cb->cmd == VK_NULL_HANDLE) return fail("no command buffer");
    if (!s->color || s->color->array_view == VK_NULL_HANDLE) return fail("no color texture (or color has no 2D view)");
    if (!s->output || s->output->vk_img.image == VK_NULL_HANDLE) return fail("no output texture");
    fg_snap::from_scaler(s, cb);  // the game's frame generation: this frame's depth / motion (before the RecGuard)
    if (!ensure_pipeline()) return fail("pipeline unavailable");
    const uint32_t out_w = static_cast<uint32_t>(s->output->width);
    const uint32_t out_h = static_cast<uint32_t>(s->output->height);

    const bool direct_out = s->output->storage && s->output->storage_view != VK_NULL_HANDLE;
    if (!direct_out && !(vk_format_features(s->output->vk_img.format) & VK_FORMAT_FEATURE_BLIT_DST_BIT)) {
        return fail("output is neither a storage image nor a blit destination");
    }
    CypMTLTexture* motion = s->temporal ? s->motion : nullptr;
    CypMTLTexture* depth = s->temporal ? s->depth : nullptr;
    CypMTLTexture* reactive = s->temporal ? s->reactive : nullptr;
    const bool use_motion = motion && motion->array_view != VK_NULL_HANDLE;
    const bool use_depth = use_motion && depth && depth->array_view != VK_NULL_HANDLE;
    const bool use_reactive = reactive && reactive->array_view != VK_NULL_HANDLE;

    const float cw = static_cast<float>(s->content_w ? s->content_w : (s->desc.in_w ? s->desc.in_w : s->color->width));
    const float chh = static_cast<float>(s->content_h ? s->content_h : (s->desc.in_h ? s->desc.in_h : s->color->height));
    if (s->temporal) {
        // The game's FSR 3 frame generation over this upscaler (the runner's hook, 0.1.247): the sizes FSR 3's own
        // upscaler pass would have stored for it.
        if (const MtlfxTemporalHook hook = g_temporal_hook.load(std::memory_order_acquire)) {
            hook(static_cast<uint32_t>(s->desc.in_w ? s->desc.in_w : s->color->width),
                 static_cast<uint32_t>(s->desc.in_h ? s->desc.in_h : s->color->height), static_cast<uint32_t>(cw),
                 static_cast<uint32_t>(chh), out_w, out_h);
        }
    }

    // The player's choice of implementation (set_mtlfx_upscaler). Each keeps its own history, valid only while it
    // runs without the other in between.
    if (s->temporal) {
        const uint32_t impl = g_impl.load(std::memory_order_relaxed);
        if (impl != s->impl) {
            CYP_LOGI(kTag, "MTLFX temporal scaler (encode %llu): %s -> %s, history restarts",
                     static_cast<unsigned long long>(s->encodes), kImplNames[s->impl], kImplNames[impl]);
            s->impl = impl;
            s->hist_valid = false;
            s->sg_hist_valid = false;
        }
        if (impl == kImplSgsr2) {
            const auto frame_dim = [](float content, uint64_t tex) {
                return static_cast<uint32_t>(std::clamp<uint64_t>(static_cast<uint64_t>(content), 1, std::max<uint64_t>(tex, 1)));
            };
            const uint32_t icw = frame_dim(cw, s->color->width), ich = frame_dim(chh, s->color->height);
            if (use_motion && sgsr2::encode(s, cb, motion, depth, direct_out, icw, ich, out_w, out_h)) {
                s->hist_valid = false;
                note_temporal(kImplSgsr2, icw, ich, out_w, out_h);
                return;
            }
            static std::atomic<uint32_t> s_fallback{0};
            if (s_fallback.fetch_add(1, std::memory_order_relaxed) < 8) {
                CYP_LOGW(kTag, "MTLFX SGSR 2 chosen but not possible for encode %llu (%s): ours runs",
                         static_cast<unsigned long long>(s->encodes),
                         use_motion ? "pipeline or images unavailable, see above" : "the game set no motion texture");
            }
        }
        s->sg_hist_valid = false;
    }
    if (!ensure_history(s, out_w, out_h)) return fail("history unavailable");
    const bool use_history = s->temporal && s->hist_valid && !s->reset;

    UpscalePush pc{};
    pc.content[0] = cw;
    pc.content[1] = chh;
    pc.color[0] = static_cast<float>(s->color->width);
    pc.color[1] = static_cast<float>(s->color->height);
    pc.motion[0] = use_motion ? static_cast<float>(motion->width) : 1.0f;
    pc.motion[1] = use_motion ? static_cast<float>(motion->height) : 1.0f;
    pc.depth[0] = use_depth ? static_cast<float>(depth->width) : 1.0f;
    pc.depth[1] = use_depth ? static_cast<float>(depth->height) : 1.0f;
    pc.reactive[0] = use_reactive ? static_cast<float>(reactive->width) : 1.0f;
    pc.reactive[1] = use_reactive ? static_cast<float>(reactive->height) : 1.0f;
    pc.out[0] = static_cast<float>(out_w);
    pc.out[1] = static_cast<float>(out_h);
    pc.jitter[0] = s->jitter_x;
    pc.jitter[1] = s->jitter_y;
    pc.mscale[0] = s->mv_scale_x;
    pc.mscale[1] = s->mv_scale_y;
    pc.history_weight = use_history ? kHistoryWeight : 0.0f;
    pc.use_motion = use_motion ? 1.0f : 0.0f;
    pc.depth_mode = use_depth ? (s->depth_reversed ? 1.0f : -1.0f) : 0.0f;
    pc.use_reactive = use_reactive ? 1.0f : 0.0f;

    RcasPush rpc{};
    rpc.out[0] = static_cast<int32_t>(out_w);
    rpc.out[1] = static_cast<int32_t>(out_h);
    rpc.sharp = kRcasSharp;
    rpc.pad = 0.0f;

    const uint64_t n = s->encodes++;
    (s->temporal ? g_stat_mtlfx_temporal : g_stat_mtlfx_spatial).fetch_add(1, std::memory_order_relaxed);
    if (n < 4 || (n & 1023) == 0) {
        char c[64], m[64], d[64], r[64], o[64];
        CYP_LOGI(kTag,
                 "MTLFX encode #%llu %s: color=%s depth=%s(rev=%d) motion=%s reactive=%s output=%s "
                 "content=%.0fx%.0f in=%llux%llu out=%ux%u jitter=(%.3f,%.3f) mvscale=(%.3f,%.3f) "
                 "preExposure=%.3f reset=%d history=%d write=%s",
                 static_cast<unsigned long long>(n), s->temporal ? "temporal" : "spatial",
                 tex_desc(s->color, c, sizeof(c)), tex_desc(depth, d, sizeof(d)), s->depth_reversed ? 1 : 0,
                 tex_desc(motion, m, sizeof(m)), tex_desc(reactive, r, sizeof(r)), tex_desc(s->output, o, sizeof(o)),
                 cw, chh, static_cast<unsigned long long>(s->desc.in_w), static_cast<unsigned long long>(s->desc.in_h),
                 out_w, out_h, s->jitter_x, s->jitter_y, s->mv_scale_x, s->mv_scale_y, s->pre_exposure,
                 s->reset ? 1 : 0, use_history ? 1 : 0, direct_out ? "storage" : "blit");
    }

    const uint32_t slot = g_set_next.fetch_add(1, std::memory_order_relaxed) % kSetRing;
    VkDescriptorSet set1 = g_sets[slot];
    VkDescriptorSet set2 = g_rcas_sets[slot];
    const uint32_t rd = s->hist_cur;
    const uint32_t wr = rd ^ 1u;

    const VkDescriptorImageInfo color_ii{g_linear_sampler, s->color->array_view, tex_home_layout(s->color)};
    const VkDescriptorImageInfo color_near_ii{g_nearest_sampler, s->color->array_view, tex_home_layout(s->color)};
    VkDescriptorImageInfo ii1[6]{};
    ii1[0] = color_ii;
    ii1[1] = use_motion ? VkDescriptorImageInfo{g_nearest_sampler, motion->array_view, tex_home_layout(motion)} : color_near_ii;
    ii1[2] = use_depth ? VkDescriptorImageInfo{g_nearest_sampler, depth->array_view, tex_home_layout(depth)} : color_near_ii;
    ii1[3] = use_reactive ? VkDescriptorImageInfo{g_linear_sampler, reactive->array_view, tex_home_layout(reactive)} : color_ii;
    ii1[4] = {g_linear_sampler, s->hist_view[rd], VK_IMAGE_LAYOUT_GENERAL};
    ii1[5] = {VK_NULL_HANDLE, s->hist_view[wr], VK_IMAGE_LAYOUT_GENERAL};

    VkDescriptorImageInfo ii2[2]{};
    ii2[0] = {g_nearest_sampler, s->hist_view[wr], VK_IMAGE_LAYOUT_GENERAL};
    // When !direct_out, Pass 1 has already finished reading hist[rd], so Pass 2 sharpens into hist[rd] for the blit,
    // keeping hist[wr] unsharpened for next frame's temporal history.
    ii2[1] = {VK_NULL_HANDLE, direct_out ? s->output->storage_view : s->hist_view[rd], VK_IMAGE_LAYOUT_GENERAL};

    VkWriteDescriptorSet writes[8]{};
    for (uint32_t i = 0; i < 6; ++i) {
        writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[i].dstSet = set1;
        writes[i].dstBinding = i;
        writes[i].descriptorCount = 1;
        writes[i].descriptorType = i < 5 ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
        writes[i].pImageInfo = &ii1[i];
    }
    for (uint32_t i = 0; i < 2; ++i) {
        writes[6 + i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[6 + i].dstSet = set2;
        writes[6 + i].dstBinding = i;
        writes[6 + i].descriptorCount = 1;
        writes[6 + i].descriptorType = i == 0 ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
        writes[6 + i].pImageInfo = &ii2[i];
    }
    vkUpdateDescriptorSets(g_vk->device(), 8, writes, 0, nullptr);

    RecGuard rg(cb);
    upload_run_close_locked(cb);
    VkCommandBuffer cmd = cb->cmd;
    interp_to_home(cmd, s->color);
    if (use_motion) interp_to_home(cmd, motion);
    if (use_depth) interp_to_home(cmd, depth);
    if (use_reactive) interp_to_home(cmd, reactive);
    if (direct_out) interp_to_home(cmd, s->output);
    for (int i = 0; i < 2; ++i) {
        if (s->hist[i].current_layout != VK_IMAGE_LAYOUT_GENERAL) {
            cmd_transition_image(cmd, s->hist[i].image, VK_IMAGE_ASPECT_COLOR_BIT, 1, 1, VK_IMAGE_LAYOUT_UNDEFINED,
                                 VK_IMAGE_LAYOUT_GENERAL);
            s->hist[i].current_layout = VK_IMAGE_LAYOUT_GENERAL;
        }
    }

    // Order earlier command-buffer writes before Pass 1.
    VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    mb.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |
                       VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT | VK_ACCESS_HOST_WRITE_BIT;
    mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
    vkCmdPipelineBarrier(cmd,
                         VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT |
                             VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT |
                             VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_HOST_BIT,
                         VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);

    const uint32_t gx = (out_w + 7) / 8;
    const uint32_t gy = (out_h + 7) / 8;

    // Pass 1: Temporal / spatial upscale -> hist[wr].
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, g_pipe);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, g_layout, 0, 1, &set1, 0, nullptr);
    vkCmdPushConstants(cmd, g_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), &pc);
    vkCmdDispatch(cmd, gx, gy, 1);

    // Barrier between Pass 1 (writes hist[wr]) and Pass 2 (samples hist[wr]).
    VkMemoryBarrier mb_rcas{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    mb_rcas.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    mb_rcas.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1,
                         &mb_rcas, 0, nullptr, 0, nullptr);

    // Pass 2: HDR-safe RCAS sharpening -> output (or hist[rd] when !direct_out).
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, g_rcas_pipe);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, g_rcas_layout, 0, 1, &set2, 0, nullptr);
    vkCmdPushConstants(cmd, g_rcas_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(rpc), &rpc);
    vkCmdDispatch(cmd, gx, gy, 1);

    cb->compute_desc_bound = false;
    if (!direct_out) copy_to_output(cmd, s->hist[rd].image, s->output, out_w, out_h);
    cenc_finish_dispatch(cmd);
    // Its own unit in the GPU profile ("GPU top"): before, its time went to whatever the game recorded next. The span
    // starts at the game's previous breadcrumb, so with frame generation it includes the depth / motion snapshot.
    if (bc_wanted(cb)) {
        char d[96];
        std::snprintf(d, sizeof(d), "MetalFX %s %ux%u->%ux%u", s->temporal ? "temporal upscale" : "spatial upscale",
                      static_cast<unsigned>(cw), static_cast<unsigned>(chh), out_w, out_h);
        breadcrumb(cb, cmd, d);
    }
    s->hist_cur = wr;
    s->hist_valid = true;
    s->reset = false;
    if (s->temporal) note_temporal(kImplOurs, static_cast<uint32_t>(cw), static_cast<uint32_t>(chh), out_w, out_h);
}

}  // namespace mtlfx

void set_mtlfx_upscaler(uint32_t impl) {
    if (impl > mtlfx::kImplSgsr2) impl = mtlfx::kImplOurs;
    const uint32_t prev = mtlfx::g_impl.exchange(impl, std::memory_order_relaxed);
    if (prev != impl) {
        CYP_LOGI(kTag, "MetalFX temporal upscaler: %s -> %s (from the next encode)", mtlfx::kImplNames[prev],
                 mtlfx::kImplNames[impl]);
    }
}

void set_mtlfx_temporal_hook(MtlfxTemporalHook hook) {
    mtlfx::g_temporal_hook.store(hook, std::memory_order_release);
}

void get_mtlfx_upscale_state(MtlfxUpscaleState& out) {
    const int64_t last = mtlfx::g_last_temporal_ns.load(std::memory_order_relaxed);
    const uint64_t v = mtlfx::g_last_sizes.load(std::memory_order_relaxed);
    out.chosen = mtlfx::g_impl.load(std::memory_order_relaxed);
    out.active = last != 0 && steady_now_ns() - last < 2'000'000'000LL;
    out.impl = mtlfx::g_last_impl.load(std::memory_order_relaxed);
    out.in_w = static_cast<uint32_t>(v >> 48) & 0xFFFF;
    out.in_h = static_cast<uint32_t>(v >> 32) & 0xFFFF;
    out.out_w = static_cast<uint32_t>(v >> 16) & 0xFFFF;
    out.out_h = static_cast<uint32_t>(v) & 0xFFFF;
}

