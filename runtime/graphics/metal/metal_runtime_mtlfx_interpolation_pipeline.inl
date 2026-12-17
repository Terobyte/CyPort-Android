// --- MetalFX Frame Interpolation (MTLFXFrameInterpolator) ----------------------------------------------------------
// The game's "MetalFX" frame generation (docs/metalfx_frame_interpolation.md). The game's present thread asks for one
// generated frame per rendered frame through ApplyMetalFXFrameInterpolation (0x103a83d84), which sets the textures
// and the per-frame values listed there and calls encodeToCommandBuffer:. Since stage 3 (0.1.159) the generated frame
// is the current frame reprojected to a camera halfway between the previous and the current one (camera_warp +
// shaders/mtlfx_interpolate.comp); a copy of the current frame when there is nothing to reproject (first frame, reset,
// camera cut, missing matrices or views).
struct CypMTLFXFrameInterpolatorDescriptor : objc::ObjcObject {
    uint64_t color_fmt = 0, depth_fmt = 0, motion_fmt = 0, output_fmt = 0, ui_fmt = 0;
    uint64_t in_w = 0, in_h = 0, out_w = 0, out_h = 0;
    CypMTLFXScaler* scaler = nullptr;  // setScaler: (temporal scaler); then the sizes come from it
};

struct CypMTLFXFrameInterpolator : objc::ObjcObject {
    CypMTLFXFrameInterpolatorDescriptor desc{};
    CypMTLTexture* color = nullptr;
    CypMTLTexture* prev_color = nullptr;
    CypMTLTexture* depth = nullptr;
    CypMTLTexture* motion = nullptr;
    CypMTLTexture* output = nullptr;
    CypMTLTexture* ui = nullptr;
    void* fence = nullptr;
    float delta_time = 0.0f, near_plane = 0.0f, far_plane = 0.0f, fov = 0.0f, aspect = 0.0f;
    float mv_scale_x = 1.0f, mv_scale_y = 1.0f, jitter_x = 0.0f, jitter_y = 0.0f;
    bool reset = false, depth_reversed = false, ui_composited = false;
    bool has_world_to_view = false, has_view_to_clip = false;
    float world_to_view[16]{}, view_to_clip[16]{};
    // The camera of the previous encode (both matrices were set): what the halfway camera is interpolated from.
    bool has_prev = false;
    float prev_world_to_view[16]{}, prev_view_to_clip[16]{};
    uint64_t id = 0;
    uint64_t encodes = 0;
    int64_t last_encode_ns = 0;
};

objc::ObjcClass* g_cls_fx_interp_desc = nullptr;
objc::ObjcClass* g_cls_fx_interp = nullptr;

