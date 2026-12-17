#include "vk_context.hpp"

#ifdef __ANDROID__
#include <android/native_window.h>

#include "vk_driver_loader.hpp"
#endif

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <mutex>
#include <string>
#include <unordered_set>
#include <vector>

#include "../../core/device_info.hpp"
#include "../../core/logger.hpp"
#include "gpu_allocator.hpp"

namespace cyport::gfx::vk {
namespace {
constexpr const char* kTag = "CYP_VK";
}  // namespace

VkContext::VkContext() = default;

VkContext::~VkContext() {
    shutdown();
}

bool VkContext::create_instance(const std::vector<const char*>& inst_exts, const VkDriverConfig* driver) {
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.pApplicationName = "CyPort-Android";
    app.apiVersion = VK_API_VERSION_1_3;

    VkInstanceCreateInfo ici{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ici.pApplicationInfo = &app;
    ici.enabledExtensionCount = static_cast<uint32_t>(inst_exts.size());
    ici.ppEnabledExtensionNames = inst_exts.empty() ? nullptr : inst_exts.data();

    // DIAGNOSTIC (marker cyport_vk_validation -> CYPORT_VK_VALIDATION, 2026-12-05, Adreno 830 DEVICE_LOST hunt): the
    // Khronos validation layer, bundled only in debug APKs (tools/build_apk.py --validation-layer), with
    // synchronization validation: hazards between passes, copies and dispatches that lack a barrier. "sync" turns the
    // other checks off (they would flood the log about the bindless design and cost more time); "core" keeps them.
    // Accesses through buffer device addresses (argument buffers) are invisible to it.
    const char* val_mode = std::getenv("CYPORT_VK_VALIDATION");
    const char* kValLayer = "VK_LAYER_KHRONOS_validation";
    std::vector<const char*> exts_val;
    VkValidationFeatureEnableEXT val_enable[] = {VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT};
    VkValidationFeatureDisableEXT val_disable[] = {
        VK_VALIDATION_FEATURE_DISABLE_CORE_CHECKS_EXT, VK_VALIDATION_FEATURE_DISABLE_SHADERS_EXT,
        VK_VALIDATION_FEATURE_DISABLE_THREAD_SAFETY_EXT, VK_VALIDATION_FEATURE_DISABLE_API_PARAMETERS_EXT,
        VK_VALIDATION_FEATURE_DISABLE_OBJECT_LIFETIMES_EXT};
    VkValidationFeaturesEXT val_features{VK_STRUCTURE_TYPE_VALIDATION_FEATURES_EXT};
    val_features.enabledValidationFeatureCount = 1;
    val_features.pEnabledValidationFeatures = val_enable;
    const bool val_core = val_mode && std::strcmp(val_mode, "core") == 0;
    val_features.disabledValidationFeatureCount = val_core ? 0u : static_cast<uint32_t>(std::size(val_disable));
    val_features.pDisabledValidationFeatures = val_disable;
    auto setup_validation = [&](const char* label) {
        ici.enabledLayerCount = 0;
        ici.ppEnabledLayerNames = nullptr;
        ici.pNext = nullptr;
        ici.enabledExtensionCount = static_cast<uint32_t>(inst_exts.size());
        ici.ppEnabledExtensionNames = inst_exts.empty() ? nullptr : inst_exts.data();
        validation_ = false;
        if (!val_mode || !vkGetInstanceProcAddr) return;
        auto enum_layers = reinterpret_cast<PFN_vkEnumerateInstanceLayerProperties>(
            vkGetInstanceProcAddr(VK_NULL_HANDLE, "vkEnumerateInstanceLayerProperties"));
        auto enum_exts = reinterpret_cast<PFN_vkEnumerateInstanceExtensionProperties>(
            vkGetInstanceProcAddr(VK_NULL_HANDLE, "vkEnumerateInstanceExtensionProperties"));
        uint32_t n = 0;
        std::vector<VkLayerProperties> layers;
        if (enum_layers && enum_layers(&n, nullptr) == VK_SUCCESS && n) {
            layers.resize(n);
            enum_layers(&n, layers.data());
            layers.resize(n);
        }
        std::string names;
        bool found = false;
        for (const auto& l : layers) {
            names += names.empty() ? "" : ", ";
            names += l.layerName;
            found = found || std::strcmp(l.layerName, kValLayer) == 0;
        }
        if (!found) {
            CYP_LOGE(kTag, "Validation requested (%s) but %s is not available on the %s loader (layers: %s): this APK "
                     "has no layer inside (build with --validation-layer)", val_mode, kValLayer, label,
                     names.empty() ? "none" : names.c_str());
            return;
        }
        bool debug_utils = false;
        if (enum_exts && enum_exts(kValLayer, &n, nullptr) == VK_SUCCESS && n) {
            std::vector<VkExtensionProperties> le(n);
            enum_exts(kValLayer, &n, le.data());
            for (uint32_t i = 0; i < n; ++i) {
                debug_utils = debug_utils || std::strcmp(le[i].extensionName, VK_EXT_DEBUG_UTILS_EXTENSION_NAME) == 0;
            }
        }
        exts_val = inst_exts;
        if (debug_utils) exts_val.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
        exts_val.push_back(VK_EXT_VALIDATION_FEATURES_EXTENSION_NAME);
        ici.enabledExtensionCount = static_cast<uint32_t>(exts_val.size());
        ici.ppEnabledExtensionNames = exts_val.data();
        ici.enabledLayerCount = 1;
        ici.ppEnabledLayerNames = &kValLayer;
        ici.pNext = &val_features;
        validation_ = debug_utils;
        CYP_LOGW(kTag, "Validation layer %s ON (%s checks, %s loader): messages are logged as CYP_VKVAL%s", kValLayer,
                 val_core ? "core + synchronization" : "synchronization only", label,
                 debug_utils ? "" : " - NOT: the layer has no VK_EXT_debug_utils, it reports to logcat only");
    };

    auto try_create = [&](const char* label) -> bool {
        setup_validation(label);
        app.apiVersion = VK_API_VERSION_1_3;
        VkResult r = vkCreateInstance(&ici, nullptr, &instance_);
        if (r != VK_SUCCESS && ici.enabledLayerCount) {
            CYP_LOGE(kTag, "vkCreateInstance with the validation layer failed: %d; retrying without it", r);
            setup_validation(label);  // resets the layer fields first
            ici.enabledLayerCount = 0;
            ici.ppEnabledLayerNames = nullptr;
            ici.pNext = nullptr;
            ici.enabledExtensionCount = static_cast<uint32_t>(inst_exts.size());
            ici.ppEnabledExtensionNames = inst_exts.empty() ? nullptr : inst_exts.data();
            validation_ = false;
            r = vkCreateInstance(&ici, nullptr, &instance_);
        }
        if (r != VK_SUCCESS) {
            CYP_LOGW(kTag, "vkCreateInstance(api 1.3) on %s driver failed: %d, retrying api 1.1", label, r);
            app.apiVersion = VK_API_VERSION_1_1;
            r = vkCreateInstance(&ici, nullptr, &instance_);
        }
        if (r != VK_SUCCESS) {
            CYP_LOGE(kTag, "vkCreateInstance on %s driver failed: %d", label, r);
            instance_ = VK_NULL_HANDLE;
            return false;
        }
        return true;
    };

#ifdef __ANDROID__
    if (driver && !driver->driver_lib.empty()) {
        const std::string label = "custom:" + driver->driver_lib;
        void* loader = open_custom_vulkan_loader(*driver);
        if (!loader) {
            CYP_LOGE(kTag, "Custom driver %s/%s not loaded, falling back to the system driver",
                     driver->driver_dir.c_str(), driver->driver_lib.c_str());
        } else if (!load_vulkan_global_functions(loader, label.c_str())) {
            CYP_LOGE(kTag, "Custom loader copy has no usable entry points, falling back to the system driver");
        } else if (try_create(label.c_str())) {
            const std::string status = custom_driver_status();
            CYP_LOGI(kTag, "Custom driver hook status: %s", status.c_str());
            if (custom_driver_hal_loaded()) {
                driver_label_ = label;
                load_vulkan_instance_functions(instance_);
                install_validation_messenger();
                return true;
            }
            // The loader copy found a HAL, but not through our hook: that is the system driver.
            CYP_LOGE(kTag, "Instance was created but the custom HAL was not loaded by the hook; "
                           "dropping it and using the system driver");
            vkDestroyInstance(instance_, nullptr);
            instance_ = VK_NULL_HANDLE;
        } else {
            CYP_LOGE(kTag, "Custom driver rejected vkCreateInstance (hook status: %s), falling back "
                           "to the system driver", custom_driver_status().c_str());
        }
    }
#else
    (void)driver;
#endif

    void* sys = open_system_vulkan_loader();
    if (!load_vulkan_global_functions(sys, "system")) return false;
    if (!try_create("system")) return false;
    driver_label_ = "system";
    load_vulkan_instance_functions(instance_);
    install_validation_messenger();
    return true;
}

bool VkContext::init(ANativeWindow* window, uint32_t width, uint32_t height, const VkDriverConfig* driver) {
    if (device_ != VK_NULL_HANDLE) return true;

    std::vector<const char*> inst_exts;
    if (window) {
#ifdef __ANDROID__
        inst_exts.push_back(VK_KHR_SURFACE_EXTENSION_NAME);
        inst_exts.push_back(VK_KHR_ANDROID_SURFACE_EXTENSION_NAME);
#endif
    } else {
        has_headless_ = true;
    }

    if (!create_instance(inst_exts, driver)) return false;

    uint32_t gpu_count = 0;
    vkEnumeratePhysicalDevices(instance_, &gpu_count, nullptr);
    if (gpu_count == 0) {
        CYP_LOGE(kTag, "No Vulkan physical devices");
        return false;
    }
    std::vector<VkPhysicalDevice> gpus(gpu_count);
    vkEnumeratePhysicalDevices(instance_, &gpu_count, gpus.data());
    physical_device_ = gpus[0];

    VkPhysicalDeviceProperties props{};
    vkGetPhysicalDeviceProperties(physical_device_, &props);
    vkGetPhysicalDeviceMemoryProperties(physical_device_, &mem_props_);
    max_sampler_aniso_ = props.limits.maxSamplerAnisotropy;
    buffer_image_granularity_ = std::max<VkDeviceSize>(1, props.limits.bufferImageGranularity);
    // vendorID / deviceID: on Turnip the deviceID carries the chip id (0x44030000 Adreno 825 = A8xx gen1;
    // 0x44030a20 829 / 0x44050a31 840 = gen2; docs/device_compat.md), which tells the GPU generation apart.
    CYP_LOGI(kTag, "Selected GPU: %s (api %u.%u.%u) vendorID 0x%x deviceID 0x%x",
             props.deviceName,
             VK_VERSION_MAJOR(props.apiVersion),
             VK_VERSION_MINOR(props.apiVersion),
             VK_VERSION_PATCH(props.apiVersion), props.vendorID, props.deviceID);
    device::set_gpu_identity(props.vendorID, props.deviceID, props.deviceName);
    {
        // Which memory a CPU-visible buffer gets (find_memory_type takes the first type that has the flags). Turnip
        // lists a write-combined type first and a cached, IO-coherent one second, the latter only when the kernel
        // supports it.
        std::string types;
        char tb[32];
        for (uint32_t i = 0; i < mem_props_.memoryTypeCount; ++i) {
            std::snprintf(tb, sizeof(tb), "%s%u=0x%x", i ? ", " : "", i, mem_props_.memoryTypes[i].propertyFlags);
            types += tb;
        }
        const VkMemoryPropertyFlags coh = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        CYP_LOGI(kTag, "Memory types (1 device-local, 2 host-visible, 4 host-coherent, 8 host-cached): %s | mapped "
                 "buffers use type %d, CPU-cached ones type %d (-1 = the driver has none, they stay uncached)",
                 types.c_str(), static_cast<int>(find_memory_type(~0u, coh)),
                 static_cast<int>(find_memory_type(~0u, coh | VK_MEMORY_PROPERTY_HOST_CACHED_BIT)));
    }
    if (props.apiVersion >= VK_API_VERSION_1_2 && vkGetPhysicalDeviceProperties2) {
        VkPhysicalDeviceDriverProperties drv{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES};
        VkPhysicalDeviceProperties2 p2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
        p2.pNext = &drv;
        vkGetPhysicalDeviceProperties2(physical_device_, &p2);
        driver_is_turnip_ = drv.driverID == VK_DRIVER_ID_MESA_TURNIP;
        driver_is_qualcomm_ = drv.driverID == VK_DRIVER_ID_QUALCOMM_PROPRIETARY;
        CYP_LOGI(kTag, "Driver [%s]: id=%d name='%s' info='%s' driverVersion=0x%08x conformance=%u.%u.%u.%u",
                 driver_label_.c_str(), static_cast<int>(drv.driverID), drv.driverName, drv.driverInfo,
                 props.driverVersion, drv.conformanceVersion.major, drv.conformanceVersion.minor,
                 drv.conformanceVersion.subminor, drv.conformanceVersion.patch);
    } else {
        CYP_LOGI(kTag, "Driver [%s]: driverVersion=0x%08x", driver_label_.c_str(), props.driverVersion);
    }

#ifdef __ANDROID__
    if (window) {
        VkAndroidSurfaceCreateInfoKHR sci{VK_STRUCTURE_TYPE_ANDROID_SURFACE_CREATE_INFO_KHR};
        sci.window = window;
        if (vkCreateAndroidSurfaceKHR(instance_, &sci, nullptr, &surface_) != VK_SUCCESS) {
            CYP_LOGE(kTag, "vkCreateAndroidSurfaceKHR failed");
            return false;
        }
    }
#endif

    uint32_t qf_count = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(physical_device_, &qf_count, nullptr);
    std::vector<VkQueueFamilyProperties> qfs(qf_count);
    vkGetPhysicalDeviceQueueFamilyProperties(physical_device_, &qf_count, qfs.data());
    graphics_qf_ = UINT32_MAX;
    for (uint32_t i = 0; i < qf_count; ++i) {
        if (!(qfs[i].queueFlags & VK_QUEUE_GRAPHICS_BIT)) continue;
        if (surface_ != VK_NULL_HANDLE) {
            VkBool32 present = VK_FALSE;
            vkGetPhysicalDeviceSurfaceSupportKHR(physical_device_, i, surface_, &present);
            if (!present) continue;
        }
        graphics_qf_ = i;
        break;
    }
    if (graphics_qf_ == UINT32_MAX) {
        CYP_LOGE(kTag, "No suitable graphics queue family");
        return false;
    }

    uint32_t ext_count = 0;
    vkEnumerateDeviceExtensionProperties(physical_device_, nullptr, &ext_count, nullptr);
    std::vector<VkExtensionProperties> avail_exts(ext_count);
    vkEnumerateDeviceExtensionProperties(physical_device_, nullptr, &ext_count, avail_exts.data());
    std::unordered_set<std::string> avail_set;
    for (const auto& e : avail_exts) avail_set.insert(e.extensionName);
    {
        // The driver's whole extension list, sorted, in lines of ~900 chars: what could be used directly (pipeline
        // libraries, shading rate, descriptor buffers, QCOM extensions...) is read from here, not guessed.
        std::vector<std::string> names;
        names.reserve(avail_exts.size());
        for (const auto& e : avail_exts) names.emplace_back(e.extensionName);
        std::sort(names.begin(), names.end());
        std::string line;
        uint32_t part = 0;
        for (size_t i = 0; i < names.size(); ++i) {
            line += line.empty() ? "" : " ";
            line += names[i];
            if (line.size() > 900 || i + 1 == names.size()) {
                CYP_LOGI(kTag, "Device extensions (%zu) [%u]: %s", names.size(), ++part, line.c_str());
                line.clear();
            }
        }
    }

    std::vector<const char*> dev_exts;
    if (surface_ != VK_NULL_HANDLE && avail_set.count(VK_KHR_SWAPCHAIN_EXTENSION_NAME)) {
        dev_exts.push_back(VK_KHR_SWAPCHAIN_EXTENSION_NAME);
        // When each present reached the screen (Android's own swapchain offers it for every driver): the
        // "Display timing" log line and the swapchain's refresh cycle (0.1.182).
        if (avail_set.count(VK_GOOGLE_DISPLAY_TIMING_EXTENSION_NAME)) {
            dev_exts.push_back(VK_GOOGLE_DISPLAY_TIMING_EXTENSION_NAME);
            has_display_timing_ = true;
        }
    }
    if (avail_set.count(VK_EXT_DEPTH_CLIP_CONTROL_EXTENSION_NAME)) {
        dev_exts.push_back(VK_EXT_DEPTH_CLIP_CONTROL_EXTENSION_NAME);
        has_depth_clip_control_ = true;
    }
    if (avail_set.count(VK_EXT_SCALAR_BLOCK_LAYOUT_EXTENSION_NAME)) {
        dev_exts.push_back(VK_EXT_SCALAR_BLOCK_LAYOUT_EXTENSION_NAME);
    }
    // VK_AMD_buffer_marker (Turnip has it, the Qualcomm driver does not): the only buffer write a command buffer may
    // record INSIDE a render pass. Forensic GPU breadcrumbs use it to mark every draw (draw_breadcrumb, metal
    // runtime); enabling it changes nothing else.
    if (avail_set.count(VK_AMD_BUFFER_MARKER_EXTENSION_NAME)) {
        dev_exts.push_back(VK_AMD_BUFFER_MARKER_EXTENSION_NAME);
        has_buffer_marker_ = true;
    }

    VkPhysicalDeviceVulkan12Features vk12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
    VkPhysicalDeviceVulkan13Features vk13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
    vk12.pNext = &vk13;
    // VK_EXT_device_fault: GPU fault address / vendor report after DEVICE_LOST.
    const bool fault_ext = avail_set.count(VK_EXT_DEVICE_FAULT_EXTENSION_NAME) != 0;
    VkPhysicalDeviceFaultFeaturesEXT fault_feat{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FAULT_FEATURES_EXT};
    const bool eds3_ext = avail_set.count(VK_EXT_EXTENDED_DYNAMIC_STATE_3_EXTENSION_NAME) != 0;
    VkPhysicalDeviceExtendedDynamicState3FeaturesEXT eds3_feat{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_3_FEATURES_EXT};
    // VK_KHR_pipeline_executable_properties: the driver's own compile statistics per shader (registers,
    // waves, spills, preamble size), logged next to the GPU profile (docs/performance.md).
    const bool exec_ext = avail_set.count(VK_KHR_PIPELINE_EXECUTABLE_PROPERTIES_EXTENSION_NAME) != 0;
    VkPhysicalDevicePipelineExecutablePropertiesFeaturesKHR exec_feat{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_EXECUTABLE_PROPERTIES_FEATURES_KHR};
    void** query_tail = &vk13.pNext;
    if (exec_ext) {
        *query_tail = &exec_feat;
        query_tail = &exec_feat.pNext;
    }
    if (fault_ext) {
        *query_tail = &fault_feat;
        query_tail = &fault_feat.pNext;
    }
    if (eds3_ext) {
        *query_tail = &eds3_feat;
        query_tail = &eds3_feat.pNext;
    }
    // Primitive restart on list topologies (Metal restarts every indexed draw at 0xFFFF / 0xFFFFFFFF; without it a
    // restart index in a triangle list is fetched as vertex 0xFFFFFFFF, 64 GiB past a 16-byte vertex buffer).
    const bool lr_ext = avail_set.count(VK_EXT_PRIMITIVE_TOPOLOGY_LIST_RESTART_EXTENSION_NAME) != 0;
    VkPhysicalDevicePrimitiveTopologyListRestartFeaturesEXT lr_feat{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRIMITIVE_TOPOLOGY_LIST_RESTART_FEATURES_EXT};
    if (lr_ext) {
        *query_tail = &lr_feat;
        query_tail = &lr_feat.pNext;
    }
    // Graphics pipeline libraries (DXVK's answer to compile stutter): each shader stage compiled once as a library,
    // pipelines linked from them in milliseconds (metal_runtime_pso_gpl.inl).
    const bool gpl_ext = avail_set.count(VK_EXT_GRAPHICS_PIPELINE_LIBRARY_EXTENSION_NAME) != 0 &&
                         avail_set.count(VK_KHR_PIPELINE_LIBRARY_EXTENSION_NAME) != 0;
    VkPhysicalDeviceGraphicsPipelineLibraryFeaturesEXT gpl_feat{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_GRAPHICS_PIPELINE_LIBRARY_FEATURES_EXT};
    if (gpl_ext) {
        *query_tail = &gpl_feat;
        query_tail = &gpl_feat.pNext;
    }
    // Shader module identifiers (DXVK / vkd3d-proton): a stage names its module by the driver's identifier, so a
    // pipeline the cache already has is created without reading SPIR-V from disk (metal_runtime_pso_library.inl).
    const bool smi_ext = avail_set.count(VK_EXT_SHADER_MODULE_IDENTIFIER_EXTENSION_NAME) != 0;
    VkPhysicalDeviceShaderModuleIdentifierFeaturesEXT smi_feat{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_MODULE_IDENTIFIER_FEATURES_EXT};
    if (smi_ext) {
        *query_tail = &smi_feat;
        query_tail = &smi_feat.pNext;
    }
    // Image compression control: only its query (vkGetImageSubresourceLayout2EXT + VkImageCompressionPropertiesEXT), to log
    // whether the driver keeps its framebuffer compression (UBWC on Adreno) on the game's images. Defaults unchanged.
    const bool icc_ext = avail_set.count(VK_EXT_IMAGE_COMPRESSION_CONTROL_EXTENSION_NAME) != 0;
    VkPhysicalDeviceImageCompressionControlFeaturesEXT icc_feat{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_COMPRESSION_CONTROL_FEATURES_EXT};
    if (icc_ext) {
        *query_tail = &icc_feat;
        query_tail = &icc_feat.pNext;
    }
    // Ray tracing (docs/raytracing.md): ray queries over acceleration structures. VK_KHR_deferred_host_operations
    // is a dependency of VK_KHR_acceleration_structure and has to be enabled with it.
    const bool rt_ext = avail_set.count(VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME) != 0 &&
                        avail_set.count(VK_KHR_RAY_QUERY_EXTENSION_NAME) != 0 &&
                        avail_set.count(VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME) != 0;
    VkPhysicalDeviceAccelerationStructureFeaturesKHR as_feat{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR};
    VkPhysicalDeviceRayQueryFeaturesKHR rq_feat{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR};
    if (rt_ext) {
        as_feat.pNext = &rq_feat;
        *query_tail = &as_feat;
        query_tail = &rq_feat.pNext;
    }
    VkPhysicalDeviceFeatures2 feat2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
    VkPhysicalDeviceVulkan11Features vk11{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES};
    vk11.pNext = &vk12;
    feat2.pNext = &vk11;
    vkGetPhysicalDeviceFeatures2(physical_device_, &feat2);

    has_dynamic_rendering_ = (vk13.dynamicRendering == VK_TRUE);
    has_bda_ = (vk12.bufferDeviceAddress == VK_TRUE);

    {
        // Wave width of translated shaders (kTranslatorWave, vk_context.hpp). Adreno 8xx: 64 only (min == max ==
        // 64), nothing to do. Adreno 6xx / 7xx: 64 or 128; Turnip reports subgroupSize 128 and, without a required
        // size, compiles fragment / compute shaders for SubgroupSize 128 (Mesa tu_shader_key_subgroup_size: api
        // wavesize DOUBLE_ONLY), so the two-cluster SIMD-group model reads the wrong lanes (artifacts, garbage per
        // pixel). VK_EXT_subgroup_size_control (core in 1.3) pins those stages to 64 per pipeline.
        const bool has13 = props.apiVersion >= VK_API_VERSION_1_3;
        VkPhysicalDeviceSubgroupProperties sgp{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES};
        VkPhysicalDeviceVulkan13Properties p13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_PROPERTIES};
        VkPhysicalDeviceProperties2 sp2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
        sp2.pNext = &sgp;
        if (has13) sgp.pNext = &p13;
        vkGetPhysicalDeviceProperties2(physical_device_, &sp2);
        const uint32_t min_sg = has13 ? p13.minSubgroupSize : sgp.subgroupSize;
        const uint32_t max_sg = has13 ? p13.maxSubgroupSize : sgp.subgroupSize;
        constexpr VkShaderStageFlags kNeed = VK_SHADER_STAGE_FRAGMENT_BIT | VK_SHADER_STAGE_COMPUTE_BIT;
        // SPIR-V 1.5 without ALLOW_VARYING_SUBGROUP_SIZE: SubgroupSize equals the reported subgroupSize, so a
        // device reporting 64 already gives the translator its 64-lane wave.
        const bool native64 = sgp.subgroupSize == kTranslatorWave;
        const bool can_pin = has13 && vk13.subgroupSizeControl && min_sg <= kTranslatorWave &&
                             kTranslatorWave <= max_sg;
        if (!native64 && can_pin) wave64_pinned_stages_ = p13.requiredSubgroupSizeStages & kNeed;
        if ((wave64_pinned_stages_ & VK_SHADER_STAGE_COMPUTE_BIT) && p13.maxComputeWorkgroupSubgroups) {
            wave64_max_invocations_ = p13.maxComputeWorkgroupSubgroups * kTranslatorWave;
        }
        const bool all64 = native64 || (wave64_pinned_stages_ & kNeed) == kNeed;
        translated_subgroup_size_ = all64 ? kTranslatorWave : sgp.subgroupSize;
        CYP_LOGI(kTag, "Wave size: subgroupSize %u (min %u, max %u, required-size stages 0x%x, %u subgroups per "
                 "workgroup) -> translated shaders %s", sgp.subgroupSize, min_sg, max_sg,
                 has13 ? p13.requiredSubgroupSizeStages : 0u, has13 ? p13.maxComputeWorkgroupSubgroups : 0u,
                 native64 ? "run 64-lane waves natively"
                          : (all64 ? "pinned to 64 lanes (fragment + compute)" : "NOT at 64 lanes"));
        if (!all64) {
            CYP_LOGE(kTag, "Wave size: fragment / compute shaders run %u-lane waves here (pinned stages 0x%x, "
                     "subgroupSizeControl %u); SIMD-group operations of translated shaders assume 64 and will read "
                     "wrong lanes (artifacts)", sgp.subgroupSize, wave64_pinned_stages_,
                     has13 ? vk13.subgroupSizeControl : 0u);
        }
    }

    // Enable supported subset cleanly
    VkPhysicalDeviceFeatures2 enable_feat2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
    enable_feat2.features.textureCompressionBC = feat2.features.textureCompressionBC;
    enable_feat2.features.samplerAnisotropy = feat2.features.samplerAnisotropy;
    has_sampler_aniso_ = feat2.features.samplerAnisotropy == VK_TRUE;
    CYP_LOGI(kTag, "Sampler: anisotropy=%u (max %.0f) mirrorClampToEdge=%u", feat2.features.samplerAnisotropy,
             max_sampler_aniso_, vk12.samplerMirrorClampToEdge);
    enable_feat2.features.multiDrawIndirect = feat2.features.multiDrawIndirect;
    enable_feat2.features.independentBlend = feat2.features.independentBlend;
    enable_feat2.features.fillModeNonSolid = feat2.features.fillModeNonSolid;
    enable_feat2.features.shaderInt16 = feat2.features.shaderInt16;
    enable_feat2.features.shaderInt64 = feat2.features.shaderInt64;
    enable_feat2.features.shaderStorageImageWriteWithoutFormat = feat2.features.shaderStorageImageWriteWithoutFormat;
    enable_feat2.features.shaderStorageImageReadWithoutFormat = feat2.features.shaderStorageImageReadWithoutFormat;
    // Frame generation (LSFG, graphics/framegen): its shaders are SPIR-V 1.6 with the Vulkan memory model and write
    // storage images of the extended formats; the engine's capability check assumes that what the device offers
    // here is enabled. None of the three changes how other shaders are compiled.
    enable_feat2.features.shaderStorageImageExtendedFormats = feat2.features.shaderStorageImageExtendedFormats;
    CYP_LOGI(kTag, "Frame generation features: vulkanMemoryModel=%u (deviceScope=%u) storageImageExtendedFormats=%u",
             vk12.vulkanMemoryModel, vk12.vulkanMemoryModelDeviceScope,
             feat2.features.shaderStorageImageExtendedFormats);
    enable_feat2.features.imageCubeArray = feat2.features.imageCubeArray;
    enable_feat2.features.shaderImageGatherExtended = feat2.features.shaderImageGatherExtended;
    enable_feat2.features.fragmentStoresAndAtomics = feat2.features.fragmentStoresAndAtomics;
    enable_feat2.features.vertexPipelineStoresAndAtomics = feat2.features.vertexPipelineStoresAndAtomics;
    enable_feat2.features.depthBiasClamp = feat2.features.depthBiasClamp;  // MTL setDepthBias:slopeScale:clamp:
    enable_feat2.features.depthClamp = feat2.features.depthClamp;          // MTL setDepthClipMode:Clamp
    has_depth_bias_clamp_ = feat2.features.depthBiasClamp == VK_TRUE;
    has_depth_clamp_ = feat2.features.depthClamp == VK_TRUE;
    // Diagnostic (DEVICE_LOST hunt): out-of-range buffer reads, e.g. a shader indexing past the clamped range of a
    // constant buffer bound as a UBO, become defined (zero or in-bounds) instead of undefined.
    enable_feat2.features.robustBufferAccess = robust_buffer_on_ ? feat2.features.robustBufferAccess : VK_FALSE;
    CYP_LOGI(kTag, "robustBufferAccess=%u -> %s", feat2.features.robustBufferAccess,
             enable_feat2.features.robustBufferAccess ? "ON (diagnostic marker)" : "off");
    enable_feat2.features.dualSrcBlend = feat2.features.dualSrcBlend;  // MTLBlendFactorSource1*, [[color(0), index(1)]]
    has_dual_src_blend_ = feat2.features.dualSrcBlend == VK_TRUE;
    CYP_LOGI(kTag, "Blend: dualSrcBlend=%u", feat2.features.dualSrcBlend);
    CYP_LOGI(kTag, "Depth: depthBiasClamp=%u depthClamp=%u", feat2.features.depthBiasClamp, feat2.features.depthClamp);
    // [[clip_distance]] vertex outputs (12592 vertex shaders in the main cache) -> BuiltIn ClipDistance.
    enable_feat2.features.shaderClipDistance = feat2.features.shaderClipDistance;
    CYP_LOGI(kTag, "Clip: shaderClipDistance=%u maxClipDistances=%u; varyings: maxVertexOutputComponents=%u "
             "maxFragmentInputComponents=%u (translator uses Locations <= 30)", feat2.features.shaderClipDistance,
             props.limits.maxClipDistances, props.limits.maxVertexOutputComponents,
             props.limits.maxFragmentInputComponents);
    // Without it (Mali) the translator emulates clip distances: a vec4 varying at Location 31 and a fragment demote
    // (metal_shaders.hpp set_clip_distance_emulated). Location 31 needs 32 vec4 varyings in both stages.
    clip_distance_emulated_ = !feat2.features.shaderClipDistance &&
                              props.limits.maxVertexOutputComponents >= 128 &&
                              props.limits.maxFragmentInputComponents >= 128;
    if (clip_distance_emulated_) {
        CYP_LOGW(kTag, "shaderClipDistance unsupported: clip distances EMULATED (varying at Location 31 + fragment "
                 "demote; shader cache variant _q32)");
    } else if (!feat2.features.shaderClipDistance) {
        CYP_LOGE(kTag, "shaderClipDistance unsupported and too few varyings to emulate it: pipelines with "
                 "clip-distance vertex shaders will fail");
    }
    CYP_LOGI(kTag, "Features: BC=%u ETC2=%u ASTC=%u cubeArray=%u gatherExt=%u storageWriteNoFmt=%u storageReadNoFmt=%u "
             "fragStores=%u int64=%u int16=%u float16=%u",
             feat2.features.textureCompressionBC, feat2.features.textureCompressionETC2,
             feat2.features.textureCompressionASTC_LDR, feat2.features.imageCubeArray,
             feat2.features.shaderImageGatherExtended, feat2.features.shaderStorageImageWriteWithoutFormat,
             feat2.features.shaderStorageImageReadWithoutFormat, feat2.features.fragmentStoresAndAtomics,
             feat2.features.shaderInt64, feat2.features.shaderInt16, vk12.shaderFloat16);
    VkPhysicalDeviceVulkan12Features en12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
    en12.bufferDeviceAddress = vk12.bufferDeviceAddress;
    en12.scalarBlockLayout = vk12.scalarBlockLayout;
    en12.samplerMirrorClampToEdge = vk12.samplerMirrorClampToEdge;
    has_mirror_clamp_ = vk12.samplerMirrorClampToEdge == VK_TRUE;
    en12.descriptorIndexing = vk12.descriptorIndexing;
    en12.timelineSemaphore = vk12.timelineSemaphore;
    en12.shaderFloat16 = vk12.shaderFloat16;
    en12.shaderInt8 = vk12.shaderInt8;
    en12.storageBuffer8BitAccess = vk12.storageBuffer8BitAccess;
    en12.uniformAndStorageBuffer8BitAccess = vk12.uniformAndStorageBuffer8BitAccess;
    en12.descriptorBindingSampledImageUpdateAfterBind = vk12.descriptorBindingSampledImageUpdateAfterBind;
    en12.descriptorBindingStorageImageUpdateAfterBind = vk12.descriptorBindingStorageImageUpdateAfterBind;
    en12.descriptorBindingPartiallyBound = vk12.descriptorBindingPartiallyBound;
    en12.runtimeDescriptorArray = vk12.runtimeDescriptorArray;
    en12.shaderSampledImageArrayNonUniformIndexing = vk12.shaderSampledImageArrayNonUniformIndexing;
    en12.shaderStorageImageArrayNonUniformIndexing = vk12.shaderStorageImageArrayNonUniformIndexing;
    en12.vulkanMemoryModel = vk12.vulkanMemoryModel;  // LSFG shaders (see storageImageExtendedFormats above)
    en12.vulkanMemoryModelDeviceScope = vk12.vulkanMemoryModelDeviceScope;

    VkPhysicalDeviceVulkan13Features en13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
    en13.dynamicRendering = vk13.dynamicRendering;
    en13.synchronization2 = vk13.synchronization2;
    en13.subgroupSizeControl = wave64_pinned_stages_ ? VK_TRUE : VK_FALSE;  // wave size pin (see above)
    // Out-of-bounds image reads/writes (e.g. a shader writing a full-size grid into a 1x1 fallback
    // descriptor) become well defined instead of faulting the GPU.
    en13.robustImageAccess = robust_image_off_ ? VK_FALSE : vk13.robustImageAccess;
    // Fragment discard is translated to OpDemoteToHelperInvocation (air_lower_builtins.cpp, demote_fn).
    en13.shaderDemoteToHelperInvocation = vk13.shaderDemoteToHelperInvocation;
    // FAIL_ON_PIPELINE_COMPILE_REQUIRED: "is this pipeline in the cache?" without compiling it (vkd3d-proton's trick).
    en13.pipelineCreationCacheControl = vk13.pipelineCreationCacheControl;
    has_cache_control_ = vk13.pipelineCreationCacheControl == VK_TRUE;
    CYP_LOGI(kTag, "shaderDemoteToHelperInvocation=%u", vk13.shaderDemoteToHelperInvocation);
    if (!vk13.shaderDemoteToHelperInvocation) {
        CYP_LOGW(kTag, "shaderDemoteToHelperInvocation unsupported: fragment shaders with discard will fail to build");
    }
    CYP_LOGI(kTag, "robustImageAccess=%u -> %s", vk13.robustImageAccess,
             robust_image_off_ ? "OFF (launcher A/B experiment)" : vk13.robustImageAccess ? "on" : "unsupported");
    en12.pNext = &en13;
    VkPhysicalDeviceFaultFeaturesEXT en_fault{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FAULT_FEATURES_EXT};
    void** enable_tail = &en13.pNext;
    if (fault_ext && fault_feat.deviceFault) {
        en_fault.deviceFault = VK_TRUE;
        en_fault.deviceFaultVendorBinary = VK_FALSE;
        *enable_tail = &en_fault;
        enable_tail = &en_fault.pNext;
        dev_exts.push_back(VK_EXT_DEVICE_FAULT_EXTENSION_NAME);
        has_device_fault_ = true;
    }
    VkPhysicalDeviceExtendedDynamicState3FeaturesEXT en_eds3{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_3_FEATURES_EXT};
    if (eds3_ext && eds3_feat.extendedDynamicState3DepthClampEnable && feat2.features.depthClamp) {
        en_eds3.extendedDynamicState3DepthClampEnable = VK_TRUE;
        *enable_tail = &en_eds3;
        enable_tail = &en_eds3.pNext;
        dev_exts.push_back(VK_EXT_EXTENDED_DYNAMIC_STATE_3_EXTENSION_NAME);
        has_dyn_depth_clamp_ = true;
    }
    VkPhysicalDevicePrimitiveTopologyListRestartFeaturesEXT en_lr{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRIMITIVE_TOPOLOGY_LIST_RESTART_FEATURES_EXT};
    if (lr_ext && lr_feat.primitiveTopologyListRestart) {
        en_lr.primitiveTopologyListRestart = VK_TRUE;
        *enable_tail = &en_lr;
        enable_tail = &en_lr.pNext;
        dev_exts.push_back(VK_EXT_PRIMITIVE_TOPOLOGY_LIST_RESTART_EXTENSION_NAME);
        has_list_restart_ = true;
    }
    CYP_LOGI(kTag, "Primitive restart on lists (VK_EXT_primitive_topology_list_restart): %s",
             has_list_restart_ ? "available" : "unavailable (restart indices in triangle lists are fetched as vertices)");
    VkPhysicalDevicePipelineExecutablePropertiesFeaturesKHR en_exec{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_EXECUTABLE_PROPERTIES_FEATURES_KHR};
    if (exec_ext && exec_feat.pipelineExecutableInfo) {
        en_exec.pipelineExecutableInfo = VK_TRUE;
        *enable_tail = &en_exec;
        enable_tail = &en_exec.pNext;
        dev_exts.push_back(VK_KHR_PIPELINE_EXECUTABLE_PROPERTIES_EXTENSION_NAME);
        has_exec_props_ = true;
    }
    VkPhysicalDeviceGraphicsPipelineLibraryFeaturesEXT en_gpl{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_GRAPHICS_PIPELINE_LIBRARY_FEATURES_EXT};
    if (gpl_ext && gpl_feat.graphicsPipelineLibrary) {
        en_gpl.graphicsPipelineLibrary = VK_TRUE;
        *enable_tail = &en_gpl;
        enable_tail = &en_gpl.pNext;
        dev_exts.push_back(VK_KHR_PIPELINE_LIBRARY_EXTENSION_NAME);
        dev_exts.push_back(VK_EXT_GRAPHICS_PIPELINE_LIBRARY_EXTENSION_NAME);
        has_gpl_ = true;
        VkPhysicalDeviceGraphicsPipelineLibraryPropertiesEXT gpl_props{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_GRAPHICS_PIPELINE_LIBRARY_PROPERTIES_EXT};
        VkPhysicalDeviceProperties2 gp2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
        gp2.pNext = &gpl_props;
        vkGetPhysicalDeviceProperties2(physical_device_, &gp2);
        gpl_fast_linking_ = gpl_props.graphicsPipelineLibraryFastLinking == VK_TRUE;
        CYP_LOGI(kTag, "Pipeline libraries: VK_EXT_graphics_pipeline_library enabled (fastLinking=%u, "
                 "independentInterpolationDecoration=%u) | pipelineCreationCacheControl=%u",
                 gpl_props.graphicsPipelineLibraryFastLinking,
                 gpl_props.graphicsPipelineLibraryIndependentInterpolationDecoration,
                 has_cache_control_ ? 1u : 0u);
    } else {
        CYP_LOGI(kTag, "Pipeline libraries: not offered (extension=%u feature=%u) | pipelineCreationCacheControl=%u",
                 gpl_ext ? 1u : 0u, gpl_ext ? gpl_feat.graphicsPipelineLibrary : 0u, has_cache_control_ ? 1u : 0u);
    }
    CYP_LOGI(kTag, "VK_EXT_device_fault: available=%u deviceFault=%u | dynDepthClamp=%u | pipelineExecutableInfo=%u | "
             "bufferMarker=%u (per-draw breadcrumbs)",
             fault_ext ? 1u : 0u, fault_ext ? fault_feat.deviceFault : 0u, has_dyn_depth_clamp_ ? 1u : 0u,
             has_exec_props_ ? 1u : 0u, has_buffer_marker_ ? 1u : 0u);
    // Constant buffers through push-descriptor UBOs (metal_shaders.hpp kUboSet; default since 0.1.279), on Qualcomm's
    // proprietary driver only. Needs VK_KHR_push_descriptor, std430 / scalar uniform blocks (uint arrays of stride 4),
    // 64 KiB per binding and an offset alignment the runtime's 256-byte rounding satisfies.
    if (ubo_cbuffers_requested_) {
        const bool pd_ext = avail_set.count(VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME) != 0;
        const bool layout_ok = vk12.uniformBufferStandardLayout == VK_TRUE || vk12.scalarBlockLayout == VK_TRUE;
        const bool range_ok = props.limits.maxUniformBufferRange >= 65536u &&
                              props.limits.minUniformBufferOffsetAlignment <= 256u;
        if ((driver_is_qualcomm_ || ubo_cbuffers_any_driver_) && pd_ext && layout_ok && range_ok) {
            dev_exts.push_back(VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME);
            en12.uniformBufferStandardLayout = vk12.uniformBufferStandardLayout;
            ubo_cbuffers_ = true;
        }
        CYP_LOGI(kTag, "Constant buffers as UBOs: Qualcomm driver=%u any driver (cyport_turnip_ubo)=%u push_descriptor=%u "
                 "uniformBufferStandardLayout=%u scalarBlockLayout=%u maxUniformBufferRange=%u "
                 "minUniformBufferOffsetAlignment=%llu -> %s",
                 driver_is_qualcomm_ ? 1u : 0u, ubo_cbuffers_any_driver_ ? 1u : 0u, pd_ext ? 1u : 0u,
                 vk12.uniformBufferStandardLayout,
                 vk12.scalarBlockLayout, props.limits.maxUniformBufferRange,
                 static_cast<unsigned long long>(props.limits.minUniformBufferOffsetAlignment),
                 ubo_cbuffers_ ? "ON" : "off (needs all of them)");
    }
    VkPhysicalDeviceShaderModuleIdentifierFeaturesEXT en_smi{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_MODULE_IDENTIFIER_FEATURES_EXT};
    if (smi_ext && smi_feat.shaderModuleIdentifier && has_cache_control_ && module_ids_requested_) {
        en_smi.shaderModuleIdentifier = VK_TRUE;
        *enable_tail = &en_smi;
        enable_tail = &en_smi.pNext;
        dev_exts.push_back(VK_EXT_SHADER_MODULE_IDENTIFIER_EXTENSION_NAME);
        has_module_ids_ = true;
    }
    CYP_LOGI(kTag, "Shader module identifiers: extension=%u feature=%u requested=%u -> %s", smi_ext ? 1u : 0u,
             smi_ext ? smi_feat.shaderModuleIdentifier : 0u, module_ids_requested_ ? 1u : 0u,
             has_module_ids_ ? "ON (cache hits need no SPIR-V)" : "off");
    VkPhysicalDeviceImageCompressionControlFeaturesEXT en_icc{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_COMPRESSION_CONTROL_FEATURES_EXT};
    if (icc_ext && icc_feat.imageCompressionControl) {
        en_icc.imageCompressionControl = VK_TRUE;
        *enable_tail = &en_icc;
        enable_tail = &en_icc.pNext;
        dev_exts.push_back(VK_EXT_IMAGE_COMPRESSION_CONTROL_EXTENSION_NAME);
        has_img_compression_query_ = true;
    }
    CYP_LOGI(kTag, "Image compression query (VK_EXT_image_compression_control): %s",
             has_img_compression_query_ ? "on (log lines \"Image compression\")" : "unavailable");
    VkPhysicalDeviceAccelerationStructureFeaturesKHR en_as{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR};
    VkPhysicalDeviceRayQueryFeaturesKHR en_rq{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR};
    const bool rt_usable = rt_ext && as_feat.accelerationStructure && rq_feat.rayQuery && vk12.bufferDeviceAddress &&
                           feat2.features.shaderInt64;
    // Every driver that offers ray queries gets them, Turnip included (0.1.199, user's decision; the game's own
    // setting decides whether it traces). Known risk: Turnip v27.0.0-20261123-A8xx hangs for ~10 s in every structure
    // build above 8192 leaves (tools/qgl_probe/turnip_rt_checks.py, docs/workarounds.md item 23). Up to 0.1.230 a
    // driver self-test in its own process could keep such a build out; it was unused since 0.1.199 and is gone.
    // ARM Mali (0.1.298, ported from Machlator): off unless the marker cyport_mali_rt asks for it. Unverified on Mali:
    // 0.1.283 on Mali-G720 / G615 created ~100 ray tracing pipelines whose functionHandleWithFunction handles were
    // id 0, and both Mali runs lost the device (translation faults) with ray query enabled. Without the extensions the
    // game sees no ray tracing support and keeps its rasterised paths. Other vendors: unchanged.
    const bool mali_rt_blocked = props.vendorID == 0x13B5 && !mali_ray_query_;
    if (rt_usable && ray_query_requested_ && mali_rt_blocked) {
        CYP_LOGW(kTag, "Ray query: ARM Mali -> NOT enabled (ray tracing on Mali is unverified; marker file "
                       "cyport_mali_rt turns it on)");
    }
    if (rt_usable && ray_query_requested_ && !mali_rt_blocked) {
        en_as.accelerationStructure = VK_TRUE;
        en_rq.rayQuery = VK_TRUE;
        en_as.pNext = &en_rq;
        *enable_tail = &en_as;
        enable_tail = &en_rq.pNext;
        dev_exts.push_back(VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME);
        dev_exts.push_back(VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME);
        dev_exts.push_back(VK_KHR_RAY_QUERY_EXTENSION_NAME);
        has_ray_query_ = true;
    }
    // Logged on every run, requested or not: this line is how a device's ray tracing support is read from a log.
    CYP_LOGI(kTag, "Ray query: extensions=%u (ray_tracing_pipeline=%u position_fetch=%u) accelerationStructure=%u "
             "rayQuery=%u | requested=%u enabled=%u",
             rt_ext ? 1u : 0u, avail_set.count(VK_KHR_RAY_TRACING_PIPELINE_EXTENSION_NAME) ? 1u : 0u,
             avail_set.count("VK_KHR_ray_tracing_position_fetch") ? 1u : 0u,
             rt_ext ? as_feat.accelerationStructure : 0u, rt_ext ? rq_feat.rayQuery : 0u,
             ray_query_requested_ ? 1u : 0u, has_ray_query_ ? 1u : 0u);
    // 16-bit storage: LSFG's native fp16 SPIR-V (cyport_lsfg_fp16, P39) may declare it; enabling is harmless.
    VkPhysicalDeviceVulkan11Features en11{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES};
    en11.storageBuffer16BitAccess = vk11.storageBuffer16BitAccess;
    en11.uniformAndStorageBuffer16BitAccess = vk11.uniformAndStorageBuffer16BitAccess;
    en11.storagePushConstant16 = vk11.storagePushConstant16;
    en11.pNext = &en12;
    enable_feat2.pNext = &en11;

    float q_prio = 1.0f;
    VkDeviceQueueCreateInfo qci{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    qci.queueFamilyIndex = graphics_qf_;
    qci.queueCount = 1;
    qci.pQueuePriorities = &q_prio;

    VkDeviceCreateInfo dci{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    dci.pNext = &enable_feat2;
    dci.queueCreateInfoCount = 1;
    dci.pQueueCreateInfos = &qci;
    dci.enabledExtensionCount = static_cast<uint32_t>(dev_exts.size());
    dci.ppEnabledExtensionNames = dev_exts.empty() ? nullptr : dev_exts.data();

    if (vkCreateDevice(physical_device_, &dci, nullptr, &device_) != VK_SUCCESS) {
        CYP_LOGE(kTag, "vkCreateDevice failed");
        return false;
    }
    // First thing after the device exists, before vkGetDeviceQueue and before any other thread can record: the
    // device-level entry points switch from the loader's trampolines to this device's table (R11; vk_dispatch.hpp).
    // One device per process (the game's), so the global pointers may belong to it.
    load_vulkan_device_functions(device_);
    vkGetDeviceQueue(device_, graphics_qf_, 0, &graphics_queue_);
    if (has_display_timing_) {
        get_refresh_cycle_ = reinterpret_cast<PFN_vkGetRefreshCycleDurationGOOGLE>(
            vkGetDeviceProcAddr(device_, "vkGetRefreshCycleDurationGOOGLE"));
        get_past_timing_ = reinterpret_cast<PFN_vkGetPastPresentationTimingGOOGLE>(
            vkGetDeviceProcAddr(device_, "vkGetPastPresentationTimingGOOGLE"));
        if (!get_refresh_cycle_ || !get_past_timing_) {
            CYP_LOGW(kTag, "VK_GOOGLE_display_timing enabled, but vkGetDeviceProcAddr gave %s / %s: display timing off",
                     get_refresh_cycle_ ? "vkGetRefreshCycleDurationGOOGLE" : "null",
                     get_past_timing_ ? "vkGetPastPresentationTimingGOOGLE" : "null");
            has_display_timing_ = false;
        }
    }
    if (ubo_cbuffers_) {
        push_descriptor_set_ = reinterpret_cast<PFN_vkCmdPushDescriptorSetKHR>(
            vkGetDeviceProcAddr(device_, "vkCmdPushDescriptorSetKHR"));
        if (!push_descriptor_set_) {
            CYP_LOGW(kTag, "Constant buffers as UBOs: vkCmdPushDescriptorSetKHR = NULL, experiment off");
            ubo_cbuffers_ = false;
        }
    }
    if (has_module_ids_) {
        get_module_identifier_ = reinterpret_cast<PFN_vkGetShaderModuleIdentifierEXT>(
            vkGetDeviceProcAddr(device_, "vkGetShaderModuleIdentifierEXT"));
        if (!get_module_identifier_) {
            CYP_LOGW(kTag, "Shader module identifiers: vkGetShaderModuleIdentifierEXT = NULL, not used");
            has_module_ids_ = false;
        }
    }
    if (has_img_compression_query_) {
        get_image_layout2_ = reinterpret_cast<PFN_vkGetImageSubresourceLayout2EXT>(
            vkGetDeviceProcAddr(device_, "vkGetImageSubresourceLayout2EXT"));
        has_img_compression_query_ = get_image_layout2_ != nullptr;
    }
    if (has_buffer_marker_) {
        write_buffer_marker_ = reinterpret_cast<PFN_vkCmdWriteBufferMarkerAMD>(
            vkGetDeviceProcAddr(device_, "vkCmdWriteBufferMarkerAMD"));
        if (!write_buffer_marker_) {
            CYP_LOGW(kTag, "VK_AMD_buffer_marker enabled, but vkGetDeviceProcAddr(vkCmdWriteBufferMarkerAMD) = NULL: "
                           "no per-draw GPU breadcrumbs");
            has_buffer_marker_ = false;
        }
    }
    if (has_ray_query_) {
        if (!load_vulkan_ray_tracing_functions(device_)) {
            CYP_LOGE(kTag, "Ray query: the driver lacks entry points of VK_KHR_acceleration_structure; ray tracing off");
            has_ray_query_ = false;
        } else {
            VkPhysicalDeviceAccelerationStructurePropertiesKHR as_props{
                VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_PROPERTIES_KHR};
            VkPhysicalDeviceProperties2 props2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
            props2.pNext = &as_props;
            vkGetPhysicalDeviceProperties2(physical_device_, &props2);
            accel_scratch_align_ = std::max(as_props.minAccelerationStructureScratchOffsetAlignment, 1u);
            CYP_LOGI(kTag, "Ray query: maxPrimitiveCount=%llu maxInstanceCount=%llu scratch alignment=%u",
                     static_cast<unsigned long long>(as_props.maxPrimitiveCount),
                     static_cast<unsigned long long>(as_props.maxInstanceCount), accel_scratch_align_);
        }
    }

    VkCommandPoolCreateInfo cpci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    cpci.queueFamilyIndex = graphics_qf_;
    cpci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    vkCreateCommandPool(device_, &cpci, nullptr, &command_pool_);

    VkPipelineCacheCreateInfo pcci{VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
    vkCreatePipelineCache(device_, &pcci, nullptr, &pipeline_cache_);

    if (suballoc_requested_) {
        allocator_ = std::make_unique<GpuAllocator>(*this);
        allocator_->start();
    } else {
        CYP_LOGI(kTag, "GPU allocator (M1): off - every buffer and image gets an allocation of its own (launcher A/B "
                 "switch \"Old memory allocation\")");
    }

    if (surface_ != VK_NULL_HANDLE) {
        if (!create_swapchain(window, width, height)) {
            return false;
        }
    }
    return true;
}

void VkContext::shutdown() {
    if (device_ != VK_NULL_HANDLE) {
        {
            std::lock_guard lock(queue_mtx_);
            vkDeviceWaitIdle(device_);
        }
        destroy_swapchain();
        if (allocator_) {
            // Its blocks go with the device; resources still bound to them are not destroyed after this (device_ is
            // null for destroy_buffer / destroy_image).
            allocator_->shutdown();
            allocator_.reset();
        }
        if (pipeline_cache_ != VK_NULL_HANDLE) {
            vkDestroyPipelineCache(device_, pipeline_cache_, nullptr);
            pipeline_cache_ = VK_NULL_HANDLE;
        }
        if (command_pool_ != VK_NULL_HANDLE) {
            vkDestroyCommandPool(device_, command_pool_, nullptr);
            command_pool_ = VK_NULL_HANDLE;
        }
        vkDestroyDevice(device_, nullptr);
        device_ = VK_NULL_HANDLE;
    }
    if (surface_ != VK_NULL_HANDLE && instance_ != VK_NULL_HANDLE) {
        vkDestroySurfaceKHR(instance_, surface_, nullptr);
        surface_ = VK_NULL_HANDLE;
    }
    if (instance_ != VK_NULL_HANDLE) {
        if (val_messenger_ != VK_NULL_HANDLE) {
            if (auto destroy = reinterpret_cast<PFN_vkDestroyDebugUtilsMessengerEXT>(
                    vkGetInstanceProcAddr(instance_, "vkDestroyDebugUtilsMessengerEXT"))) {
                destroy(instance_, val_messenger_, nullptr);
            }
            val_messenger_ = VK_NULL_HANDLE;
        }
        vkDestroyInstance(instance_, nullptr);
        instance_ = VK_NULL_HANDLE;
    }
}

int64_t VkContext::steady_ns() {
    timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<int64_t>(ts.tv_sec) * 1'000'000'000LL + ts.tv_nsec;
}

VkCommandBuffer VkContext::begin_one_time_commands() {
    VkCommandBufferAllocateInfo cbai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    cbai.commandPool = command_pool_;
    cbai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cbai.commandBufferCount = 1;
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    vkAllocateCommandBuffers(device_, &cbai, &cmd);
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(cmd, &bi);
    return cmd;
}

void VkContext::end_one_time_commands(VkCommandBuffer cmd) {
    vkEndCommandBuffer(cmd);
    VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cmd;
    {
        std::lock_guard lock(queue_mtx_);
        vkQueueSubmit(graphics_queue_, 1, &si, VK_NULL_HANDLE);
        vkQueueWaitIdle(graphics_queue_);
    }
    vkFreeCommandBuffers(device_, command_pool_, 1, &cmd);
}
}  // namespace cyport::gfx::vk
