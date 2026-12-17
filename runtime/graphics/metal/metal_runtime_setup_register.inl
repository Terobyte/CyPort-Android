// metal_runtime.cpp, part: register_metal_framework.
// Class and selector registration and the start-up of the Metal runtime.
// Included by metal_runtime.cpp inside namespace cyport::gfx::metal, at this point of the file: one translation unit,
// so everything above in metal_runtime.cpp and its earlier parts is visible here (docs/runtime-audit.md,
// phase 5: split without changing the compiled code).

void register_metal_framework(loader::SymbolResolver& resolver, vk::VkContext* vk_ctx) {
    g_vk = vk_ctx;
    // Before any render pass exists: with barriers between chunks every render pass carries a self-dependency.
    init_indexed_draw_split(g_debug_opts);
    if (g_vk && g_debug_opts.perf_diagnostics) install_vk_call_accounting();
    if (g_vk) install_rp_narrow_thunks();  // cyport_rp_narrow_deps only
    log_format_capabilities();
    storage_write_selftest();
    key_pipeline_cache_by_driver();
    if (g_vk && !g_debug_opts.pipeline_cache_path.empty()) {
        g_pipeline_cache_loaded.store(g_vk->load_pipeline_cache(g_debug_opts.pipeline_cache_path));
        if (g_perf_diag && g_vk->supports_executable_stats()) load_hot_pipelines();
    }
    objc::ObjcClass* nsobj = objc::lookup_class("NSObject");

    #include "metal_runtime_setup_register_device.inl"
    #include "metal_runtime_setup_register_resources.inl"
    #include "metal_runtime_setup_register_pipeline_commands.inl"
    #include "metal_runtime_setup_register_blit.inl"
    #include "metal_runtime_setup_register_encoders_surface.inl"
}
