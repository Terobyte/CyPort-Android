// qgl_probe: compiles translated SPIR-V with the phone's Vulkan driver outside the game.
//
// Why: Qualcomm's proprietary driver crashes inside its shader compiler (libllvm-qgl.so) on some of the SPIR-V the
// translator produces, and inside the app such a crash costs a full start per attempt. This runs from `adb shell`
// in a fraction of a second, so a shader can be cut down (by hand or with spirv-reduce) until the construct that
// breaks the compiler is left.
//
// It also measures what the driver's compiler made of a shader (docs/runtime-audit.md, phase 4: "нужен замер
// инструкций"): with VK_KHR_pipeline_executable_properties every pipeline is created with statistics capture and
// one STATS line per executable is printed (Turnip: instruction count, registers, waves, sync bits, preamble size;
// Qualcomm: what its driver reports). tools/qgl_probe/shader_stats.py runs it over corpus directories and compares.
//
// Build and run: py -3 tools/qgl_probe/run_probe.py ...   (see that script)
//   qgl_probe [driver=<driver.so>] [ir=<dir>] info
//   qgl_probe [driver=...] [ir=...] gfx  <vs.spv> <fs.spv> [colors=37,37] [depth=130]
//   qgl_probe [driver=...] [ir=...] comp <cs.spv> [<cs.spv> ...]
//   qgl_probe [driver=...] [ir=...] fs   <fs.spv> [<fs.spv> ...] [depth=130]
// driver=  a driver package's .so (Turnip) opened without the loader, as the runtime's custom driver hook does;
//          default: the system driver through libvulkan.so.
// ir=      also write the driver's internal representations (Turnip: NIR and ir3 disassembly) to <dir>.
// fs       a fragment shader alone: the vertex shader is generated (vec4 attribute -> output per FS input, so the
//          driver cannot fold the varyings into constants), color attachments follow the FS outputs (float ->
//          R16G16B16A16_SFLOAT, uint -> R32G32B32A32_UINT, Index 1 -> dual-source blending on attachment 0).
// With several files every one is compiled in turn: "BEGIN <file>" before it (a driver crash names the culprit),
// then "OK <file>" or "FAILED <file> VkResult n" and its STATS lines.
// Exit code: 0 = pipeline(s) created, 2 = Vulkan returned an error, 139 (SIGSEGV) etc. = the driver crashed.
//
// The pipeline layout mirrors metal_runtime.cpp's shared bindless layout (8 bindings, 168 bytes of push constants):
// the shaders reference those bindings, and a different layout would be a different compile.
#include "probe_common.inl"

