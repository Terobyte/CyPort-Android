// Part of metal_runtime.cpp: MetalFX temporal / spatial scaler.
// Included there, inside namespace cyport::gfx::metal and its anonymous namespace, at the place the code
// used to stand: it is not a translation unit of its own and relies on everything defined above the include.

// --- MetalFX (MTLFXTemporalScaler / MTLFXSpatialScaler) -----------------------------------------------------------
// The game renders the world at a reduced resolution and upscales it with MetalFX ("ApplyMetalFXUpscaling"): the
// scaler's output texture is the only writer of the full-resolution scene color that motion blur, exposure, bloom
// and tonemapping read. Implemented as a two-pass Vulkan compute pipeline:
//   Pass 1 (shaders/mtlfx_upscale.comp): dynamic-resolution-clamped Blackman-Harris jittered reconstruction,
//          3x3 closest-depth velocity dilation (depthTexture + motionTexture), 5-tap Jimenez Catmull-Rom history,
//          Karis-tonemapped YCoCg variance ray-clipping, and reactiveMaskTexture modulation -> clean RGBA16F history.
//   Pass 2 (shaders/mtlfx_rcas.comp): HDR-safe AMD RCAS contrast-adaptive sharpening with denoise -> outputTexture.
// Since 0.1.237 the temporal scaler has a second implementation the player can pick: Snapdragon Game Super
// Resolution 2 (namespace mtlfx::sgsr2, set_mtlfx_upscaler).
struct CypMTLFXScalerDescriptor : objc::ObjcObject {
    uint64_t color_fmt = 0, depth_fmt = 0, motion_fmt = 0, output_fmt = 0, reactive_fmt = 0;
    uint64_t in_w = 0, in_h = 0, out_w = 0, out_h = 0;
    bool auto_exposure = false, content_props = false, reactive_enabled = false, sync_init = false;
    float min_scale = 1.0f, max_scale = 1.0f;
    uint64_t color_processing_mode = 0;
};

struct CypMTLFXScaler : objc::ObjcObject {
    CypMTLFXScalerDescriptor desc{};
    bool temporal = true;
    CypMTLTexture* color = nullptr;
    CypMTLTexture* depth = nullptr;
    CypMTLTexture* motion = nullptr;
    CypMTLTexture* output = nullptr;
    CypMTLTexture* exposure = nullptr;
    CypMTLTexture* reactive = nullptr;
    void* fence = nullptr;
    float pre_exposure = 1.0f;
    float jitter_x = 0.0f, jitter_y = 0.0f;
    float mv_scale_x = 1.0f, mv_scale_y = 1.0f;
    bool reset = false;
    bool depth_reversed = false;
    uint64_t content_w = 0, content_h = 0;
    // Ping-pong history (RGBA16F, output size): hist[hist_cur] holds the last clean (unsharpened) result.
    vk::VkAllocatedImage hist[2]{};
    VkImageView hist_view[2]{VK_NULL_HANDLE, VK_NULL_HANDLE};
    uint32_t hist_w = 0, hist_h = 0;
    uint32_t hist_cur = 0;
    bool hist_valid = false;
    uint64_t encodes = 0;
    // Implementation of the last encode (mtlfx::kImplOurs / kImplSgsr2): a change restarts the history.
    uint32_t impl = 0;
    // SGSR 2 (mtlfx::sgsr2), made on its first encode: history (RGBA16F, output size, ping-pong), pass 1 images
    // (input size + 1: motion / depth clip / colour max RGBA16F, packed YCoCg R32_UINT) and, when the output is no
    // storage texture, an RGBA16F result that is copied into it.
    vk::VkAllocatedImage sg_hist[2]{};
    VkImageView sg_hist_view[2]{VK_NULL_HANDLE, VK_NULL_HANDLE};
    vk::VkAllocatedImage sg_mdc{}, sg_luma{}, sg_out{};
    VkImageView sg_mdc_view = VK_NULL_HANDLE, sg_luma_view = VK_NULL_HANDLE, sg_out_view = VK_NULL_HANDLE;
    uint32_t sg_hist_w = 0, sg_hist_h = 0, sg_in_w = 0, sg_in_h = 0, sg_out_w = 0, sg_out_h = 0;
    uint32_t sg_hist_cur = 0;
    bool sg_hist_valid = false;
};