namespace mtlfx {

// The interpolator's input (motion / depth) and output sizes: its own, or the bound scaler's.
uint64_t interp_in_w(const CypMTLFXFrameInterpolator* f) {
    return f->desc.in_w ? f->desc.in_w : (f->desc.scaler ? f->desc.scaler->desc.in_w : 0);
}
uint64_t interp_in_h(const CypMTLFXFrameInterpolator* f) {
    return f->desc.in_h ? f->desc.in_h : (f->desc.scaler ? f->desc.scaler->desc.in_h : 0);
}
uint64_t interp_out_w(const CypMTLFXFrameInterpolator* f) {
    return f->desc.out_w ? f->desc.out_w : (f->desc.scaler ? f->desc.scaler->desc.out_w : 0);
}
uint64_t interp_out_h(const CypMTLFXFrameInterpolator* f) {
    return f->desc.out_h ? f->desc.out_h : (f->desc.scaler ? f->desc.scaler->desc.out_h : 0);
}

// --- Stage 3: camera reprojection (shaders/mtlfx_interpolate.comp) -------------------------------------------------
constexpr uint32_t kInterpSpv[] = {
#include "shaders/mtlfx_interpolate.spv.inc"
};

struct InterpPush {
    float cur_to_mid[16];
    float cur_to_prev[16];
    float params[4];  // near plane, near-field distance (m), encode sRGB, reproject
    float sizes[4];   // output width, height
    float extra[4];   // weight of the previous frame's colour where the two agree (0.1.202); y, z, w unused (zw held
                      // the late camera's address until 0.1.235, when extrapolation and fg_late were removed)
};
static_assert(sizeof(InterpPush) == 176, "push constant block must match mtlfx_interpolate.comp");

// Closer than this (metres from the camera) a pixel is taken to move with the camera: the player's arms and weapon,
// a car's cockpit. Reprojecting them as world-fixed would swing them by half the camera's turn every other frame.
constexpr float kNearFieldM = 1.2f;
// Beyond these the two frames are not one continuous camera (a cut, a teleport, a loading screen): copy instead.
constexpr double kCutAngleDeg = 45.0;
constexpr double kCutMoveM = 8.0;

// Column-major 4x4 in double (simd_float4x4 order: m[column * 4 + row]); clip = M * v.
using Mat4d = std::array<double, 16>;

Mat4d mat4d_from(const float* f) {
    Mat4d m{};
    for (int i = 0; i < 16; ++i) m[i] = f[i];
    return m;
}

Mat4d mat4d_mul(const Mat4d& a, const Mat4d& b) {
    Mat4d r{};
    for (int c = 0; c < 4; ++c) {
        for (int i = 0; i < 4; ++i) {
            double s = 0.0;
            for (int k = 0; k < 4; ++k) s += a[k * 4 + i] * b[c * 4 + k];
            r[c * 4 + i] = s;
        }
    }
    return r;
}

// Gauss-Jordan with partial pivoting. False for a singular matrix.
bool mat4d_inverse(const Mat4d& m, Mat4d& out) {
    double a[4][8];
    for (int r = 0; r < 4; ++r) {
        for (int c = 0; c < 4; ++c) {
            a[r][c] = m[c * 4 + r];
            a[r][c + 4] = r == c ? 1.0 : 0.0;
        }
    }
    for (int col = 0; col < 4; ++col) {
        int piv = col;
        for (int r = col + 1; r < 4; ++r) {
            if (std::fabs(a[r][col]) > std::fabs(a[piv][col])) piv = r;
        }
        if (std::fabs(a[piv][col]) < 1e-12) return false;
        if (piv != col) {
            for (int c = 0; c < 8; ++c) std::swap(a[piv][c], a[col][c]);
        }
        const double inv = 1.0 / a[col][col];
        for (int c = 0; c < 8; ++c) a[col][c] *= inv;
        for (int r = 0; r < 4; ++r) {
            if (r == col) continue;
            const double k = a[r][col];
            if (k == 0.0) continue;
            for (int c = 0; c < 8; ++c) a[r][c] -= k * a[col][c];
        }
    }
    for (int r = 0; r < 4; ++r) {
        for (int c = 0; c < 4; ++c) out[c * 4 + r] = a[r][c + 4];
    }
    return true;
}

struct CameraWarp {
    float cur_to_mid[16]{};
    float cur_to_prev[16]{};
    double angle_deg = 0.0;  // camera turn between the two frames
    double move_m = 0.0;     // camera movement between the two frames
    double prev_weight = 0.0;  // interpolation: how much of the previous frame's colour to blend in (= `back`)
    const char* why = nullptr;  // why there is no warp (camera_warp returned false)
};

// The target camera of the generated frame, between the previous and the current camera: rotation along the shortest
// arc (the view matrices are reflections, det -1, so the rotation is taken from R_cur * R_prev^T, which is a proper
// one), position and projection interpolated. `back` is how far back from the current camera towards the previous one
// the target lies (game_fg::interpolation_back: the time the frame is shown at; 0.5 = halfway). Then the two
// transforms the shader needs, from current NDC + depth. (Extrapolation - the current camera moved on - was removed in
// 0.1.235, runtime audit V6.)
bool camera_warp(const CypMTLFXFrameInterpolator* f, CameraWarp& w, double back) {
    const Mat4d v_cur = mat4d_from(f->world_to_view), v_prev = mat4d_from(f->prev_world_to_view);
    const Mat4d p_cur = mat4d_from(f->view_to_clip), p_prev = mat4d_from(f->prev_view_to_clip);
    auto affine = [](const Mat4d& v) {
        return std::fabs(v[3]) < 1e-6 && std::fabs(v[7]) < 1e-6 && std::fabs(v[11]) < 1e-6 && std::fabs(v[15] - 1.0) < 1e-6;
    };
    if (!affine(v_cur) || !affine(v_prev)) {
        w.why = "view matrix is not affine";
        return false;
    }
    auto R = [](const Mat4d& v, int r, int c) { return v[c * 4 + r]; };
    // Camera positions: c = -R^T t.
    double c_cur[3], c_prev[3];
    for (int j = 0; j < 3; ++j) {
        c_cur[j] = -(R(v_cur, 0, j) * v_cur[12] + R(v_cur, 1, j) * v_cur[13] + R(v_cur, 2, j) * v_cur[14]);
        c_prev[j] = -(R(v_prev, 0, j) * v_prev[12] + R(v_prev, 1, j) * v_prev[13] + R(v_prev, 2, j) * v_prev[14]);
    }
    // D = R_cur * R_prev^T.
    double d[3][3];
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j) {
            d[i][j] = R(v_cur, i, 0) * R(v_prev, j, 0) + R(v_cur, i, 1) * R(v_prev, j, 1) + R(v_cur, i, 2) * R(v_prev, j, 2);
        }
    }
    const double det = d[0][0] * (d[1][1] * d[2][2] - d[1][2] * d[2][1]) - d[0][1] * (d[1][0] * d[2][2] - d[1][2] * d[2][0]) +
                       d[0][2] * (d[1][0] * d[2][1] - d[1][1] * d[2][0]);
    if (det < 0.5) {
        w.why = "camera rotation is not a rotation";
        return false;
    }
    const double tr = d[0][0] + d[1][1] + d[2][2];
    w.angle_deg = std::acos(std::clamp((tr - 1.0) * 0.5, -1.0, 1.0)) * 180.0 / 3.14159265358979323846;
    w.move_m = std::sqrt((c_cur[0] - c_prev[0]) * (c_cur[0] - c_prev[0]) + (c_cur[1] - c_prev[1]) * (c_cur[1] - c_prev[1]) +
                         (c_cur[2] - c_prev[2]) * (c_cur[2] - c_prev[2]));
    if (w.angle_deg > kCutAngleDeg || w.move_m > kCutMoveM) {
        w.why = "camera cut (too large a turn or move between the frames)";
        return false;
    }
    // Quaternion of D, then the half rotation H (H * H = D): normalize(identity + q) with q.w >= 0.
    double qw, qx, qy, qz;
    if (tr > 0.0) {
        const double s = std::sqrt(tr + 1.0) * 2.0;
        qw = 0.25 * s;
        qx = (d[2][1] - d[1][2]) / s;
        qy = (d[0][2] - d[2][0]) / s;
        qz = (d[1][0] - d[0][1]) / s;
    } else if (d[0][0] > d[1][1] && d[0][0] > d[2][2]) {
        const double s = std::sqrt(1.0 + d[0][0] - d[1][1] - d[2][2]) * 2.0;
        qw = (d[2][1] - d[1][2]) / s;
        qx = 0.25 * s;
        qy = (d[0][1] + d[1][0]) / s;
        qz = (d[0][2] + d[2][0]) / s;
    } else if (d[1][1] > d[2][2]) {
        const double s = std::sqrt(1.0 + d[1][1] - d[0][0] - d[2][2]) * 2.0;
        qw = (d[0][2] - d[2][0]) / s;
        qx = (d[0][1] + d[1][0]) / s;
        qy = 0.25 * s;
        qz = (d[1][2] + d[2][1]) / s;
    } else {
        const double s = std::sqrt(1.0 + d[2][2] - d[0][0] - d[1][1]) * 2.0;
        qw = (d[1][0] - d[0][1]) / s;
        qx = (d[0][2] + d[2][0]) / s;
        qy = (d[1][2] + d[2][1]) / s;
        qz = 0.25 * s;
    }
    if (qw < 0.0) {
        qw = -qw;
        qx = -qx;
        qy = -qy;
        qz = -qz;
    }
    // H = the rotation D scaled by t about the same axis: the share from the previous camera (1 - back).
    const double from_prev = std::clamp(1.0 - back, 0.0, 1.0);
    const double t = from_prev;
    w.prev_weight = std::clamp(back, 0.0, 1.0);
    {
        const double half = std::acos(std::clamp(qw, -1.0, 1.0));  // half the turn angle
        const double s = std::sin(half);
        if (s < 1e-9) {
            qw = 1.0;
            qx = qy = qz = 0.0;
        } else {
            const double k = std::sin(t * half) / s;
            qw = std::cos(t * half);
            qx *= k;
            qy *= k;
            qz *= k;
        }
    }
    const double h[3][3] = {
        {1.0 - 2.0 * (qy * qy + qz * qz), 2.0 * (qx * qy - qz * qw), 2.0 * (qx * qz + qy * qw)},
        {2.0 * (qx * qy + qz * qw), 1.0 - 2.0 * (qx * qx + qz * qz), 2.0 * (qy * qz - qx * qw)},
        {2.0 * (qx * qz - qy * qw), 2.0 * (qy * qz + qx * qw), 1.0 - 2.0 * (qx * qx + qy * qy)},
    };
    // Target view = [H * R_prev | -(H * R_prev) * c_target].
    Mat4d v_mid{};
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j) {
            v_mid[j * 4 + i] = h[i][0] * R(v_prev, 0, j) + h[i][1] * R(v_prev, 1, j) + h[i][2] * R(v_prev, 2, j);
        }
    }
    double c_mid[3];
    for (int j = 0; j < 3; ++j) c_mid[j] = c_prev[j] + from_prev * (c_cur[j] - c_prev[j]);
    for (int i = 0; i < 3; ++i) {
        v_mid[12 + i] = -(v_mid[0 * 4 + i] * c_mid[0] + v_mid[1 * 4 + i] * c_mid[1] + v_mid[2 * 4 + i] * c_mid[2]);
    }
    v_mid[15] = 1.0;
    Mat4d p_mid{};
    for (int i = 0; i < 16; ++i) p_mid[i] = p_prev[i] + from_prev * (p_cur[i] - p_prev[i]);

    Mat4d v_cur_inv{}, p_cur_inv{};
    if (!mat4d_inverse(v_cur, v_cur_inv) || !mat4d_inverse(p_cur, p_cur_inv)) {
        w.why = "camera matrix is not invertible";
        return false;
    }
    const Mat4d cur_to_world = mat4d_mul(v_cur_inv, p_cur_inv);
    const Mat4d to_mid = mat4d_mul(mat4d_mul(p_mid, v_mid), cur_to_world);
    const Mat4d to_prev = mat4d_mul(mat4d_mul(p_prev, v_prev), cur_to_world);
    for (int i = 0; i < 16; ++i) {
        w.cur_to_mid[i] = static_cast<float>(to_mid[i]);
        w.cur_to_prev[i] = static_cast<float>(to_prev[i]);
    }
    return true;
}