int main(int raw_argc, char** raw_argv) {
    // driver= and ir= may stand anywhere; the rest keeps its order (argv[1] = mode).
    std::string driver, ir_dir;
    std::vector<char*> args;
    for (int i = 0; i < raw_argc; ++i) {
        if (i > 0 && std::strncmp(raw_argv[i], "driver=", 7) == 0) {
            driver = raw_argv[i] + 7;
        } else if (i > 0 && std::strncmp(raw_argv[i], "ir=", 3) == 0) {
            ir_dir = raw_argv[i] + 3;
        } else {
            args.push_back(raw_argv[i]);
        }
    }
    const int argc = static_cast<int>(args.size());
    char** argv = args.data();
    if (argc < 2) {
        say("usage: qgl_probe [driver=<so>] [ir=<dir>] info | gfx <vs.spv> <fs.spv> [colors=37,37] [depth=130] | "
            "comp <cs.spv>... | fs <fs.spv>... [depth=130]");
        return 3;
    }
    const std::string mode = argv[1];

    PFN_vkGetInstanceProcAddr gipa = nullptr;
    PFN_vkCreateInstance create_instance = nullptr;
    if (!open_driver(driver, gipa, create_instance)) return 3;
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.apiVersion = VK_API_VERSION_1_3;
    VkInstanceCreateInfo ici{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ici.pApplicationInfo = &app;
    VkInstance inst = VK_NULL_HANDLE;
    CHECK(create_instance(&ici, nullptr, &inst));
#define X(n)                                                  \
    vk##n = reinterpret_cast<PFN_vk##n>(gipa(inst, "vk" #n)); \
    if (!vk##n) {                                             \
        say("the driver has no vk" #n);                       \
        return 2;                                             \
    }
    INSTANCE_FUNCS(X)
#undef X
    uint32_t n = 1;
    VkPhysicalDevice pd = VK_NULL_HANDLE;
    vkEnumeratePhysicalDevices(inst, &n, &pd);
    if (pd == VK_NULL_HANDLE) {
        say("no physical device");
        return 2;
    }
    VkPhysicalDeviceSubgroupProperties sg{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES};
    VkPhysicalDeviceDriverProperties drv{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES};
    drv.pNext = &sg;
    VkPhysicalDeviceProperties2 props{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
    props.pNext = &drv;
    vkGetPhysicalDeviceProperties2(pd, &props);
    // Stages: 0x1 vertex, 0x10 fragment, 0x20 compute. Operations: 0x1 basic, 0x2 vote, 0x4 arithmetic, 0x8 ballot,
    // 0x10 shuffle, 0x20 shuffle relative, 0x40 clustered, 0x80 quad.
    say("subgroups: size %u, stages 0x%x, operations 0x%x, quad ops in all stages %u", sg.subgroupSize,
        sg.supportedStages, sg.supportedOperations, sg.quadOperationsInAllStages);
    say("device: %s, api %u.%u.%u, driver '%s' %s", props.properties.deviceName,
        VK_API_VERSION_MAJOR(props.properties.apiVersion), VK_API_VERSION_MINOR(props.properties.apiVersion),
        VK_API_VERSION_PATCH(props.properties.apiVersion), drv.driverName, drv.driverInfo);

    // Every feature the driver has, as the runtime's shaders need a good part of them (64-bit integers, buffer
    // device addresses, descriptor indexing, scalar layout, ...).
    VkPhysicalDeviceVulkan13Features f13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
    VkPhysicalDeviceVulkan12Features f12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
    f12.pNext = &f13;
    VkPhysicalDeviceVulkan11Features f11{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES};
    f11.pNext = &f12;
    VkPhysicalDeviceFeatures2 f2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
    f2.pNext = &f11;
    vkGetPhysicalDeviceFeatures2(pd, &f2);
    say("features: int64=%u bda=%u descIndexing=%u runtimeArray=%u scalarLayout=%u vulkanMemoryModel=%u "
        "maxPush=%u", f2.features.shaderInt64, f12.bufferDeviceAddress, f12.descriptorIndexing,
        f12.runtimeDescriptorArray, f12.scalarBlockLayout, f12.vulkanMemoryModel,
        props.properties.limits.maxPushConstantsSize);
    if (mode == "info") return 0;

    // VK_KHR_shader_maximal_reconvergence (newer than the NDK's headers): a feature struct with one VkBool32.
    struct MaxReconvFeatures {
        VkStructureType sType;
        void* pNext;
        VkBool32 shaderMaximalReconvergence;
    } mrf{static_cast<VkStructureType>(1000434000), nullptr, VK_TRUE};
    VkPhysicalDevicePipelineExecutablePropertiesFeaturesKHR pef{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_EXECUTABLE_PROPERTIES_FEATURES_KHR};
    pef.pipelineExecutableInfo = VK_TRUE;
    std::vector<const char*> dev_exts;
    bool has_mr = false, has_pe = false;
    {
        uint32_t ne = 0;
        vkEnumerateDeviceExtensionProperties(pd, nullptr, &ne, nullptr);
        std::vector<VkExtensionProperties> ep(ne);
        vkEnumerateDeviceExtensionProperties(pd, nullptr, &ne, ep.data());
        for (const auto& e : ep) {
            has_mr |= std::strcmp(e.extensionName, "VK_KHR_shader_maximal_reconvergence") == 0;
            has_pe |= std::strcmp(e.extensionName, VK_KHR_PIPELINE_EXECUTABLE_PROPERTIES_EXTENSION_NAME) == 0;
        }
    }
    void** tail = &f13.pNext;
    if (has_mr) {
        dev_exts.push_back("VK_KHR_shader_maximal_reconvergence");
        *tail = &mrf;
        tail = &mrf.pNext;
    }
    if (has_pe) {
        dev_exts.push_back(VK_KHR_PIPELINE_EXECUTABLE_PROPERTIES_EXTENSION_NAME);
        *tail = &pef;
    }
    say("maximal reconvergence extension: %s; pipeline statistics: %s", has_mr ? "enabled" : "not available",
        has_pe ? "enabled" : "not available");

    float prio = 1.0f;
    VkDeviceQueueCreateInfo qci{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    qci.queueCount = 1;
    qci.pQueuePriorities = &prio;
    VkDeviceCreateInfo dci{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    dci.pNext = &f2;
    dci.queueCreateInfoCount = 1;
    dci.pQueueCreateInfos = &qci;
    dci.enabledExtensionCount = static_cast<uint32_t>(dev_exts.size());
    dci.ppEnabledExtensionNames = dev_exts.data();
    VkDevice dev = VK_NULL_HANDLE;
    CHECK(vkCreateDevice(pd, &dci, nullptr, &dev));
#define X(n)                                                           \
    vk##n = reinterpret_cast<PFN_vk##n>(vkGetDeviceProcAddr(dev, "vk" #n)); \
    if (!vk##n) {                                                      \
        say("the driver has no vk" #n);                                \
        return 2;                                                      \
    }
    DEVICE_FUNCS(X)
#undef X
    if (has_pe) {
#define X(n) vk##n = reinterpret_cast<PFN_vk##n>(vkGetDeviceProcAddr(dev, "vk" #n));
        STATS_FUNCS(X)
#undef X
    }
    // Pipelines are created with statistics (and, with ir=, internal representations) captured.
    const VkPipelineCreateFlags capture =
        has_pe ? (VK_PIPELINE_CREATE_CAPTURE_STATISTICS_BIT_KHR |
                  (ir_dir.empty() ? 0 : VK_PIPELINE_CREATE_CAPTURE_INTERNAL_REPRESENTATIONS_BIT_KHR))
               : 0;

    // The shared bindless layout of metal_runtime.cpp.
    constexpr uint32_t kSlots = 65536, kSamplers = 1024;  // kMaxBindlessTextures, kMaxBindlessSamplers
    const VkDescriptorType types[8] = {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, VK_DESCRIPTOR_TYPE_SAMPLER,
                                       VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,
                                       VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
                                       VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, VK_DESCRIPTOR_TYPE_SAMPLER};
    VkDescriptorSetLayoutBinding b[8]{};
    VkDescriptorBindingFlags bf[8];
    for (uint32_t i = 0; i < 8; ++i) {
        b[i].binding = i;
        b[i].descriptorType = types[i];
        b[i].descriptorCount = types[i] == VK_DESCRIPTOR_TYPE_SAMPLER ? kSamplers : kSlots;
        b[i].stageFlags = VK_SHADER_STAGE_ALL;
        bf[i] = VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT | VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT;
    }
    VkDescriptorSetLayoutBindingFlagsCreateInfo bfci{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO};
    bfci.bindingCount = 8;
    bfci.pBindingFlags = bf;
    VkDescriptorSetLayoutCreateInfo dslci{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    dslci.pNext = &bfci;
    dslci.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT;
    dslci.bindingCount = 8;
    dslci.pBindings = b;
    VkDescriptorSetLayout dsl = VK_NULL_HANDLE;
    CHECK(vkCreateDescriptorSetLayout(dev, &dslci, nullptr, &dsl));
    VkPushConstantRange pcr{VK_SHADER_STAGE_ALL, 0, 168};
    VkPipelineLayoutCreateInfo plci{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    plci.setLayoutCount = 1;
    plci.pSetLayouts = &dsl;
    plci.pushConstantRangeCount = 1;
    plci.pPushConstantRanges = &pcr;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    CHECK(vkCreatePipelineLayout(dev, &plci, nullptr, &layout));

    auto module_of_words = [&](const std::vector<uint32_t>& spv) {
        VkShaderModuleCreateInfo smci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        smci.codeSize = spv.size() * 4;
        smci.pCode = spv.data();
        VkShaderModule m = VK_NULL_HANDLE;
        CHECK(vkCreateShaderModule(dev, &smci, nullptr, &m));
        return m;
    };
    auto module_of = [&](const char* path) {
        const std::vector<uint32_t> spv = read_spv(path);
        say("module %s (%zu words)...", path, spv.size());
        return module_of_words(spv);
    };

    #include "probe_comp.inl"
    #include "probe_fs.inl"
    #include "probe_run.inl"
    #include "probe_gfx.inl"
}
