#define VK_NO_PROTOTYPES
#include <dlfcn.h>
#include <vulkan/vulkan.h>

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>

// The probe is not linked against libvulkan: with driver=<path> there is no loader at all (as in rt_probe.cpp).
#define INSTANCE_FUNCS(X)                                                                                    \
    X(EnumeratePhysicalDevices) X(GetPhysicalDeviceProperties2) X(GetPhysicalDeviceFeatures2)                \
    X(GetPhysicalDeviceMemoryProperties) X(EnumerateDeviceExtensionProperties) X(CreateDevice)               \
    X(GetDeviceProcAddr)
#define DEVICE_FUNCS(X)                                                                                      \
    X(GetDeviceQueue) X(CreateCommandPool) X(AllocateCommandBuffers) X(BeginCommandBuffer)                   \
    X(EndCommandBuffer) X(QueueSubmit) X(QueueWaitIdle) X(CreateBuffer) X(GetBufferMemoryRequirements)       \
    X(AllocateMemory) X(BindBufferMemory) X(MapMemory) X(GetBufferDeviceAddress) X(CreateShaderModule)       \
    X(DestroyShaderModule) X(CreateDescriptorSetLayout) X(CreatePipelineLayout) X(CreateComputePipelines)    \
    X(CreateGraphicsPipelines) X(DestroyPipeline) X(CreateDescriptorPool) X(AllocateDescriptorSets)          \
    X(UpdateDescriptorSets) X(CmdBindPipeline) X(CmdBindDescriptorSets) X(CmdPushConstants) X(CmdDispatch)   \
    X(CreateRenderPass) X(DestroyRenderPass) X(CmdDispatchIndirect) X(ResetCommandPool) X(CmdPipelineBarrier)   \
    X(CreateQueryPool) X(CmdResetQueryPool) X(CmdWriteTimestamp) X(GetQueryPoolResults) X(ResetCommandBuffer)
// VK_KHR_pipeline_executable_properties: null when the driver lacks it (no STATS lines then).
#define STATS_FUNCS(X)                                                                                       \
    X(GetPipelineExecutablePropertiesKHR) X(GetPipelineExecutableStatisticsKHR)                              \
    X(GetPipelineExecutableInternalRepresentationsKHR)
#define X(n) PFN_vk##n vk##n = nullptr;
INSTANCE_FUNCS(X)
DEVICE_FUNCS(X)
STATS_FUNCS(X)
#undef X

