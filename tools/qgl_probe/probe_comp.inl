    if (mode == "comp" && argc >= 3) {
        // One pipeline per file; a failure moves on to the next file.
        int failed = 0;
        for (int i = 2; i < argc; ++i) {
            say("BEGIN %s", argv[i]);
            VkComputePipelineCreateInfo cpci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
            cpci.flags = capture;
            cpci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
            cpci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
            cpci.stage.module = module_of_words(read_spv(argv[i]));
            cpci.stage.pName = "main";
            cpci.layout = layout;
            VkPipeline p = VK_NULL_HANDLE;
            const VkResult r = vkCreateComputePipelines(dev, VK_NULL_HANDLE, 1, &cpci, nullptr, &p);
            if (r != VK_SUCCESS) {
                say("FAILED %s VkResult %d", argv[i], r);
                ++failed;
            } else {
                say("OK %s", argv[i]);
                print_stats(dev, p, base_name(argv[i]), ir_dir);
                vkDestroyPipeline(dev, p, nullptr);
            }
            vkDestroyShaderModule(dev, cpci.stage.module, nullptr);
        }
        return failed ? 2 : 0;
    }