objc::ObjcClass* g_cls_fx_temporal_desc = nullptr;
objc::ObjcClass* g_cls_fx_spatial_desc = nullptr;
objc::ObjcClass* g_cls_fx_temporal = nullptr;
objc::ObjcClass* g_cls_fx_spatial = nullptr;

namespace mtlfx {

constexpr uint32_t kUpscaleSpv[] = {
#include "shaders/mtlfx_upscale.spv.inc"
};

constexpr uint32_t kRcasSpv[] = {
#include "shaders/mtlfx_rcas.spv.inc"
};

struct UpscalePush {
    float content[2], color[2], motion[2], depth[2], reactive[2], out[2], jitter[2], mscale[2];
    float history_weight, use_motion, depth_mode, use_reactive;
};
static_assert(sizeof(UpscalePush) == 80, "push constant block must match mtlfx_upscale.comp");

struct RcasPush {
    int32_t out[2];
    float sharp;
    float pad;
};
static_assert(sizeof(RcasPush) == 16, "push constant block must match mtlfx_rcas.comp");

constexpr uint32_t kSetRing = 64;     // descriptor sets reused round-robin with UPDATE_AFTER_BIND
constexpr float kHistoryWeight = 0.90f;
constexpr float kRcasSharp = 0.80f;   // exp2(-0.32 stops): crisp detail recovery without HDR edge ringing

// Implementation of the temporal scaler (set_mtlfx_upscaler; the spatial scaler always uses ours).
constexpr uint32_t kImplOurs = 0;
constexpr uint32_t kImplSgsr2 = 1;
constexpr const char* kImplNames[2] = {"ours (TAAU + RCAS)", "SGSR 2"};
std::atomic<uint32_t> g_impl{kImplOurs};
// What the last temporal encode did, for the in-game panel (get_mtlfx_upscale_state).
std::atomic<int64_t> g_last_temporal_ns{0};
std::atomic<uint32_t> g_last_impl{kImplOurs};
std::atomic<uint64_t> g_last_sizes{0};  // content w << 48 | h << 32 | output w << 16 | h
// set_mtlfx_temporal_hook: told the sizes of every temporal encode (the runner: FSR 3 frame generation sizes).
std::atomic<MtlfxTemporalHook> g_temporal_hook{nullptr};

std::mutex g_mtx;
VkDevice g_pipe_dev = VK_NULL_HANDLE;
bool g_ready = false;
bool g_failed = false;
VkSampler g_linear_sampler = VK_NULL_HANDLE;
VkSampler g_nearest_sampler = VK_NULL_HANDLE;
VkDescriptorSetLayout g_dsl = VK_NULL_HANDLE;
VkDescriptorSetLayout g_rcas_dsl = VK_NULL_HANDLE;
VkPipelineLayout g_layout = VK_NULL_HANDLE;
VkPipelineLayout g_rcas_layout = VK_NULL_HANDLE;
VkPipeline g_pipe = VK_NULL_HANDLE;
VkPipeline g_rcas_pipe = VK_NULL_HANDLE;
VkDescriptorPool g_pool = VK_NULL_HANDLE;
VkDescriptorSet g_sets[kSetRing]{};
VkDescriptorSet g_rcas_sets[kSetRing]{};
std::atomic<uint32_t> g_set_next{0};

// --- Game frame generation: depth / motion of each frame, copied on the render thread (0.1.201) ---------------------
// docs/metalfx_frame_interpolation.md, section 9. The game's depth and motion textures are single textures that every
// frame renders into again, while its interpolator runs on the present thread up to a frame later (log 074741: scaler
// encode #k+1 came before interpolator encode #k). Reading them there can give the next frame's depth and motion with
// this frame's colour. So they are copied (mtlfx_fg_snapshot.comp) into a ring of three snapshots on the render thread:
//   * with the MetalFX upscaler: at its encode (from_scaler) - its depth / motion inputs are exactly this frame's;
//   * without it: when a render pass writes one of the interpolator's colour textures, from the interpolator's depth.
// Which snapshot an interpolator encode reads (lookup):
//   * with the upscaler (0.1.205): the one of its own frame by count - the game creates the upscaler and the
//     interpolator together and calls each once per frame, so interpolator encode n goes with the encode
//     n + game_fg::g_pair_offset of the scaler bound to it (log 213434, every start: scaler #0, #1, interpolator #0,
//     scaler #2, interpolator #1 ...). Until 0.1.203 the colour was to be tied to its snapshot by the render pass
//     writing it, but the game writes that colour some other way (0 of 3000 found in log 213434), and the newest
//     snapshot used instead was the NEXT frame's;
//   * without it: a render pass that writes one of the interpolator's colour textures takes the snapshot from the
//     interpolator's depth and tags the colour with it (tag_color, metal_runtime.cpp cb_render_encoder_impl).
// Otherwise the newest snapshot. The functions are defined with the interpolator.
namespace fg_snap {

constexpr int kRing = 4;  // the paired snapshot and the next one or two the render thread has taken meanwhile
struct Slot {
    vk::VkAllocatedImage depth{}, mv{};  // R32_SFLOAT depth as stored, R32_UINT motion (packHalf2x16, content UV)
    VkImageView depth_view = VK_NULL_HANDLE, mv_view = VK_NULL_HANDLE;
    uint32_t w = 0, h = 0;    // image size; the content of a snapshot sits top-left
    uint32_t cw = 0, ch = 0;  // content of the snapshot
    bool has_mv = false, reversed = true;
    uint64_t seq = 0;  // which snapshot it holds (0 = none)
    uint64_t epoch = 0;  // interpolator encodes when it was taken
    int64_t taken_ns = 0;
    const void* owner = nullptr;  // the scaler it came from (nullptr: the interpolator's depth, no upscaler)
    uint64_t index = 0;           // that scaler's encode number
};
// Images replaced by larger ones: kept for a few frames (a command buffer being recorded on the present thread may still
// name them), then released once the GPU is done with what was submitted (DeferredRelease).
struct Retired {
    vk::VkAllocatedImage img{};
    VkImageView view = VK_NULL_HANDLE;
    uint64_t epoch = 0;
};
constexpr int kColors = 2;  // the game's two HUD-free colour textures (current / previous, swapped every frame)
struct Tag {
    VkImage color = VK_NULL_HANDLE;
    uint64_t seq = 0;    // the snapshot of the frame that wrote it
    uint64_t epoch = 0;  // interpolator encodes when it was tagged
};
// Guards everything below that is not atomic. Taken before a RecGuard and never while one is held (a RecGuard holds
// g_vk_cmd_mtx shared: waiting for this mutex under it could stall a thread that wants g_vk_cmd_mtx exclusively).
std::mutex g_mtx;
Slot g_ring[kRing];
uint64_t g_seq = 0;            // the newest snapshot
int64_t g_scaler_ns = 0;       // when the upscaler last gave one (then the colour hook only tags)
Tag g_tags[kColors];
std::vector<Retired> g_retired;
CypMTLTexture* g_fi_depth = nullptr;  // the interpolator's depth texture (retained): the source without an upscaler
bool g_fi_reversed = true;
// When MetalFX Upscaler is off (FSR 2.1 / XeSS / TAA), ApplyMetalFXFrameInterpolation (0x10439c34c) passes the depth
// texture handle for both depth and motion. However, the game's G-buffer and velocity render passes (0x10451f2b0,
// 0x104520380, 0x104520f40) always render the RG16Float (MTLPixelFormat 65) motion-vector texture 0x15eab19c alongside
// the scene depth attachment 0x61f178d4. Capturing that pair and its dynamic-resolution viewport lets MetalFX Frame
// Generation run the full motion-vector scatter + gather pipeline with FSR 2.1 / XeSS / no upscaler too.
CypMTLTexture* g_vel_depth = nullptr;
CypMTLTexture* g_vel_motion = nullptr;
std::atomic<uint32_t> g_vel_cw{0}, g_vel_ch{0};
std::atomic<uint64_t> g_watch[kColors]{};  // VkImage handles of the interpolator's colour / previous colour
std::atomic<bool> g_on{false};             // an interpolator exists or has encoded in this run
std::atomic<int64_t> g_created_ns{0};      // when the latest interpolator was created (snapshots start immediately)
std::atomic<uint64_t> g_epoch{0};          // interpolator encodes
uint64_t g_consumed_seq = 0;               // latest snapshot seq consumed by fg_snap::lookup

// Keeps a texture the game may release while a snapshot is still to be taken from it.
void hold(CypMTLTexture*& slot, CypMTLTexture* t) {
    if (slot == t) return;
    if (t) objc::retain_object(t);
    if (slot) objc::release_object(slot);
    slot = t;
}

void note_velocity(CypMTLTexture* depth, CypMTLTexture* motion) {
    if (!depth || !motion) return;
    std::lock_guard lk(g_mtx);
    if (g_vel_depth != depth || g_vel_motion != motion) {
        hold(g_vel_depth, depth);
        hold(g_vel_motion, motion);
        g_vel_cw.store(static_cast<uint32_t>(depth->width), std::memory_order_relaxed);
        g_vel_ch.store(static_cast<uint32_t>(depth->height), std::memory_order_relaxed);
    }
}

void note_velocity_viewport(uint32_t cw, uint32_t ch) {
    g_vel_cw.store(cw, std::memory_order_relaxed);
    g_vel_ch.store(ch, std::memory_order_relaxed);
}

void note_created() {
    g_created_ns.store(mono_now_ns(), std::memory_order_relaxed);
    g_on.store(true, std::memory_order_relaxed);
}

// The game's frame generation is running (an interpolator encode in the last 250 ms, or within 2 s of creation so the
// very first frames after startup take their snapshot before interpolation #0 runs at the end of Frame 1).
bool active() {
    if (!g_on.load(std::memory_order_relaxed)) return false;
    const int64_t now = mono_now_ns();
    return game_fg::active(now) || (now - g_created_ns.load(std::memory_order_relaxed) < 2'000'000'000LL);
}

bool watched(VkImage img) {
    const uint64_t k = reinterpret_cast<uint64_t>(img);
    return k != 0 && (g_watch[0].load(std::memory_order_relaxed) == k || g_watch[1].load(std::memory_order_relaxed) == k);
}

// The temporal scaler's encodeToCommandBuffer: (render thread, no RecGuard held): a snapshot of its depth / motion.
void from_scaler(const CypMTLFXScaler* s, CypMTLCommandBuffer* cb);

}  // namespace fg_snap

bool ensure_pipeline() {
    std::lock_guard lock(g_mtx);
    if (!g_vk || g_vk->device() == VK_NULL_HANDLE || !ensure_bindless_infra()) return false;
    VkDevice dev = g_vk->device();
    if (g_pipe_dev != dev) {
        g_pipe_dev = dev;
        g_ready = false;
        g_failed = false;
        g_linear_sampler = VK_NULL_HANDLE;
        g_nearest_sampler = VK_NULL_HANDLE;
        g_dsl = VK_NULL_HANDLE;
        g_rcas_dsl = VK_NULL_HANDLE;
        g_layout = VK_NULL_HANDLE;
        g_rcas_layout = VK_NULL_HANDLE;
        g_pipe = VK_NULL_HANDLE;
        g_rcas_pipe = VK_NULL_HANDLE;
        g_pool = VK_NULL_HANDLE;
        g_set_next.store(0, std::memory_order_relaxed);
    }
    if (g_ready) return true;
    if (g_failed) return false;
    g_failed = true;  // until everything below succeeds

    auto make_sampler = [&](VkFilter flt, VkSampler& out) {
        VkSamplerCreateInfo sci{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
        sci.magFilter = flt;
        sci.minFilter = flt;
        sci.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
        sci.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        sci.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        sci.minLod = 0.0f;
        sci.maxLod = 0.0f;
        return vkCreateSampler(dev, &sci, nullptr, &out) == VK_SUCCESS;
    };
    if (!make_sampler(VK_FILTER_LINEAR, g_linear_sampler) || !make_sampler(VK_FILTER_NEAREST, g_nearest_sampler)) {
        CYP_LOGE(kTag, "MTLFX: sampler creation failed; MetalFX upscaling disabled");
        return false;
    }

    VkShaderModule sm_up = VK_NULL_HANDLE, sm_rcas = VK_NULL_HANDLE;
    VkShaderModuleCreateInfo smci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    smci.codeSize = sizeof(kUpscaleSpv);
    smci.pCode = kUpscaleSpv;
    if (vkCreateShaderModule(dev, &smci, nullptr, &sm_up) != VK_SUCCESS) {
        CYP_LOGE(kTag, "MTLFX: upscale shader module creation failed");
        return false;
    }
    smci.codeSize = sizeof(kRcasSpv);
    smci.pCode = kRcasSpv;
    if (vkCreateShaderModule(dev, &smci, nullptr, &sm_rcas) != VK_SUCCESS) {
        vkDestroyShaderModule(dev, sm_up, nullptr);
        CYP_LOGE(kTag, "MTLFX: RCAS shader module creation failed");
        return false;
    }

    // Pass 1 layout: 5 sampled images + 1 storage image, with UPDATE_AFTER_BIND so ring updates are valid in flight.
    VkDescriptorSetLayoutBinding b1[6]{};
    VkDescriptorBindingFlags bf1[6]{};
    for (uint32_t i = 0; i < 6; ++i) {
        b1[i].binding = i;
        b1[i].descriptorType = i < 5 ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
        b1[i].descriptorCount = 1;
        b1[i].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
        bf1[i] = VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT;
    }
    VkDescriptorSetLayoutBindingFlagsCreateInfo dbf1{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO};
    dbf1.bindingCount = 6;
    dbf1.pBindingFlags = bf1;
    VkDescriptorSetLayoutCreateInfo dlci1{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    dlci1.pNext = &dbf1;
    dlci1.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT;
    dlci1.bindingCount = 6;
    dlci1.pBindings = b1;

    // Pass 2 layout: 1 sampled image + 1 storage image.
    VkDescriptorSetLayoutBinding b2[2]{};
    VkDescriptorBindingFlags bf2[2]{VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT,
                                    VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT};
    b2[0] = {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
    b2[1] = {1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
    VkDescriptorSetLayoutBindingFlagsCreateInfo dbf2{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO};
    dbf2.bindingCount = 2;
    dbf2.pBindingFlags = bf2;
    VkDescriptorSetLayoutCreateInfo dlci2{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    dlci2.pNext = &dbf2;
    dlci2.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT;
    dlci2.bindingCount = 2;
    dlci2.pBindings = b2;

    bool ok = vkCreateDescriptorSetLayout(dev, &dlci1, nullptr, &g_dsl) == VK_SUCCESS &&
              vkCreateDescriptorSetLayout(dev, &dlci2, nullptr, &g_rcas_dsl) == VK_SUCCESS;
    if (ok) {
        VkPushConstantRange pcr1{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(UpscalePush)};
        VkPipelineLayoutCreateInfo plci1{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, nullptr, 0, 1, &g_dsl, 1, &pcr1};
        VkPushConstantRange pcr2{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(RcasPush)};
        VkPipelineLayoutCreateInfo plci2{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, nullptr, 0, 1, &g_rcas_dsl, 1, &pcr2};
        ok = vkCreatePipelineLayout(dev, &plci1, nullptr, &g_layout) == VK_SUCCESS &&
             vkCreatePipelineLayout(dev, &plci2, nullptr, &g_rcas_layout) == VK_SUCCESS;
    }
    if (ok) {
        VkComputePipelineCreateInfo cpci[2]{};
        cpci[0].sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
        cpci[0].stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT,
                         sm_up, "main", nullptr};
        cpci[0].layout = g_layout;
        cpci[1].sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
        cpci[1].stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT,
                         sm_rcas, "main", nullptr};
        cpci[1].layout = g_rcas_layout;
        VkPipeline pipes[2]{};
        ok = vkCreateComputePipelines(dev, g_vk->pipeline_cache(), 2, cpci, nullptr, pipes) == VK_SUCCESS;
        g_pipe = pipes[0];
        g_rcas_pipe = pipes[1];
    }
    vkDestroyShaderModule(dev, sm_up, nullptr);
    vkDestroyShaderModule(dev, sm_rcas, nullptr);

    if (ok) {
        const VkDescriptorPoolSize ps[2] = {{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 6 * kSetRing},
                                            {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 2 * kSetRing}};
        VkDescriptorPoolCreateInfo dpci{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        dpci.flags = VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT;
        dpci.maxSets = 2 * kSetRing;
        dpci.poolSizeCount = 2;
        dpci.pPoolSizes = ps;
        ok = vkCreateDescriptorPool(dev, &dpci, nullptr, &g_pool) == VK_SUCCESS;
    }
    if (ok) {
        VkDescriptorSetLayout layouts1[kSetRing], layouts2[kSetRing];
        for (uint32_t i = 0; i < kSetRing; ++i) {
            layouts1[i] = g_dsl;
            layouts2[i] = g_rcas_dsl;
        }
        VkDescriptorSetAllocateInfo dsai1{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, nullptr, g_pool, kSetRing, layouts1};
        VkDescriptorSetAllocateInfo dsai2{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, nullptr, g_pool, kSetRing, layouts2};
        ok = vkAllocateDescriptorSets(dev, &dsai1, g_sets) == VK_SUCCESS &&
             vkAllocateDescriptorSets(dev, &dsai2, g_rcas_sets) == VK_SUCCESS;
    }
    if (!ok) {
        CYP_LOGE(kTag, "MTLFX: Vulkan pipeline / descriptor setup failed; MetalFX upscaling disabled");
        return false;
    }
    g_failed = false;
    g_ready = true;
    CYP_LOGI(kTag, "MTLFX: 2-pass TAAU+RCAS compute pipeline ready (Catmull-Rom + closest-depth + YCoCg + RCAS)");
    return true;
}

// Creates the scaler's history images for an output of w x h (not under g_vk_cmd_mtx).
bool ensure_history(CypMTLFXScaler* s, uint32_t w, uint32_t h) {
    if (s->hist[0].image != VK_NULL_HANDLE && s->hist_w == w && s->hist_h == h) return true;
    if (s->hist[0].image != VK_NULL_HANDLE) {
        CYP_LOGW(kTag, "MTLFX: output size changed %ux%u -> %ux%u; previous history images leaked", s->hist_w, s->hist_h,
                 w, h);
        for (int i = 0; i < 2; ++i) {
            s->hist[i] = {};
            s->hist_view[i] = VK_NULL_HANDLE;
        }
    }
    const VkImageUsageFlags u = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                                VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    for (int i = 0; i < 2; ++i) {
        if (!g_vk->create_image(w, h, 1, 1, VK_FORMAT_R16G16B16A16_SFLOAT, u, VK_IMAGE_ASPECT_COLOR_BIT, s->hist[i])) {
            CYP_LOGE(kTag, "MTLFX: history image %ux%u creation failed", w, h);
            return false;
        }
        s->hist_view[i] = create_2d_array_view(s->hist[i].image, VK_FORMAT_R16G16B16A16_SFLOAT, VK_IMAGE_ASPECT_COLOR_BIT, 1, 1);
        if (s->hist_view[i] == VK_NULL_HANDLE) {
            CYP_LOGE(kTag, "MTLFX: history view creation failed");
            return false;
        }
        s->hist[i].current_layout = VK_IMAGE_LAYOUT_UNDEFINED;
    }
    s->hist_w = w;
    s->hist_h = h;
    s->hist_valid = false;
    return true;
}

const char* tex_desc(const CypMTLTexture* t, char* buf, size_t n) {
    if (!t) {
        std::snprintf(buf, n, "nil");
    } else {
        std::snprintf(buf, n, "%llx:%llux%llu:fmt%llu%s", static_cast<unsigned long long>(t->gpu_id),
                      static_cast<unsigned long long>(t->width), static_cast<unsigned long long>(t->height),
                      static_cast<unsigned long long>(t->mtl_pixel_format), t->storage ? ":storage" : "");
    }
    return buf;
}

// Brings a texture the shader reads into its home layout (where its descriptors expect it).
void interp_to_home(VkCommandBuffer cmd, CypMTLTexture* t) {
    if (!t || t->vk_img.image == VK_NULL_HANDLE) return;
    const VkImageLayout home = tex_home_layout(t);
    const VkImageLayout cur = layout_now(t->vk_img);  // recording mode: other threads' render passes update it
    if (cur == home) return;
    VkImageAspectFlags aspect = VK_IMAGE_ASPECT_COLOR_BIT;
    const VkFormat fmt = t->vk_img.format;
    if (fmt == VK_FORMAT_D32_SFLOAT || fmt == VK_FORMAT_D16_UNORM) {
        aspect = VK_IMAGE_ASPECT_DEPTH_BIT;
    } else if (fmt == VK_FORMAT_D32_SFLOAT_S8_UINT || fmt == VK_FORMAT_D24_UNORM_S8_UINT) {
        aspect = VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
    }
    cmd_transition_image(cmd, t->vk_img.image, aspect, t->vk_img.mip_levels, t->vk_img.array_layers, cur, home);
    set_layout(t->vk_img, home);
}

// The output texture is not a storage texture: the finished result (`src`, GENERAL, w x h) is blitted into it.
void copy_to_output(VkCommandBuffer cmd, VkImage src, CypMTLTexture* o, uint32_t out_w, uint32_t out_h) {
    VkMemoryBarrier cb2{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    cb2.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    cb2.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &cb2, 0,
                         nullptr, 0, nullptr);
    const VkImageLayout home = tex_home_layout(o);
    VkImageMemoryBarrier ib{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    ib.srcAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    ib.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    ib.oldLayout = home;
    ib.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    ib.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    ib.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    ib.image = o->vk_img.image;
    ib.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, o->view_base_mip, 1, o->view_base_layer, 1};
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0,
                         nullptr, 1, &ib);
    VkImageBlit blit{};
    blit.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    blit.srcOffsets[1] = {static_cast<int32_t>(out_w), static_cast<int32_t>(out_h), 1};
    blit.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, o->view_base_mip, o->view_base_layer, 1};
    blit.dstOffsets[1] = {static_cast<int32_t>(out_w), static_cast<int32_t>(out_h), 1};
    vkCmdBlitImage(cmd, src, VK_IMAGE_LAYOUT_GENERAL, o->vk_img.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit,
                   VK_FILTER_NEAREST);
    ib.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    ib.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    ib.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    ib.newLayout = home;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0,
                         nullptr, 1, &ib);
}

// Records what a temporal encode did, for the in-game panel.
void note_temporal(uint32_t impl, uint32_t cw, uint32_t ch, uint32_t out_w, uint32_t out_h) {
    g_last_impl.store(impl, std::memory_order_relaxed);
    g_last_sizes.store((static_cast<uint64_t>(cw & 0xFFFF) << 48) | (static_cast<uint64_t>(ch & 0xFFFF) << 32) |
                           (static_cast<uint64_t>(out_w & 0xFFFF) << 16) | (out_h & 0xFFFF),
                       std::memory_order_relaxed);
    g_last_temporal_ns.store(steady_now_ns(), std::memory_order_relaxed);
}

#include "metal_runtime_mtlfx_temporal_encode.inl"
#include "metal_runtime_mtlfx_interpolation_pipeline.inl"
#include "metal_runtime_mtlfx_frame_snapshots.inl"
#include "metal_runtime_mtlfx_frame_encode.inl"