namespace {

void say(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
void say(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    std::vprintf(fmt, ap);
    va_end(ap);
    std::printf("\n");
    std::fflush(stdout);  // the next call may crash: everything said so far must be out
}

std::vector<uint32_t> read_spv(const char* path) {
    std::vector<uint32_t> w;
    FILE* f = std::fopen(path, "rb");
    if (!f) {
        say("cannot open %s", path);
        std::exit(3);
    }
    std::fseek(f, 0, SEEK_END);
    const long n = std::ftell(f);
    std::fseek(f, 0, SEEK_SET);
    w.resize(static_cast<size_t>(n) / 4);
    if (std::fread(w.data(), 4, w.size(), f) != w.size() || w.empty() || w[0] != 0x07230203u) {
        say("%s is not a SPIR-V binary", path);
        std::exit(3);
    }
    std::fclose(f);
    return w;
}

struct StageInput {
    uint32_t location;
    VkFormat format;
};

// Input variables with a Location: one vertex attribute each, typed like the variable.
std::vector<StageInput> vertex_inputs(const std::vector<uint32_t>& spv) {
    std::map<uint32_t, uint32_t> location, ptr_to, vec_of, vec_n, int_signed;
    std::map<uint32_t, bool> is_float;
    std::vector<std::pair<uint32_t, uint32_t>> inputs;  // variable id, pointer type
    for (size_t i = 5; i < spv.size();) {
        const uint32_t op = spv[i] & 0xFFFF, len = spv[i] >> 16;
        if (len == 0) break;
        const uint32_t* a = &spv[i + 1];
        if (op == 71 && len >= 4 && a[1] == 30) location[a[0]] = a[2];  // OpDecorate Location
        if (op == 22) is_float[a[0]] = true;                           // OpTypeFloat
        if (op == 21) int_signed[a[0]] = a[2];                         // OpTypeInt
        if (op == 23) { vec_of[a[0]] = a[1]; vec_n[a[0]] = a[2]; }     // OpTypeVector
        if (op == 32) ptr_to[a[0]] = a[2];                             // OpTypePointer
        if (op == 59 && a[2] == 1) inputs.emplace_back(a[1], a[0]);    // OpVariable, Input
        i += len;
    }
    std::vector<StageInput> out;
    for (const auto& [var, ptr] : inputs) {
        const auto loc = location.find(var);
        if (loc == location.end()) continue;  // a built-in
        uint32_t t = ptr_to[ptr], n = 1;
        if (vec_of.count(t)) { n = vec_n[t]; t = vec_of[t]; }
        static const VkFormat f[4] = {VK_FORMAT_R32_SFLOAT, VK_FORMAT_R32G32_SFLOAT, VK_FORMAT_R32G32B32_SFLOAT,
                                      VK_FORMAT_R32G32B32A32_SFLOAT};
        static const VkFormat u[4] = {VK_FORMAT_R32_UINT, VK_FORMAT_R32G32_UINT, VK_FORMAT_R32G32B32_UINT,
                                      VK_FORMAT_R32G32B32A32_UINT};
        static const VkFormat s[4] = {VK_FORMAT_R32_SINT, VK_FORMAT_R32G32_SINT, VK_FORMAT_R32G32B32_SINT,
                                      VK_FORMAT_R32G32B32A32_SINT};
        n = n < 1 ? 1 : (n > 4 ? 4 : n);
        out.push_back({loc->second, is_float.count(t) ? f[n - 1] : (int_signed[t] ? s[n - 1] : u[n - 1])});
    }
    return out;
}

std::vector<uint32_t> parse_list(const char* s) {
    std::vector<uint32_t> v;
    while (s && *s) {
        v.push_back(static_cast<uint32_t>(std::strtoul(s, const_cast<char**>(&s), 10)));
        if (*s == ',') ++s;
    }
    return v;
}

#define CHECK(call)                                        \
    do {                                                   \
        const VkResult r_ = (call);                        \
        if (r_ != VK_SUCCESS) {                            \
            say("FAILED: %s -> VkResult %d", #call, r_);   \
            std::exit(2);                                  \
        }                                                  \
    } while (0)

// The parts of Android's hardware/hardware.h and hardware/hwvulkan.h needed to open a driver without the loader
// (LP64 layouts, as in rt_probe.cpp). A driver .so exports one symbol, the module "HMI"; its "vk0" device carries the
// entry points.
struct HwModule;
struct HwMethods {
    int (*open)(const HwModule* module, const char* id, void** device);
};
struct HwModule {
    uint32_t tag;  // 'HWMT'
    uint16_t module_api_version, hal_api_version;
    const char* id;  // "vulkan"
    const char* name;
    const char* author;
    HwMethods* methods;
};
struct HwVulkanDevice {
    uint32_t tag;  // 'HWDT'
    uint32_t version;
    void* module;
    uint64_t reserved[12];
    void* close;
    void* enumerate_instance_extension_properties;
    PFN_vkCreateInstance create_instance;
    PFN_vkGetInstanceProcAddr get_instance_proc_addr;
};

// vkGetInstanceProcAddr and vkCreateInstance of the system loader or of a driver file. False with a message.
bool open_driver(const std::string& driver, PFN_vkGetInstanceProcAddr& gipa, PFN_vkCreateInstance& create) {
    if (driver.empty()) {
        void* so = dlopen("libvulkan.so", RTLD_NOW);
        gipa = so ? reinterpret_cast<PFN_vkGetInstanceProcAddr>(dlsym(so, "vkGetInstanceProcAddr")) : nullptr;
        if (!gipa) {
            say("cannot load libvulkan.so: %s", dlerror());
            return false;
        }
        create = reinterpret_cast<PFN_vkCreateInstance>(gipa(nullptr, "vkCreateInstance"));
    } else {
        void* so = dlopen(driver.c_str(), RTLD_NOW);
        const HwModule* mod = so ? static_cast<const HwModule*>(dlsym(so, "HMI")) : nullptr;
        if (!mod) {
            say("cannot load %s as a driver: %s", driver.c_str(), dlerror());
            return false;
        }
        if (mod->tag != 0x48574d54u || !mod->id || std::strcmp(mod->id, "vulkan") != 0 || !mod->methods) {
            say("%s: HMI is not a Vulkan HAL module (tag 0x%x)", driver.c_str(), mod->tag);
            return false;
        }
        void* dev = nullptr;
        const int rc = mod->methods->open(mod, "vk0", &dev);
        const HwVulkanDevice* hd = static_cast<const HwVulkanDevice*>(dev);
        if (rc != 0 || !hd || hd->tag != 0x48574454u) {
            say("%s: opening the HAL device failed (%d)", driver.c_str(), rc);
            return false;
        }
        gipa = hd->get_instance_proc_addr;
        create = hd->create_instance;
    }
    if (!gipa || !create) {
        say("the driver gave no vkCreateInstance");
        return false;
    }
    return true;
}

// The file name without directories: labels of STATS lines and ir= files.
std::string base_name(const char* path) {
    const char* s = std::strrchr(path, '/');
    return s ? s + 1 : path;
}

// One line per executable of the pipeline: "STATS\t<label>\t<executable>\t<name>=<value>\t...". With ir_dir, the
// driver's internal representations go to <ir_dir>/<label>.<executable index>.<name>.txt.
void print_stats(VkDevice dev, VkPipeline p, const std::string& label, const std::string& ir_dir) {
    if (!vkGetPipelineExecutablePropertiesKHR || !vkGetPipelineExecutableStatisticsKHR) return;
    VkPipelineInfoKHR pi{VK_STRUCTURE_TYPE_PIPELINE_INFO_KHR};
    pi.pipeline = p;
    uint32_t ne = 0;
    if (vkGetPipelineExecutablePropertiesKHR(dev, &pi, &ne, nullptr) != VK_SUCCESS) return;
    std::vector<VkPipelineExecutablePropertiesKHR> ep(ne, {VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_PROPERTIES_KHR});
    vkGetPipelineExecutablePropertiesKHR(dev, &pi, &ne, ep.data());
    for (uint32_t e = 0; e < ne; ++e) {
        VkPipelineExecutableInfoKHR ei{VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_INFO_KHR};
        ei.pipeline = p;
        ei.executableIndex = e;
        uint32_t ns = 0;
        vkGetPipelineExecutableStatisticsKHR(dev, &ei, &ns, nullptr);
        std::vector<VkPipelineExecutableStatisticKHR> st(ns, {VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_STATISTIC_KHR});
        vkGetPipelineExecutableStatisticsKHR(dev, &ei, &ns, st.data());
        std::string line = "STATS\t" + label + "\t" + ep[e].name + " (subgroup " +
                           std::to_string(ep[e].subgroupSize) + ")";
        for (const auto& s : st) {
            char v[64];
            switch (s.format) {
                case VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_BOOL32_KHR:
                    std::snprintf(v, sizeof(v), "%u", s.value.b32);
                    break;
                case VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_INT64_KHR:
                    std::snprintf(v, sizeof(v), "%lld", static_cast<long long>(s.value.i64));
                    break;
                case VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_UINT64_KHR:
                    std::snprintf(v, sizeof(v), "%llu", static_cast<unsigned long long>(s.value.u64));
                    break;
                default:
                    std::snprintf(v, sizeof(v), "%g", s.value.f64);
                    break;
            }
            line += std::string("\t") + s.name + "=" + v;
        }
        say("%s", line.c_str());
        if (ir_dir.empty() || !vkGetPipelineExecutableInternalRepresentationsKHR) continue;
        uint32_t nr = 0;
        vkGetPipelineExecutableInternalRepresentationsKHR(dev, &ei, &nr, nullptr);
        std::vector<VkPipelineExecutableInternalRepresentationKHR> ir(
            nr, {VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_INTERNAL_REPRESENTATION_KHR});
        vkGetPipelineExecutableInternalRepresentationsKHR(dev, &ei, &nr, ir.data());  // sizes
        std::vector<std::vector<char>> data(nr);
        for (uint32_t r = 0; r < nr; ++r) {
            data[r].resize(ir[r].dataSize + 1, 0);
            ir[r].pData = data[r].data();
        }
        vkGetPipelineExecutableInternalRepresentationsKHR(dev, &ei, &nr, ir.data());
        for (uint32_t r = 0; r < nr; ++r) {
            std::string name = ir[r].name;
            for (char& c : name) c = (c == ' ' || c == '/') ? '_' : c;
            const std::string path = ir_dir + "/" + label + "." + std::to_string(e) + "." + name + ".txt";
            if (FILE* f = std::fopen(path.c_str(), "wb")) {
                std::fwrite(data[r].data(), 1, ir[r].isText ? std::strlen(data[r].data()) : ir[r].dataSize, f);
                std::fclose(f);
            }
        }
    }
}

// The user-defined Input or Output variables of a shader: location, Index decoration, whether the type is a uint
// vector (the translator's interface variables are all 4-vectors of f32 or u32; see fs mode).
struct IoVar {
    uint32_t location = 0, index = 0;
    bool is_uint = false;
};
std::vector<IoVar> io_vars(const std::vector<uint32_t>& spv, uint32_t storage_class) {
    std::map<uint32_t, uint32_t> location, index, ptr_to, vec_of;
    std::map<uint32_t, bool> is_int;
    std::vector<std::pair<uint32_t, uint32_t>> vars;  // variable id, pointer type
    for (size_t i = 5; i < spv.size();) {
        const uint32_t op = spv[i] & 0xFFFF, len = spv[i] >> 16;
        if (len == 0) break;
        const uint32_t* a = &spv[i + 1];
        if (op == 71 && len >= 4 && a[1] == 30) location[a[0]] = a[2];  // OpDecorate Location
        if (op == 71 && len >= 4 && a[1] == 32) index[a[0]] = a[2];     // OpDecorate Index
        if (op == 21) is_int[a[0]] = true;                              // OpTypeInt
        if (op == 23) vec_of[a[0]] = a[1];                              // OpTypeVector
        if (op == 32) ptr_to[a[0]] = a[2];                              // OpTypePointer
        if (op == 59 && a[2] == storage_class) vars.emplace_back(a[1], a[0]);
        i += len;
    }
    std::vector<IoVar> out;
    for (const auto& [var, ptr] : vars) {
        const auto loc = location.find(var);
        if (loc == location.end()) continue;  // a built-in
        uint32_t t = ptr_to[ptr];
        if (vec_of.count(t)) t = vec_of[t];
        IoVar v;
        v.location = loc->second;
        v.index = index.count(var) ? index[var] : 0;
        v.is_uint = is_int.count(t) != 0;
        out.push_back(v);
    }
    return out;
}

// A vertex shader for a fragment shader measured alone: vec4 attribute 0 -> Position, and for every FS input at
// location L an attribute at L + 1 of the same type copied to output L. Values come from attributes, not
// constants, so the driver's varying linking cannot fold them into the FS.
std::vector<uint32_t> make_passthrough_vs(const std::vector<IoVar>& fs_inputs) {
    enum : uint32_t { kVoid = 1, kFn, kF32, kV4f, kU32, kV4u, kInF, kOutF, kInU, kOutU, kMain, kLabel, kFirst };
    uint32_t next = kFirst;
    const uint32_t pos_in = next++, pos_out = next++;
    struct Pair {
        uint32_t in, out, load, location;
        bool is_uint;
    };
    std::vector<Pair> pairs;
    for (const IoVar& v : fs_inputs) pairs.push_back({next++, next++, 0, v.location, v.is_uint});
    const uint32_t pos_load = next++;
    for (Pair& p : pairs) p.load = next++;

    std::vector<uint32_t> w = {0x07230203u, 0x00010000u, 0, next, 0};
    auto op = [&](uint32_t code, std::initializer_list<uint32_t> args) {
        w.push_back((static_cast<uint32_t>(args.size() + 1) << 16) | code);
        w.insert(w.end(), args);
    };
    op(17, {1});     // OpCapability Shader
    op(14, {0, 1});  // OpMemoryModel Logical GLSL450
    std::vector<uint32_t> ep = {0, kMain, 0x6E69616Du, 0};  // Vertex, %main, "main"
    ep.push_back(pos_in);
    ep.push_back(pos_out);
    for (const Pair& p : pairs) {
        ep.push_back(p.in);
        ep.push_back(p.out);
    }
    w.push_back((static_cast<uint32_t>(ep.size() + 1) << 16) | 15);  // OpEntryPoint
    w.insert(w.end(), ep.begin(), ep.end());
    op(71, {pos_in, 30, 0});   // Location 0
    op(71, {pos_out, 11, 0});  // BuiltIn Position
    for (const Pair& p : pairs) {
        op(71, {p.in, 30, p.location + 1});
        op(71, {p.out, 30, p.location});
    }
    op(19, {kVoid});
    op(33, {kFn, kVoid});
    op(22, {kF32, 32});
    op(23, {kV4f, kF32, 4});
    op(21, {kU32, 32, 0});
    op(23, {kV4u, kU32, 4});
    op(32, {kInF, 1, kV4f});
    op(32, {kOutF, 3, kV4f});
    op(32, {kInU, 1, kV4u});
    op(32, {kOutU, 3, kV4u});
    op(59, {kInF, pos_in, 1});
    op(59, {kOutF, pos_out, 3});
    for (const Pair& p : pairs) {
        op(59, {p.is_uint ? kInU : kInF, p.in, 1});
        op(59, {p.is_uint ? kOutU : kOutF, p.out, 3});
    }
    op(54, {kVoid, kMain, 0, kFn});  // OpFunction
    op(248, {kLabel});
    op(61, {kV4f, pos_load, pos_in});  // OpLoad
    op(62, {pos_out, pos_load});       // OpStore
    for (const Pair& p : pairs) {
        op(61, {p.is_uint ? kV4u : kV4f, p.load, p.in});
        op(62, {p.out, p.load});
    }
    op(253, {});  // OpReturn
    op(56, {});   // OpFunctionEnd
    return w;
}

}  // namespace
