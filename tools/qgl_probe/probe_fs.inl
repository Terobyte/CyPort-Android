    if (mode == "fs" && argc >= 3) {
        // Fragment shaders alone, each with a generated pass-through vertex shader (make_passthrough_vs).
        uint32_t depth = VK_FORMAT_D32_SFLOAT_S8_UINT;
        std::vector<const char*> files;
        for (int i = 2; i < argc; ++i) {
            if (std::strncmp(argv[i], "depth=", 6) == 0) {
                depth = static_cast<uint32_t>(std::atoi(argv[i] + 6));
            } else {
                files.push_back(argv[i]);
            }
        }
        int failed = 0;
        for (const char* file : files) {
            say("BEGIN %s", file);
            const std::vector<uint32_t> fs_words = read_spv(file);
            const std::vector<IoVar> ins = io_vars(fs_words, 1), outs = io_vars(fs_words, 3);
            bool bad_loc = false;
            for (const IoVar& v : ins) bad_loc |= v.location + 1 >= 32;
            if (bad_loc) {
                say("FAILED %s: an input location over 30 (no attribute for it)", file);
                ++failed;
                continue;
            }
            // Color attachments 0..max output location; Index 1 = the second source of attachment 0.
            int max_loc = -1;
            bool dual = false;
            std::map<uint32_t, bool> uint_at;
            for (const IoVar& v : outs) {
                max_loc = std::max(max_loc, static_cast<int>(v.location));
                dual |= v.index == 1;
                if (v.index == 0) uint_at[v.location] = v.is_uint;
            }
            std::vector<VkAttachmentDescription> atts;
            std::vector<VkAttachmentReference> refs;
            for (int c = 0; c <= max_loc; ++c) {
                VkAttachmentDescription a{};
                a.format = uint_at[c] ? VK_FORMAT_R32G32B32A32_UINT : VK_FORMAT_R16G16B16A16_SFLOAT;
                a.samples = VK_SAMPLE_COUNT_1_BIT;
                a.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
                a.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
                a.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
                a.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
                a.initialLayout = a.finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
                refs.push_back({static_cast<uint32_t>(atts.size()), VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL});
                atts.push_back(a);
            }
            VkAttachmentReference dref{static_cast<uint32_t>(atts.size()),
                                       VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
            if (depth != 0) {
                VkAttachmentDescription a{};
                a.format = static_cast<VkFormat>(depth);
                a.samples = VK_SAMPLE_COUNT_1_BIT;
                a.loadOp = a.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
                a.storeOp = a.stencilStoreOp = VK_ATTACHMENT_STORE_OP_STORE;
                a.initialLayout = a.finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
                atts.push_back(a);
            }
            VkSubpassDescription sub{};
            sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
            sub.colorAttachmentCount = static_cast<uint32_t>(refs.size());
            sub.pColorAttachments = refs.data();
            sub.pDepthStencilAttachment = depth != 0 ? &dref : nullptr;
            VkRenderPassCreateInfo rpci{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
            rpci.attachmentCount = static_cast<uint32_t>(atts.size());
            rpci.pAttachments = atts.data();
            rpci.subpassCount = 1;
            rpci.pSubpasses = &sub;
            VkRenderPass rp = VK_NULL_HANDLE;
            CHECK(vkCreateRenderPass(dev, &rpci, nullptr, &rp));

            // Attribute 0 = position, attribute L + 1 = the value of FS input L.
            std::vector<VkVertexInputAttributeDescription> attrs;
            attrs.push_back({0, 0, VK_FORMAT_R32G32B32A32_SFLOAT, 0});
            for (const IoVar& v : ins) {
                attrs.push_back({v.location + 1, 0,
                                 v.is_uint ? VK_FORMAT_R32G32B32A32_UINT : VK_FORMAT_R32G32B32A32_SFLOAT,
                                 static_cast<uint32_t>(attrs.size()) * 16});
            }
            VkVertexInputBindingDescription bind{0, static_cast<uint32_t>(attrs.size()) * 16,
                                                 VK_VERTEX_INPUT_RATE_VERTEX};
            VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
            vi.vertexBindingDescriptionCount = 1;
            vi.pVertexBindingDescriptions = &bind;
            vi.vertexAttributeDescriptionCount = static_cast<uint32_t>(attrs.size());
            vi.pVertexAttributeDescriptions = attrs.data();

            VkPipelineShaderStageCreateInfo stages[2]{};
            stages[0] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
            stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
            stages[0].module = module_of_words(make_passthrough_vs(ins));
            stages[0].pName = "main";
            stages[1] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
            stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
            stages[1].module = module_of_words(fs_words);
            stages[1].pName = "main";
            VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
            ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
            VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
            vp.viewportCount = 1;
            vp.scissorCount = 1;
            VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
            rs.polygonMode = VK_POLYGON_MODE_FILL;
            rs.cullMode = VK_CULL_MODE_NONE;
            rs.lineWidth = 1.0f;
            VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
            ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
            VkPipelineDepthStencilStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
            ds.depthTestEnable = depth != 0;
            ds.depthWriteEnable = depth != 0;
            ds.depthCompareOp = VK_COMPARE_OP_GREATER_OR_EQUAL;
            std::vector<VkPipelineColorBlendAttachmentState> cba(refs.size());
            for (auto& c : cba) c.colorWriteMask = 0xF;
            if (dual && !cba.empty()) {
                cba[0].blendEnable = VK_TRUE;
                cba[0].srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
                cba[0].dstColorBlendFactor = VK_BLEND_FACTOR_SRC1_COLOR;
                cba[0].colorBlendOp = VK_BLEND_OP_ADD;
                cba[0].srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
                cba[0].dstAlphaBlendFactor = VK_BLEND_FACTOR_SRC1_ALPHA;
                cba[0].alphaBlendOp = VK_BLEND_OP_ADD;
            }
            VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
            cb.attachmentCount = static_cast<uint32_t>(cba.size());
            cb.pAttachments = cba.data();
            const VkDynamicState dyn[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
            VkPipelineDynamicStateCreateInfo dy{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
            dy.dynamicStateCount = 2;
            dy.pDynamicStates = dyn;
            VkGraphicsPipelineCreateInfo gp{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
            gp.flags = capture;
            gp.stageCount = 2;
            gp.pStages = stages;
            gp.pVertexInputState = &vi;
            gp.pInputAssemblyState = &ia;
            gp.pViewportState = &vp;
            gp.pRasterizationState = &rs;
            gp.pMultisampleState = &ms;
            gp.pDepthStencilState = &ds;
            gp.pColorBlendState = &cb;
            gp.pDynamicState = &dy;
            gp.layout = layout;
            gp.renderPass = rp;
            VkPipeline p = VK_NULL_HANDLE;
            const VkResult r = vkCreateGraphicsPipelines(dev, VK_NULL_HANDLE, 1, &gp, nullptr, &p);
            if (r != VK_SUCCESS) {
                say("FAILED %s VkResult %d", file, r);
                ++failed;
            } else {
                say("OK %s (%zu inputs, %d colors%s)", file, ins.size(), max_loc + 1, dual ? ", dual source" : "");
                print_stats(dev, p, base_name(file), ir_dir);
                vkDestroyPipeline(dev, p, nullptr);
            }
            vkDestroyShaderModule(dev, stages[0].module, nullptr);
            vkDestroyShaderModule(dev, stages[1].module, nullptr);
            vkDestroyRenderPass(dev, rp, nullptr);
        }
        return failed ? 2 : 0;
    }
