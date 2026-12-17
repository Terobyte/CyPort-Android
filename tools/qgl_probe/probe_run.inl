    if ((mode == "selftest" || mode == "sgtest" || mode == "wftest" || mode == "wgcount" || mode == "cbuf") &&
        argc >= 3) {
        // Runs selftest.comp three times in one command buffer with different push constants and compares what the
        // GPU saw and computed with the same values computed here.
        uint32_t qfi = 0;
        VkCommandPoolCreateInfo cpi{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        cpi.queueFamilyIndex = qfi;
        VkCommandPool pool = VK_NULL_HANDLE;
        CHECK(vkCreateCommandPool(dev, &cpi, nullptr, &pool));
        VkPhysicalDeviceMemoryProperties mp{};
        vkGetPhysicalDeviceMemoryProperties(pd, &mp);
        struct Buf {
            VkBuffer buf = VK_NULL_HANDLE;
            VkDeviceMemory mem = VK_NULL_HANDLE;
            void* map = nullptr;
            uint64_t bda = 0;
        };
        auto make = [&](VkDeviceSize size) {
            Buf r;
            VkBufferCreateInfo bci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
            bci.size = size;
            bci.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT |
                        VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
            CHECK(vkCreateBuffer(dev, &bci, nullptr, &r.buf));
            VkMemoryRequirements req{};
            vkGetBufferMemoryRequirements(dev, r.buf, &req);
            uint32_t type = UINT32_MAX;
            const VkMemoryPropertyFlags want =
                VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
            for (uint32_t i = 0; i < mp.memoryTypeCount; ++i) {
                if ((req.memoryTypeBits & (1u << i)) && (mp.memoryTypes[i].propertyFlags & want) == want) {
                    type = i;
                    break;
                }
            }
            VkMemoryAllocateFlagsInfo fi{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO};
            fi.flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT;
            VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
            mai.pNext = &fi;
            mai.allocationSize = req.size;
            mai.memoryTypeIndex = type;
            CHECK(vkAllocateMemory(dev, &mai, nullptr, &r.mem));
            CHECK(vkBindBufferMemory(dev, r.buf, r.mem, 0));
            CHECK(vkMapMemory(dev, r.mem, 0, VK_WHOLE_SIZE, 0, &r.map));
            std::memset(r.map, 0, size);
            VkBufferDeviceAddressInfo ai{VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO};
            ai.buffer = r.buf;
            r.bda = vkGetBufferDeviceAddress(dev, &ai);
            return r;
        };
        Buf out = make(mode == "wgcount" ? (8u << 20) : 8192), table = make(64), data = make(4096), sink = make(64),
            nullb = make(1 << 20);
        auto* tbl = static_cast<uint64_t*>(table.map);
        auto* dat = static_cast<uint32_t*>(data.map);
        for (uint32_t i = 0; i < 1024; ++i) dat[i] = 0xD0000000u + i;
        tbl[0] = 0x1111111111111111ull;
        tbl[1] = data.bda;
        static_cast<uint32_t*>(nullb.map)[5] = 0xAB5EC0DEu;  // what a redirected load at offset 20 must read
        say("addresses: out %#llx table %#llx data %#llx sink %#llx null %#llx",
            (unsigned long long)out.bda, (unsigned long long)table.bda, (unsigned long long)data.bda,
            (unsigned long long)sink.bda, (unsigned long long)nullb.bda);

        VkDescriptorSetLayoutBinding sb{0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
        VkDescriptorSetLayoutCreateInfo sl{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        sl.bindingCount = 1;
        sl.pBindings = &sb;
        VkDescriptorSetLayout tsl = VK_NULL_HANDLE;
        CHECK(vkCreateDescriptorSetLayout(dev, &sl, nullptr, &tsl));
        VkPipelineLayoutCreateInfo tpl{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        tpl.setLayoutCount = 1;
        tpl.pSetLayouts = &tsl;
        tpl.pushConstantRangeCount = 1;
        tpl.pPushConstantRanges = &pcr;  // 168 bytes, VK_SHADER_STAGE_ALL, as in the runtime
        VkPipelineLayout tlayout = VK_NULL_HANDLE;
        CHECK(vkCreatePipelineLayout(dev, &tpl, nullptr, &tlayout));
        VkDescriptorPoolSize ps{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1};
        VkDescriptorPoolCreateInfo dpi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        dpi.maxSets = 1;
        dpi.poolSizeCount = 1;
        dpi.pPoolSizes = &ps;
        VkDescriptorPool dpool = VK_NULL_HANDLE;
        CHECK(vkCreateDescriptorPool(dev, &dpi, nullptr, &dpool));
        VkDescriptorSetAllocateInfo dai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        dai.descriptorPool = dpool;
        dai.descriptorSetCount = 1;
        dai.pSetLayouts = &tsl;
        VkDescriptorSet dset = VK_NULL_HANDLE;
        CHECK(vkAllocateDescriptorSets(dev, &dai, &dset));
        VkDescriptorBufferInfo dbi{out.buf, 0, VK_WHOLE_SIZE};
        VkWriteDescriptorSet wr{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        wr.dstSet = dset;
        wr.descriptorCount = 1;
        wr.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        wr.pBufferInfo = &dbi;
        vkUpdateDescriptorSets(dev, 1, &wr, 0, nullptr);

        if (mode == "wgcount") {
            // wg_extra.comp over local sizes x group counts, direct and indirect: exactly x*y*z workgroups, each
            // once, none outside NumWorkgroups (docs/runtime-audit.md S15).
            struct Local {
                uint32_t x, y, z;
            };
            // The Qualcomm driver ran an extra row for 8x4x1 (2026-12-01): the small 2D/3D shapes below find where
            // that starts and ends (fewer than 64 invocations = less than one wave). The last row: the other
            // threadgroup sizes the game's hot dispatches use (GPU top lists of the 0.1.23x logs).
            const Local locals[] = {{8, 8, 1}, {64, 1, 1}, {16, 16, 1}, {4, 4, 4}, {32, 1, 1}, {8, 4, 1},
                                    {1, 1, 1}, {4, 8, 1}, {16, 2, 1}, {2, 16, 1}, {4, 4, 1}, {8, 2, 1},
                                    {2, 8, 1}, {4, 4, 2}, {4, 2, 4}, {2, 2, 2}, {8, 1, 1}, {16, 1, 1},
                                    {1, 32, 1}, {4, 2, 1}, {16, 4, 1}, {8, 8, 2}, {32, 2, 1}, {8, 16, 1},
                                    {256, 1, 1}, {8, 8, 8}, {512, 1, 1}, {6, 1, 1}, {16, 16, 4}, {32, 32, 1},
                                    {2, 2, 32}, {8, 4, 2}, {8, 4, 4}};
            const bool print_all = argc >= 4 && std::strcmp(argv[3], "all") == 0;
            const uint32_t xs[] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 15, 16, 17, 31, 33, 45, 63, 65,
                                   90, 99, 127, 197, 255, 511, 1023};
            const uint32_t ys[] = {1, 2, 3, 5, 7, 8, 9, 15, 17, 33, 45, 65, 90, 135};
            const uint32_t zs[] = {1, 2, 3};
            const VkShaderModule sm = module_of(argv[2]);
            VkCommandPool wpool = VK_NULL_HANDLE;
            CHECK(vkCreateCommandPool(dev, &cpi, nullptr, &wpool));
            // One command buffer, reset with the pool before each dispatch: a pool reset does not free buffers, and
            // Turnip ran out (VK_ERROR_MEMORY_MAP_FAILED) after ~30 000 allocated ones.
            VkCommandBufferAllocateInfo wai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
            wai.commandPool = wpool;
            wai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
            wai.commandBufferCount = 1;
            VkCommandBuffer wcmd = VK_NULL_HANDLE;
            CHECK(vkAllocateCommandBuffers(dev, &wai, &wcmd));
            VkQueue q = VK_NULL_HANDLE;
            vkGetDeviceQueue(dev, qfi, 0, &q);
            Buf ind = make(64);
            auto* o = static_cast<uint32_t*>(out.map);
            uint64_t runs = 0, bad = 0;
            for (const Local& l : locals) {
                const uint32_t sc[3] = {l.x, l.y, l.z};
                const VkSpecializationMapEntry me[3] = {{0, 0, 4}, {1, 4, 4}, {2, 8, 4}};
                VkSpecializationInfo spi{3, me, sizeof(sc), sc};
                VkComputePipelineCreateInfo wci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
                wci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
                wci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
                wci.stage.module = sm;
                wci.stage.pName = "main";
                wci.stage.pSpecializationInfo = &spi;
                wci.layout = tlayout;
                VkPipeline wp = VK_NULL_HANDLE;
                CHECK(vkCreateComputePipelines(dev, VK_NULL_HANDLE, 1, &wci, nullptr, &wp));
                uint64_t local_bad = 0, local_runs = 0;
                uint64_t bad_by[2][2] = {};  // [indirect][group count y odd]
                for (uint32_t gz : zs) {
                    for (uint32_t gy : ys) {
                        for (uint32_t gx : xs) {
                            const uint64_t groups = uint64_t(gx) * gy * gz;
                            if (groups * 4 + 32 > (8u << 20)) continue;
                            for (int indirect = 0; indirect < 2; ++indirect) {
                                std::memset(o, 0, 32 + groups * 4);
                                const uint32_t args3[3] = {gx, gy, gz};
                                std::memcpy(ind.map, args3, sizeof(args3));
                                CHECK(vkResetCommandPool(dev, wpool, 0));
                                VkCommandBufferBeginInfo wbi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
                                wbi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
                                CHECK(vkBeginCommandBuffer(wcmd, &wbi));
                                vkCmdBindPipeline(wcmd, VK_PIPELINE_BIND_POINT_COMPUTE, wp);
                                vkCmdBindDescriptorSets(wcmd, VK_PIPELINE_BIND_POINT_COMPUTE, tlayout, 0, 1, &dset, 0,
                                                        nullptr);
                                if (indirect) {
                                    vkCmdDispatchIndirect(wcmd, ind.buf, 0);
                                } else {
                                    vkCmdDispatch(wcmd, gx, gy, gz);
                                }
                                VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
                                mb.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
                                mb.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
                                vkCmdPipelineBarrier(wcmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                                                     VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
                                CHECK(vkEndCommandBuffer(wcmd));
                                VkSubmitInfo wsi{VK_STRUCTURE_TYPE_SUBMIT_INFO};
                                wsi.commandBufferCount = 1;
                                wsi.pCommandBuffers = &wcmd;
                                CHECK(vkQueueSubmit(q, 1, &wsi, VK_NULL_HANDLE));
                                CHECK(vkQueueWaitIdle(q));
                                ++local_runs;
                                const uint64_t inv = groups * l.x * l.y * l.z;
                                uint64_t twice = 0, missing = 0;
                                for (uint64_t g = 0; g < groups; ++g) {
                                    const uint32_t h = o[8 + g];
                                    if (h == 0) ++missing;
                                    if (h > 1) ++twice;
                                }
                                const bool ok = o[0] == groups && o[1] == 0 && o[5] == inv && twice == 0 &&
                                                missing == 0 && o[2] == gx - 1 && o[3] == gy - 1 && o[4] == gz - 1;
                                if (!ok) {
                                    ++local_bad;
                                    ++bad_by[indirect][gy & 1];
                                    if (print_all || bad + local_bad <= 20) {
                                        say("  WRONG local %ux%ux%u, %s %ux%ux%u: %u workgroups ran (want %llu), %u "
                                            "outside, max id %u,%u,%u, invocations %u (want %llu), %llu missing, "
                                            "%llu more than once",
                                            l.x, l.y, l.z, indirect ? "indirect" : "direct", gx, gy, gz, o[0],
                                            (unsigned long long)groups, o[1], o[2], o[3], o[4], o[5],
                                            (unsigned long long)inv, (unsigned long long)missing,
                                            (unsigned long long)twice);
                                    }
                                }
                            }
                        }
                    }
                }
                say("local %ux%ux%u: %llu dispatches, %llu wrong (direct: %llu with an even y count, %llu odd; "
                    "indirect: %llu even, %llu odd)",
                    l.x, l.y, l.z, (unsigned long long)local_runs, (unsigned long long)local_bad,
                    (unsigned long long)bad_by[0][0], (unsigned long long)bad_by[0][1],
                    (unsigned long long)bad_by[1][0], (unsigned long long)bad_by[1][1]);
                runs += local_runs;
                bad += local_bad;
                vkDestroyPipeline(dev, wp, nullptr);
            }
            say(bad ? "wgcount: %llu of %llu dispatches WRONG" : "wgcount: all %llu dispatches exact (%llu wrong)",
                (unsigned long long)(bad ? bad : runs), (unsigned long long)(bad ? runs : bad));
            return bad ? 4 : 0;
        }

        if (mode == "cbuf" && argc >= 4) {
            // docs/dxvk-vkd3d-review.md item 3: the same constant reads through a buffer pointer (BDA, what the
            // translator emits for every cbuffer) and through a UBO descriptor (vkd3d-proton: up to ~15 % on the
            // Qualcomm driver). cbuf_bda.comp / cbuf_ubo.comp, timed with GPU timestamps, median of 9 runs each.
            Buf cdata = make(64 * 1024), big = make(64u << 20);
            auto* f = static_cast<float*>(cdata.map);
            for (uint32_t i = 0; i < 16 * 1024; ++i) f[i] = 0.999f + static_cast<float>(i % 7) * 1e-4f;
            VkDescriptorSetLayoutBinding cb[2] = {
                {0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
                {1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr}};
            VkDescriptorSetLayoutCreateInfo csl{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
            csl.bindingCount = 2;
            csl.pBindings = cb;
            VkDescriptorSetLayout cdsl = VK_NULL_HANDLE;
            CHECK(vkCreateDescriptorSetLayout(dev, &csl, nullptr, &cdsl));
            VkPipelineLayoutCreateInfo cpl{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
            cpl.setLayoutCount = 1;
            cpl.pSetLayouts = &cdsl;
            cpl.pushConstantRangeCount = 1;
            cpl.pPushConstantRanges = &pcr;
            VkPipelineLayout clayout = VK_NULL_HANDLE;
            CHECK(vkCreatePipelineLayout(dev, &cpl, nullptr, &clayout));
            VkDescriptorPoolSize cps[2] = {{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1}, {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1}};
            VkDescriptorPoolCreateInfo cdpi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
            cdpi.maxSets = 1;
            cdpi.poolSizeCount = 2;
            cdpi.pPoolSizes = cps;
            VkDescriptorPool cpool = VK_NULL_HANDLE;
            CHECK(vkCreateDescriptorPool(dev, &cdpi, nullptr, &cpool));
            VkDescriptorSetAllocateInfo cdai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
            cdai.descriptorPool = cpool;
            cdai.descriptorSetCount = 1;
            cdai.pSetLayouts = &cdsl;
            VkDescriptorSet cset = VK_NULL_HANDLE;
            CHECK(vkAllocateDescriptorSets(dev, &cdai, &cset));
            VkDescriptorBufferInfo cbi[2] = {{big.buf, 0, VK_WHOLE_SIZE}, {cdata.buf, 0, 64 * 1024}};
            VkWriteDescriptorSet cw[2] = {{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET}, {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET}};
            for (int i = 0; i < 2; ++i) {
                cw[i].dstSet = cset;
                cw[i].dstBinding = static_cast<uint32_t>(i);
                cw[i].descriptorCount = 1;
                cw[i].descriptorType = cb[i].descriptorType;
                cw[i].pBufferInfo = &cbi[i];
            }
            vkUpdateDescriptorSets(dev, 2, cw, 0, nullptr);
            VkPhysicalDeviceProperties2 props2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
            vkGetPhysicalDeviceProperties2(pd, &props2);
            const VkPhysicalDeviceProperties& props = props2.properties;
            VkQueryPoolCreateInfo qpi{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
            qpi.queryType = VK_QUERY_TYPE_TIMESTAMP;
            qpi.queryCount = 2;
            VkQueryPool qp = VK_NULL_HANDLE;
            CHECK(vkCreateQueryPool(dev, &qpi, nullptr, &qp));
            VkQueue q = VK_NULL_HANDLE;
            vkGetDeviceQueue(dev, qfi, 0, &q);
            VkCommandBufferAllocateInfo ccai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
            ccai.commandPool = pool;
            ccai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
            ccai.commandBufferCount = 1;
            VkCommandBuffer ccmd = VK_NULL_HANDLE;
            CHECK(vkAllocateCommandBuffers(dev, &ccai, &ccmd));
            const char* names[2] = {"BDA (buffer pointer)", "UBO (descriptor)"};
            double med[2] = {0, 0};
            float first[2][4] = {};
            for (int k = 0; k < 2; ++k) {
                VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
                ci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
                ci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
                ci.stage.module = module_of(argv[2 + k]);
                ci.stage.pName = "main";
                ci.layout = clayout;
                VkPipeline cp = VK_NULL_HANDLE;
                CHECK(vkCreateComputePipelines(dev, VK_NULL_HANDLE, 1, &ci, nullptr, &cp));
                std::vector<double> ms;
                for (int run = 0; run < 10; ++run) {  // run 0 = warm-up, not counted
                    CHECK(vkResetCommandBuffer(ccmd, 0));
                    VkCommandBufferBeginInfo cbb{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
                    CHECK(vkBeginCommandBuffer(ccmd, &cbb));
                    vkCmdResetQueryPool(ccmd, qp, 0, 2);
                    vkCmdBindPipeline(ccmd, VK_PIPELINE_BIND_POINT_COMPUTE, cp);
                    vkCmdBindDescriptorSets(ccmd, VK_PIPELINE_BIND_POINT_COMPUTE, clayout, 0, 1, &cset, 0, nullptr);
                    const uint64_t pc_bda = cdata.bda;
                    vkCmdPushConstants(ccmd, clayout, pcr.stageFlags, 0, sizeof(pc_bda), &pc_bda);
                    vkCmdWriteTimestamp(ccmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, qp, 0);
                    vkCmdDispatch(ccmd, 4096, 1, 1);  // 4096 x 64 threads, 16 B out each = 4 MiB
                    vkCmdWriteTimestamp(ccmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, qp, 1);
                    CHECK(vkEndCommandBuffer(ccmd));
                    VkSubmitInfo csi{VK_STRUCTURE_TYPE_SUBMIT_INFO};
                    csi.commandBufferCount = 1;
                    csi.pCommandBuffers = &ccmd;
                    CHECK(vkQueueSubmit(q, 1, &csi, VK_NULL_HANDLE));
                    CHECK(vkQueueWaitIdle(q));
                    uint64_t ts[2] = {};
                    CHECK(vkGetQueryPoolResults(dev, qp, 0, 2, sizeof(ts), ts, sizeof(uint64_t),
                                                VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT));
                    if (run > 0) ms.push_back(static_cast<double>(ts[1] - ts[0]) * props.limits.timestampPeriod * 1e-6);
                }
                std::sort(ms.begin(), ms.end());
                med[k] = ms[ms.size() / 2];
                std::memcpy(first[k], big.map, sizeof(first[k]));
                say("%s: median %.3f ms (min %.3f, max %.3f), out[0] = %g %g %g %g", names[k], med[k], ms.front(),
                    ms.back(), first[k][0], first[k][1], first[k][2], first[k][3]);
                vkDestroyPipeline(dev, cp, nullptr);
            }
            const bool same = std::memcmp(first[0], first[1], sizeof(first[0])) == 0;
            say("cbuf: UBO / BDA = %.3f (%s); results %s", med[1] / med[0],
                med[1] < med[0] ? "UBO faster" : "UBO not faster", same ? "identical" : "DIFFER");
            return same ? 0 : 4;
        }

        VkComputePipelineCreateInfo cpci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
        cpci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
        cpci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
        cpci.stage.module = module_of(argv[2]);
        cpci.stage.pName = "main";
        cpci.layout = tlayout;
        VkPipeline pipe = VK_NULL_HANDLE;
        CHECK(vkCreateComputePipelines(dev, VK_NULL_HANDLE, 1, &cpci, nullptr, &pipe));

        VkCommandBufferAllocateInfo cai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        cai.commandPool = pool;
        cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        cai.commandBufferCount = 1;
        VkCommandBuffer cmd = VK_NULL_HANDLE;
        CHECK(vkAllocateCommandBuffers(dev, &cai, &cmd));
        VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        CHECK(vkBeginCommandBuffer(cmd, &bi));
        if (mode == "sgtest" || mode == "wftest") {
            // One 4x4x4 workgroup; every thread reports its subgroup and what the subgroup operations gave it.
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipe);
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, tlayout, 0, 1, &dset, 0, nullptr);
            vkCmdDispatch(cmd, 1, 1, 1);
            CHECK(vkEndCommandBuffer(cmd));
            VkQueue q = VK_NULL_HANDLE;
            vkGetDeviceQueue(dev, qfi, 0, &q);
            VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
            si.commandBufferCount = 1;
            si.pCommandBuffers = &cmd;
            CHECK(vkQueueSubmit(q, 1, &si, VK_NULL_HANDLE));
            CHECK(vkQueueWaitIdle(q));
            const auto* w = static_cast<const uint32_t*>(out.map);
            if (mode == "wftest" && argc >= 4 && std::strcmp(argv[3], "raw") == 0) {
                for (uint32_t li : {0u, 16u, 31u, 32u, 40u, 47u, 48u, 63u}) {
                    const uint32_t* t = w + li * 16;
                    say("thread %2u (key %u): %s, %u iteration(s), ballot %08x%08x", li, t[3],
                        t[15] == 0xD0D0u ? "ran" : "DID NOT RUN", t[0], t[2], t[1]);
                }
                return 0;
            }
            if (mode == "wftest") {
                // Per group of 16 threads: iterations until the group left the loop and the ballot it saw then.
                int wrong = 0;
                for (uint32_t li = 0; li < 64; ++li) {
                    const uint32_t* t = w + li * 16;
                    const uint32_t key = li / 16;
                    const uint64_t want = ~0ull << (16 * key);
                    const uint64_t got = (static_cast<uint64_t>(t[2]) << 32) | t[1];
                    const bool ok = t[15] == 0xD0D0u && t[0] == key + 1 && got == want;
                    if (!ok) ++wrong;
                    if (li % 16 == 0 || !ok) {
                        say("thread %2u (group %u): %u iteration(s), ballot %016llx%s", li, key, t[0],
                            (unsigned long long)got, ok ? "" : "  <-- WRONG");
                        if (!ok && wrong > 6) break;
                    }
                }
                say(wrong ? "waterfall loop: WRONG for %d thread(s)" : "waterfall loop: correct (%d wrong)", wrong);
                return wrong ? 4 : 0;
            }
            say("thread: size lane nsub sgid | ballot.x ballot.y | bfirst-1000 b(0)-2000 firstLane shuffle-3000 "
                "b(first)-4000 b(32)-5000 | or add");
            for (uint32_t li = 0; li < 64; ++li) {
                const uint32_t* t = w + li * 16;
                if (t[15] != 0xD0D0u) {
                    say("%2u: did not run", li);
                    continue;
                }
                say("%2u: %3u %3u %2u %2u | %08x %08x | %3d %3d %3u %3d %3d %3d | %08x %u", li, t[0], t[1], t[2], t[3],
                    t[4], t[5], (int)t[6] - 1000, (int)t[7] - 2000, t[8], (int)t[9] - 3000, (int)t[12] - 4000,
                    (int)t[13] - 5000, t[10], t[11]);
            }
            return 0;
        }
        uint64_t pcs[3][21];
        for (uint32_t k = 0; k < 3; ++k) {
            for (uint32_t i = 0; i < 21; ++i) pcs[k][i] = 0xA000000000000000ull + (uint64_t(k) << 32) + i * 0x101u;
            pcs[k][3] = 0x0000004012345678ull + k;      // split / guard test value (a valid address shape)
            pcs[k][4] = table.bda;
            pcs[k][5] = 0x00000040FFFFFFF0ull + k;      // add with carry into the high word
            pcs[k][6] = 0x20 + k;
            pcs[k][7] = 7 + k * 100;                    // element index
            pcs[k][8] = sink.bda;
            pcs[k][9] = k;
            pcs[k][10] = nullb.bda;
            pcs[k][11] = k == 1 ? data.bda : (k == 0 ? 0x14ull : 0x492492490014ull);  // nil, valid, wild
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipe);
            vkCmdPushConstants(cmd, tlayout, VK_SHADER_STAGE_ALL, 0, 168, pcs[k]);
            if (k == 0) vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, tlayout, 0, 1, &dset, 0, nullptr);
            vkCmdDispatch(cmd, 1, 1, 1);
        }
        CHECK(vkEndCommandBuffer(cmd));
        VkQueue q = VK_NULL_HANDLE;
        vkGetDeviceQueue(dev, qfi, 0, &q);
        VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        si.commandBufferCount = 1;
        si.pCommandBuffers = &cmd;
        say("submit...");
        CHECK(vkQueueSubmit(q, 1, &si, VK_NULL_HANDLE));
        CHECK(vkQueueWaitIdle(q));

        const auto* v = static_cast<const uint64_t*>(out.map);
        int bad = 0;
        auto expect = [&](uint32_t k, uint32_t slot, uint64_t want, const char* what) {
            const uint64_t got = v[k * 64 + slot];
            if (got != want) {
                ++bad;
                say("  MISMATCH dispatch %u, %s: got %#llx, expected %#llx", k, what, (unsigned long long)got,
                    (unsigned long long)want);
            }
        };
        for (uint32_t k = 0; k < 3; ++k) {
            char name[48];
            for (uint32_t i = 0; i < 21; ++i) {
                std::snprintf(name, sizeof(name), "push constant member %u (offset %u)", i, i * 8);
                expect(k, i, pcs[k][i], name);
            }
            const uint64_t m3 = pcs[k][3];
            expect(k, 21, m3 & 0xFFFFFFFFu, "low word of u64 (bitcast)");
            expect(k, 22, m3 >> 32, "high word of u64 (bitcast)");
            expect(k, 23, m3 + 1, "u64 rebuilt from two words");
            expect(k, 24, 1, "guard condition for a valid address");
            expect(k, 25, data.bda, "address loaded from memory");
            expect(k, 26, dat[0], "load through that address");
            expect(k, 27, dat[3], "load at +12");
            expect(k, 28, pcs[k][5] + pcs[k][6], "u64 add with carry");
            expect(k, 29, pcs[k][5] * 24, "u64 multiply");
            expect(k, 30, pcs[k][5] << 3, "u64 shift left");
            expect(k, 31, dat[7 + k * 100], "indexed load (address + index * 4)");
            const uint64_t g = pcs[k][11];
            const bool ok = g >= 0x80000 && g < (1ull << 40);
            expect(k, 32, ok ? g : nullb.bda + (g & 0x7FFFF), "guarded address");
            expect(k, 33, ok ? dat[0] : 0xAB5EC0DEu, "load through the guarded address");
            expect(k, 34, m3 & 0xFFFFFFFFu, "low word by convert");
            expect(k, 35, m3 >> 32, "high word by shift + convert");
            expect(k, 36, m3 + 1, "u64 rebuilt by shift + or");
            const uint64_t sum = pcs[k][5] + pcs[k][6];
            expect(k, 37, sum & 0xFFFFFFFFu, "low word of a computed u64 (bitcast)");
            expect(k, 38, sum >> 32, "high word of a computed u64 (bitcast)");
            expect(k, 39, m3, "u64 from two converted words (bitcast join)");
            expect(k, 40, data.bda & 0xFFFFFFFFu, "low word of a u64 loaded from memory (bitcast)");
            if (static_cast<const uint32_t*>(sink.map)[k] != 0xC0FFEEu + k) {
                ++bad;
                say("  MISMATCH dispatch %u, store through an address: got %#x", k,
                    static_cast<const uint32_t*>(sink.map)[k]);
            }
        }
        say(bad ? "selftest: %d mismatch(es)" : "selftest: all checks passed (%d mismatches)", bad);
        return bad ? 4 : 0;
    }