// Compute pipeline of the reprojection: 3 sampled images + 1 storage image, descriptor sets reused round-robin with
// UPDATE_AFTER_BIND like the scaler's.
std::mutex g_fi_mtx;
VkDevice g_fi_dev = VK_NULL_HANDLE;
bool g_fi_ready = false, g_fi_failed = false;
VkSampler g_fi_linear = VK_NULL_HANDLE, g_fi_nearest = VK_NULL_HANDLE;
VkDescriptorSetLayout g_fi_dsl = VK_NULL_HANDLE;
VkPipelineLayout g_fi_layout = VK_NULL_HANDLE;
VkPipeline g_fi_pipe = VK_NULL_HANDLE;
VkDescriptorPool g_fi_pool = VK_NULL_HANDLE;
VkDescriptorSet g_fi_sets[kSetRing]{};
std::atomic<uint32_t> g_fi_set_next{0};

bool ensure_interp_pipeline() {
    std::lock_guard lock(g_fi_mtx);
    if (!g_vk || g_vk->device() == VK_NULL_HANDLE) return false;
    VkDevice dev = g_vk->device();
    if (g_fi_dev != dev) {
        g_fi_dev = dev;
        g_fi_ready = g_fi_failed = false;
        g_fi_linear = g_fi_nearest = VK_NULL_HANDLE;
        g_fi_dsl = VK_NULL_HANDLE;
        g_fi_layout = VK_NULL_HANDLE;
        g_fi_pipe = VK_NULL_HANDLE;
        g_fi_pool = VK_NULL_HANDLE;
    }
    if (g_fi_ready) return true;
    if (g_fi_failed) return false;
    g_fi_failed = true;  // until everything below succeeds
    {
        VkPhysicalDeviceProperties pdp{};
        vkGetPhysicalDeviceProperties(g_vk->physical_device(), &pdp);
        if (pdp.limits.maxPushConstantsSize < sizeof(InterpPush)) {
            CYP_LOGE(kTag, "MTLFX frame interpolation: maxPushConstantsSize %u < %zu; generated frames stay copies",
                     pdp.limits.maxPushConstantsSize, sizeof(InterpPush));
            return false;
        }
    }
    auto make_sampler = [&](VkFilter flt, VkSampler& out) {
        VkSamplerCreateInfo sci{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
        sci.magFilter = flt;
        sci.minFilter = flt;
        sci.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
        sci.addressModeU = sci.addressModeV = sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        sci.maxLod = 0.0f;
        return vkCreateSampler(dev, &sci, nullptr, &out) == VK_SUCCESS;
    };
    bool ok = make_sampler(VK_FILTER_LINEAR, g_fi_linear) && make_sampler(VK_FILTER_NEAREST, g_fi_nearest);
    VkShaderModule sm = VK_NULL_HANDLE;
    if (ok) {
        VkShaderModuleCreateInfo smci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        smci.codeSize = sizeof(kInterpSpv);
        smci.pCode = kInterpSpv;
        ok = vkCreateShaderModule(dev, &smci, nullptr, &sm) == VK_SUCCESS;
    }
    if (ok) {
        VkDescriptorSetLayoutBinding b[4]{};
        VkDescriptorBindingFlags bf[4]{};
        for (uint32_t i = 0; i < 4; ++i) {
            b[i] = {i, i < 3 ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1,
                    VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
            bf[i] = VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT;
        }
        VkDescriptorSetLayoutBindingFlagsCreateInfo dbf{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO};
        dbf.bindingCount = 4;
        dbf.pBindingFlags = bf;
        VkDescriptorSetLayoutCreateInfo dlci{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        dlci.pNext = &dbf;
        dlci.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT;
        dlci.bindingCount = 4;
        dlci.pBindings = b;
        ok = vkCreateDescriptorSetLayout(dev, &dlci, nullptr, &g_fi_dsl) == VK_SUCCESS;
    }
    if (ok) {
        VkPushConstantRange pcr{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(InterpPush)};
        VkPipelineLayoutCreateInfo plci{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, nullptr, 0, 1, &g_fi_dsl, 1, &pcr};
        ok = vkCreatePipelineLayout(dev, &plci, nullptr, &g_fi_layout) == VK_SUCCESS;
    }
    if (ok) {
        VkComputePipelineCreateInfo cpci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
        cpci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, sm,
                      "main", nullptr};
        cpci.layout = g_fi_layout;
        ok = vkCreateComputePipelines(dev, g_vk->pipeline_cache(), 1, &cpci, nullptr, &g_fi_pipe) == VK_SUCCESS;
    }
    if (sm != VK_NULL_HANDLE) vkDestroyShaderModule(dev, sm, nullptr);
    if (ok) {
        const VkDescriptorPoolSize ps[2] = {{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 3 * kSetRing},
                                            {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, kSetRing}};
        VkDescriptorPoolCreateInfo dpci{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        dpci.flags = VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT;
        dpci.maxSets = kSetRing;
        dpci.poolSizeCount = 2;
        dpci.pPoolSizes = ps;
        ok = vkCreateDescriptorPool(dev, &dpci, nullptr, &g_fi_pool) == VK_SUCCESS;
    }
    if (ok) {
        VkDescriptorSetLayout layouts[kSetRing];
        for (auto& l : layouts) l = g_fi_dsl;
        VkDescriptorSetAllocateInfo dsai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, nullptr, g_fi_pool, kSetRing, layouts};
        ok = vkAllocateDescriptorSets(dev, &dsai, g_fi_sets) == VK_SUCCESS;
    }
    if (!ok) {
        CYP_LOGE(kTag, "MTLFX frame interpolation: Vulkan pipeline setup failed; generated frames stay copies");
        return false;
    }
    g_fi_failed = false;
    g_fi_ready = true;
    CYP_LOGI(kTag, "MTLFX frame interpolation: camera reprojection pipeline ready (near field %.1f m, cut at %.0f deg / "
             "%.0f m)", static_cast<double>(kNearFieldM), kCutAngleDeg, kCutMoveM);
    return true;
}

// --- Game frame generation: snapshots, motion vectors, LSFG (0.1.201; docs/metalfx_frame_interpolation.md, s. 9) --
// Pipelines of the depth / motion snapshot (fg_snap) and of the motion-vector generator (scatter + gather). One
// descriptor set layout for the three: bindings 0-3 sampled images (with a sampler), 4-7 storage images; each shader
// uses some of them, and only those are written. Four vec4 of push constants.
namespace fgen {

constexpr uint32_t kSnapSpv[] = {
#include "shaders/mtlfx_fg_snapshot.spv.inc"
};
constexpr uint32_t kScatterSpv[] = {
#include "shaders/mtlfx_fg_scatter.spv.inc"
};
constexpr uint32_t kGatherSpv[] = {
#include "shaders/mtlfx_fg_gather.spv.inc"
};

struct Push {
    float p[16]{};
};
static_assert(sizeof(Push) == 64, "push constant block must match the mtlfx_fg_*.comp shaders");

enum Pipe : uint32_t { kSnap = 0, kScatter = 1, kGather = 2, kPipes = 3 };

std::mutex g_mtx;
VkDevice g_dev = VK_NULL_HANDLE;
bool g_ready = false, g_failed = false;
VkDescriptorSetLayout g_dsl = VK_NULL_HANDLE;
VkPipelineLayout g_layout = VK_NULL_HANDLE;
VkPipeline g_pipe[kPipes]{};
VkDescriptorPool g_pool = VK_NULL_HANDLE;
VkDescriptorSet g_sets[kPipes][kSetRing]{};
std::atomic<uint32_t> g_set_next[kPipes]{};

bool ensure() {
    if (!ensure_interp_pipeline()) return false;  // its samplers (g_fi_linear / g_fi_nearest)
    std::lock_guard lock(g_mtx);
    VkDevice dev = g_vk->device();
    if (g_dev != dev) {
        g_dev = dev;
        g_ready = g_failed = false;
        g_dsl = VK_NULL_HANDLE;
        g_layout = VK_NULL_HANDLE;
        g_pool = VK_NULL_HANDLE;
        for (VkPipeline& p : g_pipe) p = VK_NULL_HANDLE;
    }
    if (g_ready) return true;
    if (g_failed) return false;
    g_failed = true;  // until everything below succeeds
    const VkFormatFeatureFlags need = VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT;
    const VkFormatFeatureFlags f32 = vk_format_features(VK_FORMAT_R32_SFLOAT);
    const VkFormatFeatureFlags u32 = vk_format_features(VK_FORMAT_R32_UINT);
    if ((f32 & need) != need || (u32 & need) != need || !(u32 & VK_FORMAT_FEATURE_STORAGE_IMAGE_ATOMIC_BIT)) {
        CYP_LOGE(kTag, "Game frame generation: R32_SFLOAT / R32_UINT lack storage, sampling or atomics (features 0x%x / "
                 "0x%x): no depth / motion snapshots, no motion-vector generator", static_cast<unsigned>(f32),
                 static_cast<unsigned>(u32));
        return false;
    }
    VkDescriptorSetLayoutBinding b[8]{};
    VkDescriptorBindingFlags bf[8]{};
    for (uint32_t i = 0; i < 8; ++i) {
        b[i] = {i, i < 4 ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1,
                VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
        bf[i] = VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT;
    }
    VkDescriptorSetLayoutBindingFlagsCreateInfo dbf{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO};
    dbf.bindingCount = 8;
    dbf.pBindingFlags = bf;
    VkDescriptorSetLayoutCreateInfo dlci{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    dlci.pNext = &dbf;
    dlci.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT;
    dlci.bindingCount = 8;
    dlci.pBindings = b;
    bool ok = vkCreateDescriptorSetLayout(dev, &dlci, nullptr, &g_dsl) == VK_SUCCESS;
    if (ok) {
        VkPushConstantRange pcr{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(Push)};
        VkPipelineLayoutCreateInfo plci{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, nullptr, 0, 1, &g_dsl, 1, &pcr};
        ok = vkCreatePipelineLayout(dev, &plci, nullptr, &g_layout) == VK_SUCCESS;
    }
    VkShaderModule sm[kPipes]{};
    if (ok) {
        const uint32_t* code[kPipes] = {kSnapSpv, kScatterSpv, kGatherSpv};
        const size_t size[kPipes] = {sizeof(kSnapSpv), sizeof(kScatterSpv), sizeof(kGatherSpv)};
        for (uint32_t i = 0; i < kPipes && ok; ++i) {
            VkShaderModuleCreateInfo smci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
            smci.codeSize = size[i];
            smci.pCode = code[i];
            ok = vkCreateShaderModule(dev, &smci, nullptr, &sm[i]) == VK_SUCCESS;
        }
    }
    if (ok) {
        VkComputePipelineCreateInfo cpci[kPipes]{};
        for (uint32_t i = 0; i < kPipes; ++i) {
            cpci[i].sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
            cpci[i].stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT,
                             sm[i], "main", nullptr};
            cpci[i].layout = g_layout;
        }
        ok = vkCreateComputePipelines(dev, g_vk->pipeline_cache(), kPipes, cpci, nullptr, g_pipe) == VK_SUCCESS;
    }
    for (VkShaderModule m : sm) {
        if (m != VK_NULL_HANDLE) vkDestroyShaderModule(dev, m, nullptr);
    }
    if (ok) {
        const VkDescriptorPoolSize ps[2] = {{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 4 * kPipes * kSetRing},
                                            {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 4 * kPipes * kSetRing}};
        VkDescriptorPoolCreateInfo dpci{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        dpci.flags = VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT;
        dpci.maxSets = kPipes * kSetRing;
        dpci.poolSizeCount = 2;
        dpci.pPoolSizes = ps;
        ok = vkCreateDescriptorPool(dev, &dpci, nullptr, &g_pool) == VK_SUCCESS;
    }
    for (uint32_t i = 0; i < kPipes && ok; ++i) {
        VkDescriptorSetLayout layouts[kSetRing];
        for (VkDescriptorSetLayout& l : layouts) l = g_dsl;
        VkDescriptorSetAllocateInfo dsai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, nullptr, g_pool, kSetRing, layouts};
        ok = vkAllocateDescriptorSets(dev, &dsai, g_sets[i]) == VK_SUCCESS;
    }
    if (!ok) {
        CYP_LOGE(kTag, "Game frame generation: Vulkan pipeline setup of the snapshot / motion-vector passes failed");
        return false;
    }
    g_failed = false;
    g_ready = true;
    CYP_LOGI(kTag, "Game frame generation: depth / motion snapshot and motion-vector (scatter + gather) pipelines ready");
    return true;
}

// The next descriptor set of pipeline `p` with `n` bindings written (the ones its shader uses).
VkDescriptorSet write_set(Pipe p, const uint32_t* binding, const VkDescriptorImageInfo* ii, uint32_t n) {
    VkDescriptorSet set = g_sets[p][g_set_next[p].fetch_add(1, std::memory_order_relaxed) % kSetRing];
    VkWriteDescriptorSet wr[8]{};
    for (uint32_t i = 0; i < n && i < 8; ++i) {
        wr[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        wr[i].dstSet = set;
        wr[i].dstBinding = binding[i];
        wr[i].descriptorCount = 1;
        wr[i].descriptorType = binding[i] < 4 ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
        wr[i].pImageInfo = &ii[i];
    }
    vkUpdateDescriptorSets(g_vk->device(), std::min(n, 8u), wr, 0, nullptr);
    return set;
}

void dispatch(VkCommandBuffer cmd, Pipe p, VkDescriptorSet set, const Push& pc, uint32_t w, uint32_t h) {
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, g_pipe[p]);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, g_layout, 0, 1, &set, 0, nullptr);
    vkCmdPushConstants(cmd, g_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), &pc);
    vkCmdDispatch(cmd, (w + 7) / 8, (h + 7) / 8, 1);
}

// An image of ours goes once the command buffers submitted so far are done (the runtime's deferred release).
void release_image(vk::VkAllocatedImage& img, VkImageView extra_view) {
    if (img.image == VK_NULL_HANDLE) return;
    DeferredRelease d;
    d.ticket = make_retire_ticket();
    d.image = img.image;
    d.owner.memory = img.memory;
    d.owner.alloc_bytes = img.alloc_bytes;
    d.owner.suballoc = img.suballoc;
    if (img.view != VK_NULL_HANDLE) d.owner.views.push_back(img.view);
    if (extra_view != VK_NULL_HANDLE) d.owner.views.push_back(extra_view);
    {
        std::lock_guard lock(g_release_mtx);
        g_releases.push_back(std::move(d));
    }
    img = {};
}

// An image of ours (layout UNDEFINED) and, unless array_view is null, a 2D-array view of it for the shaders.
bool make_image(uint32_t w, uint32_t h, VkFormat fmt, VkImageUsageFlags usage, vk::VkAllocatedImage& img,
                VkImageView* array_view, const char* what) {
    if (!g_vk->create_image(w, h, 1, 1, fmt, usage, VK_IMAGE_ASPECT_COLOR_BIT, img)) {
        CYP_LOGE(kTag, "Game frame generation: %s image %ux%u (VkFormat %d) creation failed", what, w, h,
                 static_cast<int>(fmt));
        img = {};
        return false;
    }
    img.current_layout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (array_view) {
        *array_view = create_2d_array_view(img.image, fmt, VK_IMAGE_ASPECT_COLOR_BIT, 1, 1);
        if (*array_view == VK_NULL_HANDLE) {
            CYP_LOGE(kTag, "Game frame generation: %s view creation failed", what);
            release_image(img, VK_NULL_HANDLE);
            return false;
        }
    }
    return true;
}

}  // namespace fgen

