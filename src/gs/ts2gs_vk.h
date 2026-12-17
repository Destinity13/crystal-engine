#pragma once
// TS2 own renderer: Vulkan device (TS2_GS_API=vulkan). Same compute shaders as the OpenGL path, compiled to SPIR-V
// ahead of time (tools/ts2gs/spv_bauen.sh -> gs_shaders/spv). Runs the exact same command stream: buffer uploads,
// copies, dispatches and read-backs are recorded in order, each followed by a full memory barrier (what the GL
// path's glMemoryBarrier calls do), and submitted in batches so the GPU starts early.
// No Vulkan SDK needed at run time: the loader (libvulkan.so.1 / vulkan-1.dll) is opened with dlopen.
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>
#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <dlfcn.h>
#endif

namespace ts2gs
{
#define TS2VK_INST(X) X(vkEnumeratePhysicalDevices) X(vkGetPhysicalDeviceProperties) X(vkGetPhysicalDeviceMemoryProperties) \
    X(vkGetPhysicalDeviceQueueFamilyProperties) X(vkGetPhysicalDeviceFeatures) X(vkCreateDevice) X(vkGetDeviceProcAddr) \
    X(vkEnumerateDeviceExtensionProperties) X(vkGetPhysicalDeviceFeatures2)
#define TS2VK_DEV(X) X(vkGetDeviceQueue) X(vkCreateBuffer) X(vkDestroyBuffer) X(vkGetBufferMemoryRequirements) X(vkAllocateMemory) \
    X(vkFreeMemory) X(vkBindBufferMemory) X(vkMapMemory) X(vkCreateCommandPool) X(vkAllocateCommandBuffers) X(vkBeginCommandBuffer) \
    X(vkEndCommandBuffer) X(vkResetCommandBuffer) X(vkQueueSubmit) X(vkCreateFence) X(vkWaitForFences) X(vkResetFences) X(vkGetFenceStatus) \
    X(vkCmdCopyBuffer) X(vkCmdPipelineBarrier) X(vkCmdBindPipeline) X(vkCmdBindDescriptorSets) X(vkCmdPushConstants) X(vkCmdDispatch) \
    X(vkCreateShaderModule) X(vkCreateDescriptorSetLayout) X(vkCreatePipelineLayout) X(vkCreateComputePipelines) \
    X(vkCreateDescriptorPool) X(vkAllocateDescriptorSets) X(vkFreeDescriptorSets) X(vkUpdateDescriptorSets) X(vkCmdFillBuffer) \
    X(vkCreateQueryPool) X(vkCmdResetQueryPool) X(vkCmdWriteTimestamp) X(vkGetQueryPoolResults) \
    X(vkCreateRenderPass) X(vkCreateFramebuffer) X(vkCreateGraphicsPipelines) X(vkCmdBeginRenderPass) X(vkCmdEndRenderPass) \
    X(vkCmdDraw) X(vkCmdSetViewport) X(vkCmdSetScissor)
#define TS2VK_DECL(n) inline PFN_##n n##_ = nullptr;
TS2VK_INST(TS2VK_DECL)
TS2VK_DEV(TS2VK_DECL)
#undef TS2VK_DECL

class VkDev
{
public:
    static VkDev *&get() { static VkDev *d = nullptr; return d; }

    bool init()
    {
#if defined(_WIN32)
        HMODULE lib = LoadLibraryA("vulkan-1.dll");
        auto gipa = lib ? reinterpret_cast<PFN_vkGetInstanceProcAddr>(reinterpret_cast<void *>(GetProcAddress(lib, "vkGetInstanceProcAddr"))) : nullptr;
#else
        void *lib = dlopen("libvulkan.so.1", RTLD_NOW | RTLD_LOCAL);
        auto gipa = lib ? reinterpret_cast<PFN_vkGetInstanceProcAddr>(dlsym(lib, "vkGetInstanceProcAddr")) : nullptr;
#endif
        if (!gipa) { std::fprintf(stderr, "[ts2gs] Vulkan loader not found\n"); return false; }
        auto createInstance = reinterpret_cast<PFN_vkCreateInstance>(gipa(nullptr, "vkCreateInstance"));
        VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO}; app.pApplicationName = "TS2 Recomp"; app.apiVersion = VK_API_VERSION_1_2;
        VkInstanceCreateInfo ici{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO}; ici.pApplicationInfo = &app;
        if (!createInstance || createInstance(&ici, nullptr, &m_inst) != VK_SUCCESS) { std::fprintf(stderr, "[ts2gs] vkCreateInstance failed\n"); return false; }
#define TS2VK_LOADI(n) n##_ = reinterpret_cast<PFN_##n>(gipa(m_inst, #n)); if (!n##_) { std::fprintf(stderr, "[ts2gs] missing %s\n", #n); return false; }
        TS2VK_INST(TS2VK_LOADI)
#undef TS2VK_LOADI
        // GPU: the one with the most device-local memory (the dedicated card), TS2_GS_VK_DEVICE=<index> overrides
        uint32_t n = 0; vkEnumeratePhysicalDevices_(m_inst, &n, nullptr);
        std::vector<VkPhysicalDevice> pds(n); vkEnumeratePhysicalDevices_(m_inst, &n, pds.data());
        if (!n) { std::fprintf(stderr, "[ts2gs] no Vulkan device\n"); return false; }
        const char *want = std::getenv("TS2_GS_VK_DEVICE");
        uint64_t best = 0;
        for (uint32_t i = 0; i < n; ++i)
        {
            VkPhysicalDeviceFeatures f{}; vkGetPhysicalDeviceFeatures_(pds[i], &f);
            if (!f.shaderFloat64) continue;
            VkPhysicalDeviceMemoryProperties mp{}; vkGetPhysicalDeviceMemoryProperties_(pds[i], &mp);
            uint64_t local = 0;
            for (uint32_t h = 0; h < mp.memoryHeapCount; ++h) if (mp.memoryHeaps[h].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) local += mp.memoryHeaps[h].size;
            if (want && *want) { if (uint32_t(std::atoi(want)) == i) { m_pd = pds[i]; break; } continue; }
            if (local > best) { best = local; m_pd = pds[i]; }
        }
        if (!m_pd) { std::fprintf(stderr, "[ts2gs] no Vulkan device with 64-bit floats\n"); return false; }
        VkPhysicalDeviceProperties props{}; vkGetPhysicalDeviceProperties_(m_pd, &props);
        m_tsPeriod = props.limits.timestampPeriod;
        vkGetPhysicalDeviceMemoryProperties_(m_pd, &m_mem);
        uint32_t qn = 0; vkGetPhysicalDeviceQueueFamilyProperties_(m_pd, &qn, nullptr);
        std::vector<VkQueueFamilyProperties> qf(qn); vkGetPhysicalDeviceQueueFamilyProperties_(m_pd, &qn, qf.data());
        m_qfam = ~0u;
        for (uint32_t i = 0; i < qn && m_qfam == ~0u; ++i) if ((qf[i].queueFlags & VK_QUEUE_COMPUTE_BIT) && (qf[i].queueFlags & VK_QUEUE_GRAPHICS_BIT)) m_qfam = i;
        for (uint32_t i = 0; i < qn && m_qfam == ~0u; ++i) if (qf[i].queueFlags & VK_QUEUE_COMPUTE_BIT) m_qfam = i;
        if (m_qfam == ~0u) return false;
        m_timestamps = qf[m_qfam].timestampValidBits != 0;
        const float prio = 1.0f;
        VkDeviceQueueCreateInfo qci{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO}; qci.queueFamilyIndex = m_qfam; qci.queueCount = 1; qci.pQueuePriorities = &prio;
        VkPhysicalDeviceFeatures feat{}; feat.shaderFloat64 = VK_TRUE;
        VkDeviceCreateInfo dci{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO}; dci.queueCreateInfoCount = 1; dci.pQueueCreateInfos = &qci; dci.pEnabledFeatures = &feat;
        // 17 Dec 2026 (hardware rasterization): ordered pixel interlock + stores from fragment shaders. TS2_GS_HWRASTER=0: not asked for.
        VkPhysicalDeviceFragmentShaderInterlockFeaturesEXT fsi{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FRAGMENT_SHADER_INTERLOCK_FEATURES_EXT};
        const char *extName = VK_EXT_FRAGMENT_SHADER_INTERLOCK_EXTENSION_NAME;
        {
            const char *e = std::getenv("TS2_GS_HWRASTER");
            bool hasExt = false;
            uint32_t en = 0; vkEnumerateDeviceExtensionProperties_(m_pd, nullptr, &en, nullptr);
            std::vector<VkExtensionProperties> ex(en); vkEnumerateDeviceExtensionProperties_(m_pd, nullptr, &en, ex.data());
            for (auto &x : ex) if (std::strcmp(x.extensionName, extName) == 0) hasExt = true;
            VkPhysicalDeviceFeatures2 f2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2}; VkPhysicalDeviceFragmentShaderInterlockFeaturesEXT q{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FRAGMENT_SHADER_INTERLOCK_FEATURES_EXT};
            if (hasExt) { f2.pNext = &q; vkGetPhysicalDeviceFeatures2_(m_pd, &f2); }
            if (!(e && *e == '0') && hasExt && q.fragmentShaderPixelInterlock && f2.features.fragmentStoresAndAtomics)
            {
                fsi.fragmentShaderPixelInterlock = VK_TRUE; feat.fragmentStoresAndAtomics = VK_TRUE;
                dci.pNext = &fsi; dci.enabledExtensionCount = 1; dci.ppEnabledExtensionNames = &extName; m_interlock = true;
            }
            std::fprintf(stderr, "[ts2gs] Vulkan pixel interlock: %s\n", m_interlock ? "yes (hardware rasterization possible)" : hasExt ? "extension without pixel interlock" : "no");
        }
        if (vkCreateDevice_(m_pd, &dci, nullptr, &m_dev) != VK_SUCCESS) { std::fprintf(stderr, "[ts2gs] vkCreateDevice failed\n"); return false; }
#define TS2VK_LOADD(n) n##_ = reinterpret_cast<PFN_##n>(vkGetDeviceProcAddr_(m_dev, #n)); if (!n##_) { std::fprintf(stderr, "[ts2gs] missing %s\n", #n); return false; }
        TS2VK_DEV(TS2VK_LOADD)
#undef TS2VK_LOADD
        vkGetDeviceQueue_(m_dev, m_qfam, 0, &m_queue);
        VkCommandPoolCreateInfo cpi{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO}; cpi.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT; cpi.queueFamilyIndex = m_qfam;
        vkCreateCommandPool_(m_dev, &cpi, nullptr, &m_pool);
        for (auto &s : m_slots)
        {
            VkCommandBufferAllocateInfo cai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO}; cai.commandPool = m_pool; cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY; cai.commandBufferCount = 1;
            vkAllocateCommandBuffers_(m_dev, &cai, &s.cb);
            VkFenceCreateInfo fci{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO}; fci.flags = VK_FENCE_CREATE_SIGNALED_BIT;
            vkCreateFence_(m_dev, &fci, nullptr, &s.fence);
            if (!makeRaw(s.staging, kStaging, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, true)) return false;
        }
        // one layout for all three programs: 17 storage buffers (bindings 0..16, 15 = texture replacements, 16 = decoded textures) and 16 push-constant words (P[16])
        std::vector<VkDescriptorSetLayoutBinding> b(17);
        for (uint32_t i = 0; i < 17; ++i) b[i] = {i, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_ALL, nullptr};   // (17 Dec: ALL, the hardware rasterization uses the same set)
        VkDescriptorSetLayoutCreateInfo lci{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO}; lci.bindingCount = 17; lci.pBindings = b.data();
        vkCreateDescriptorSetLayout_(m_dev, &lci, nullptr, &m_dsl);
        VkPushConstantRange pcr{VK_SHADER_STAGE_ALL, 0, 64};
        VkPipelineLayoutCreateInfo plci{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO}; plci.setLayoutCount = 1; plci.pSetLayouts = &m_dsl; plci.pushConstantRangeCount = 1; plci.pPushConstantRanges = &pcr;
        vkCreatePipelineLayout_(m_dev, &plci, nullptr, &m_pl);
        VkDescriptorPoolSize ps{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 17u * 1024u};
        VkDescriptorPoolCreateInfo dpi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO}; dpi.flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT; dpi.maxSets = 1024; dpi.poolSizeCount = 1; dpi.pPoolSizes = &ps;
        vkCreateDescriptorPool_(m_dev, &dpi, nullptr, &m_dpool);
        if (m_timestamps)
        {
            VkQueryPoolCreateInfo qpi{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO}; qpi.queryType = VK_QUERY_TYPE_TIMESTAMP; qpi.queryCount = kQueries;
            for (auto &s : m_slots) vkCreateQueryPool_(m_dev, &qpi, nullptr, &s.qpool);
        }
        m_bufs.push_back({});   // handle 0 = none
        begin();
        std::fprintf(stderr, "[ts2gs] Vulkan: %s (API %u.%u.%u)\n", props.deviceName, VK_VERSION_MAJOR(props.apiVersion), VK_VERSION_MINOR(props.apiVersion), VK_VERSION_PATCH(props.apiVersion));
        get() = this;
        return true;
    }

    // ---- programs ----
    uint32_t program(const std::string &spvPath, const char *name)
    {
        FILE *f = std::fopen(spvPath.c_str(), "rb");
        if (!f) { std::fprintf(stderr, "[ts2gs] %s: %s missing (tools/ts2gs/spv_bauen.sh)\n", name, spvPath.c_str()); return 0; }
        std::vector<uint32_t> code; uint32_t w;
        while (std::fread(&w, 4, 1, f) == 1) code.push_back(w);
        std::fclose(f);
        VkShaderModuleCreateInfo smi{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO}; smi.codeSize = code.size() * 4; smi.pCode = code.data();
        VkShaderModule sm = VK_NULL_HANDLE;
        if (vkCreateShaderModule_(m_dev, &smi, nullptr, &sm) != VK_SUCCESS) { std::fprintf(stderr, "[ts2gs] %s: bad SPIR-V\n", name); return 0; }
        VkComputePipelineCreateInfo cpi{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
        cpi.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, sm, "main", nullptr};
        cpi.layout = m_pl;
        VkPipeline p = VK_NULL_HANDLE;
        if (vkCreateComputePipelines_(m_dev, VK_NULL_HANDLE, 1, &cpi, nullptr, &p) != VK_SUCCESS) { std::fprintf(stderr, "[ts2gs] %s: pipeline failed\n", name); return 0; }
        m_pipes.push_back(p);
        return uint32_t(m_pipes.size());   // 1-based
    }

    // ---- buffers (handles; storage is replaced when it has to grow, the old one lives until the GPU is past it) ----
    uint32_t create(size_t size, const void *init = nullptr)
    {
        m_bufs.push_back({});
        const uint32_t h = uint32_t(m_bufs.size() - 1);
        ensure(h, size);
        if (init) sub(h, 0, size, init); else fill0(h, size);
        return h;
    }
    // glNamedBufferData: new size, contents undefined (or the given data)
    void data(uint32_t h, size_t size, const void *d)
    {
        ensure(h, size);
        if (d && size) sub(h, 0, size, d);
    }
    void sub(uint32_t h, size_t off, size_t size, const void *d)
    {
        if (!size) return;
        const size_t a = stage(size);
        std::memcpy(static_cast<uint8_t *>(cur().staging.map) + a, d, size);
        // a dispatch may still read the old contents; two copies into the same buffer must stay in order
        if (m_dirtyCompute || std::find(m_tWritten.begin(), m_tWritten.end(), h) != m_tWritten.end()) barrier();
        m_tWritten.push_back(h);
        VkBufferCopy r{a, off, size};
        vkCmdCopyBuffer_(cur().cb, cur().staging.buf, m_bufs[h].buf, 1, &r);
        m_dirtyTransfer = true;
    }
    void copy(uint32_t src, uint32_t dst, size_t so, size_t dof, size_t size)
    {
        if (!size) return;
        if (m_dirtyCompute || m_dirtyTransfer) barrier();
        VkBufferCopy r{so, dof, size};
        vkCmdCopyBuffer_(cur().cb, m_bufs[src].buf, m_bufs[dst].buf, 1, &r);
        m_dirtyTransfer = true; m_tWritten.push_back(dst);
    }
    void fill0(uint32_t h, size_t size) { if (size) { if (m_dirtyCompute || m_dirtyTransfer) barrier(); vkCmdFillBuffer_(cur().cb, m_bufs[h].buf, 0, VK_WHOLE_SIZE, 0u); m_dirtyTransfer = true; m_tWritten.push_back(h); } }
    // read back: everything recorded so far runs, then the bytes are copied out (waits, like glGetNamedBufferSubData)
    void read(uint32_t h, size_t off, size_t size, void *out)
    {
        if (!size) return;
        if (m_readback.size < size) { destroyRaw(m_readback); makeRaw(m_readback, std::max<size_t>(size, 4u << 20), VK_BUFFER_USAGE_TRANSFER_DST_BIT, true); }
        if (m_dirtyCompute || m_dirtyTransfer) barrier();
        VkBufferCopy r{off, 0, size};
        vkCmdCopyBuffer_(cur().cb, m_bufs[h].buf, m_readback.buf, 1, &r);
        VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER}; mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT; mb.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
        vkCmdPipelineBarrier_(cur().cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
        submit(true);
        std::memcpy(out, m_readback.map, size);
    }

    // asynchronous read-back: recorded and submitted, the caller goes on; readPoll() copies the bytes out when done
    int readAsync(uint32_t h, size_t off, size_t size)
    {
        int t = -1;
        for (size_t i = 0; i < m_async.size(); ++i) if (!m_async[i].busy) { t = int(i); break; }
        if (t < 0) { m_async.push_back({}); t = int(m_async.size() - 1); }
        Async &a = m_async[t];
        if (a.raw.size < size) { if (a.raw.buf) cur().garbage.push_back(a.raw); a.raw = {}; makeRaw(a.raw, std::max<size_t>(size, 1u << 20), VK_BUFFER_USAGE_TRANSFER_DST_BIT, true); }
        if (m_dirtyCompute || m_dirtyTransfer) barrier();
        if (size) { VkBufferCopy r{off, 0, size}; vkCmdCopyBuffer_(cur().cb, m_bufs[h].buf, a.raw.buf, 1, &r); }
        VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER}; mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT; mb.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
        vkCmdPipelineBarrier_(cur().cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
        a.busy = true; a.size = size; a.serial = m_serial + 1u;   // the submission below
        submit(false);
        return t;
    }
    bool readPoll(int t, std::vector<uint8_t> &out, bool wait)
    {
        Async &a = m_async[size_t(t)];
        if (!a.busy) return false;
        if (!done(a.serial, wait)) return false;
        out.resize(a.size);
        if (a.size) std::memcpy(out.data(), a.raw.map, a.size);
        a.busy = false;
        return true;
    }

    // ---- dispatch ----
    void dispatch(uint32_t prog, const uint32_t (&set)[17], const uint32_t *P, uint32_t x, uint32_t y, uint32_t z)
    {
        if (m_dirtyCompute || m_dirtyTransfer) barrier();
        Slot &s = cur();
        vkCmdBindPipeline_(s.cb, VK_PIPELINE_BIND_POINT_COMPUTE, m_pipes[prog - 1]);
        VkDescriptorSet ds = descriptorSet(set);
        vkCmdBindDescriptorSets_(s.cb, VK_PIPELINE_BIND_POINT_COMPUTE, m_pl, 0, 1, &ds, 0, nullptr);
        uint32_t pc[16] = {};
        if (P) std::memcpy(pc, P, 64);
        vkCmdPushConstants_(s.cb, m_pl, VK_SHADER_STAGE_ALL, 0, 64, pc);
        vkCmdDispatch_(s.cb, x, y, z);
        m_dirtyCompute = true;
        if (++s.dispatches >= 16u) submit(false);   // keep the GPU fed: hand over work in batches
    }
    // ---- hardware rasterization (17 Dec 2026) ----
    bool interlock() const { return m_interlock; }
    static constexpr uint32_t kHwTarget = 2048;   // PS2 frame coordinates are below 2048 in x and y
    // vertex + fragment SPIR-V -> pipeline (1-based handle like program()); no attachments, the fragment shader writes buffers
    uint32_t graphicsProgram(const std::string &vsPath, const std::string &fsPath, const char *name)
    {
        if (!m_interlock) return 0;
        auto load = [&](const std::string &path, VkShaderModule &sm) {
            FILE *f = std::fopen(path.c_str(), "rb");
            if (!f) { std::fprintf(stderr, "[ts2gs] %s: %s missing\n", name, path.c_str()); return false; }
            std::vector<uint32_t> code; uint32_t w; while (std::fread(&w, 4, 1, f) == 1) code.push_back(w); std::fclose(f);
            VkShaderModuleCreateInfo smi{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO}; smi.codeSize = code.size() * 4; smi.pCode = code.data();
            return vkCreateShaderModule_(m_dev, &smi, nullptr, &sm) == VK_SUCCESS; };
        VkShaderModule vs = VK_NULL_HANDLE, fs = VK_NULL_HANDLE;
        if (!load(vsPath, vs) || !load(fsPath, fs)) return 0;
        if (!m_rpass)
        {
            VkSubpassDescription sp{}; sp.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
            VkRenderPassCreateInfo rpi{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO}; rpi.subpassCount = 1; rpi.pSubpasses = &sp;
            if (vkCreateRenderPass_(m_dev, &rpi, nullptr, &m_rpass) != VK_SUCCESS) { std::fprintf(stderr, "[ts2gs] render pass failed\n"); return 0; }
            VkFramebufferCreateInfo fbi{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO}; fbi.renderPass = m_rpass; fbi.width = kHwTarget; fbi.height = kHwTarget; fbi.layers = 1;
            if (vkCreateFramebuffer_(m_dev, &fbi, nullptr, &m_fb) != VK_SUCCESS) { std::fprintf(stderr, "[ts2gs] framebuffer failed\n"); return 0; }
        }
        VkPipelineShaderStageCreateInfo st[2] = {{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, vs, "main", nullptr},
                                                 {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, fs, "main", nullptr}};
        VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO}; ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO}; vp.viewportCount = 1; vp.scissorCount = 1;
        VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO}; rs.polygonMode = VK_POLYGON_MODE_FILL; rs.cullMode = VK_CULL_MODE_NONE; rs.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE; rs.lineWidth = 1.0f;
        VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO}; ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
        VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
        const VkDynamicState dyn[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
        VkPipelineDynamicStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO}; ds.dynamicStateCount = 2; ds.pDynamicStates = dyn;
        VkGraphicsPipelineCreateInfo gpi{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
        gpi.stageCount = 2; gpi.pStages = st; gpi.pVertexInputState = &vi; gpi.pInputAssemblyState = &ia; gpi.pViewportState = &vp; gpi.pRasterizationState = &rs;
        gpi.pMultisampleState = &ms; gpi.pColorBlendState = &cb; gpi.pDynamicState = &ds; gpi.layout = m_pl; gpi.renderPass = m_rpass; gpi.subpass = 0;
        VkPipeline pl = VK_NULL_HANDLE;
        if (vkCreateGraphicsPipelines_(m_dev, VK_NULL_HANDLE, 1, &gpi, nullptr, &pl) != VK_SUCCESS) { std::fprintf(stderr, "[ts2gs] %s: graphics pipeline failed\n", name); return 0; }
        m_pipes.push_back(pl);
        std::fprintf(stderr, "[ts2gs] hardware rasterization ready (%s)\n", name);
        return uint32_t(m_pipes.size());
    }
    // one pass of primitives through the hardware rasterizer: vertexCount = 6 per primitive
    void draw(uint32_t prog, const uint32_t (&set)[17], const uint32_t *P, uint32_t vertexCount)
    {
        if (m_dirtyCompute || m_dirtyTransfer) barrier();
        Slot &s = cur();
        VkRenderPassBeginInfo rbi{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO}; rbi.renderPass = m_rpass; rbi.framebuffer = m_fb; rbi.renderArea = {{0, 0}, {kHwTarget, kHwTarget}};
        vkCmdBeginRenderPass_(s.cb, &rbi, VK_SUBPASS_CONTENTS_INLINE);
        vkCmdBindPipeline_(s.cb, VK_PIPELINE_BIND_POINT_GRAPHICS, m_pipes[prog - 1]);
        VkDescriptorSet dset = descriptorSet(set);
        vkCmdBindDescriptorSets_(s.cb, VK_PIPELINE_BIND_POINT_GRAPHICS, m_pl, 0, 1, &dset, 0, nullptr);
        uint32_t pc[16] = {}; if (P) std::memcpy(pc, P, 64);
        vkCmdPushConstants_(s.cb, m_pl, VK_SHADER_STAGE_ALL, 0, 64, pc);
        const VkViewport v{0.0f, 0.0f, float(kHwTarget), float(kHwTarget), 0.0f, 1.0f}; const VkRect2D sc{{0, 0}, {kHwTarget, kHwTarget}};
        vkCmdSetViewport_(s.cb, 0, 1, &v); vkCmdSetScissor_(s.cb, 0, 1, &sc);
        vkCmdDraw_(s.cb, vertexCount, 1, 0, 0);
        vkCmdEndRenderPass_(s.cb);
        m_dirtyCompute = true;
        if (++s.dispatches >= 16u) submit(false);
    }
    // GPU time of one dispatch (TS2_GS_STATS): timestamp pair around it, read in collect()
    int timeBegin() { Slot &s = cur(); if (!s.qpool || s.qUsed + 2u > kQueries) return -1; vkCmdWriteTimestamp_(s.cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, s.qpool, s.qUsed); return int(s.qUsed); }
    void timeEnd(int q, bool tag) { if (q < 0) return; Slot &s = cur(); vkCmdWriteTimestamp_(s.cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, s.qpool, s.qUsed + 1u); s.qTags.push_back(tag); s.qUsed += 2u; }
    // finished timings, in ms: total and of the tagged ones
    void collect(double &total, double &tagged) { total += m_doneMs; tagged += m_doneTagMs; m_doneMs = m_doneTagMs = 0; }
    void finish() { submit(true); }

private:
    struct Raw { VkBuffer buf = VK_NULL_HANDLE; VkDeviceMemory mem = VK_NULL_HANDLE; size_t size = 0; void *map = nullptr; };
    struct Slot
    {
        VkCommandBuffer cb = VK_NULL_HANDLE; VkFence fence = VK_NULL_HANDLE; Raw staging; size_t stUsed = 0; uint32_t dispatches = 0;
        std::vector<Raw> garbage; std::vector<VkDescriptorSet> deadSets; uint64_t serial = 0;
        VkQueryPool qpool = VK_NULL_HANDLE; uint32_t qUsed = 0; std::vector<bool> qTags; bool recording = false;
    };
    static constexpr size_t kStaging = 48u << 20;
    static constexpr uint32_t kQueries = 2048, kSlots = 3;
    VkInstance m_inst = VK_NULL_HANDLE; VkPhysicalDevice m_pd = VK_NULL_HANDLE; VkDevice m_dev = VK_NULL_HANDLE; VkQueue m_queue = VK_NULL_HANDLE;
    VkPhysicalDeviceMemoryProperties m_mem{}; uint32_t m_qfam = 0; float m_tsPeriod = 1.0f; bool m_timestamps = false;
    bool m_interlock = false; VkRenderPass m_rpass = VK_NULL_HANDLE; VkFramebuffer m_fb = VK_NULL_HANDLE;   // hardware rasterization
    VkCommandPool m_pool = VK_NULL_HANDLE; VkDescriptorSetLayout m_dsl = VK_NULL_HANDLE; VkPipelineLayout m_pl = VK_NULL_HANDLE; VkDescriptorPool m_dpool = VK_NULL_HANDLE;
    std::vector<VkPipeline> m_pipes; std::vector<Raw> m_bufs; Raw m_readback;
    Slot m_slots[kSlots]; uint32_t m_cur = 0;
    struct Async { Raw raw; size_t size = 0; uint64_t serial = 0; bool busy = false; };
    std::vector<Async> m_async; uint64_t m_serial = 0, m_doneSerial = 0;
    // has submission <serial> finished on the GPU? (optionally wait for it)
    bool done(uint64_t serial, bool wait)
    {
        if (serial <= m_doneSerial) return true;
        for (auto &sl : m_slots)
            if (!sl.recording && sl.serial == serial)
            {
                const VkResult r = wait ? vkWaitForFences_(m_dev, 1, &sl.fence, VK_TRUE, UINT64_MAX) : vkGetFenceStatus_(m_dev, sl.fence);
                if (r != VK_SUCCESS) return false;
                m_doneSerial = std::max(m_doneSerial, serial);
                return true;
            }
        return true;   // its slot was reused: begin() already waited for it
    }
    std::map<std::vector<VkBuffer>, VkDescriptorSet> m_sets;
    double m_doneMs = 0, m_doneTagMs = 0;

    Slot &cur() { return m_slots[m_cur]; }
    uint32_t memType(uint32_t bits, VkMemoryPropertyFlags want)
    {
        for (uint32_t i = 0; i < m_mem.memoryTypeCount; ++i) if ((bits & (1u << i)) && (m_mem.memoryTypes[i].propertyFlags & want) == want) return i;
        return ~0u;
    }
    bool makeRaw(Raw &r, size_t size, VkBufferUsageFlags usage, bool host)
    {
        VkBufferCreateInfo bci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO}; bci.size = std::max<size_t>(size, 16); bci.usage = usage; bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        if (vkCreateBuffer_(m_dev, &bci, nullptr, &r.buf) != VK_SUCCESS) return false;
        VkMemoryRequirements req{}; vkGetBufferMemoryRequirements_(m_dev, r.buf, &req);
        uint32_t t = host ? memType(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT) : ~0u;
        if (host && t == ~0u) t = memType(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        if (!host) t = memType(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        if (t == ~0u) { std::fprintf(stderr, "[ts2gs] Vulkan: no memory type\n"); return false; }
        VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO}; mai.allocationSize = req.size; mai.memoryTypeIndex = t;
        if (vkAllocateMemory_(m_dev, &mai, nullptr, &r.mem) != VK_SUCCESS) { std::fprintf(stderr, "[ts2gs] Vulkan: out of memory (%zu bytes)\n", size); return false; }
        vkBindBufferMemory_(m_dev, r.buf, r.mem, 0);
        r.size = size;
        if (host) vkMapMemory_(m_dev, r.mem, 0, VK_WHOLE_SIZE, 0, &r.map);
        return true;
    }
    void destroyRaw(Raw &r) { if (r.buf) vkDestroyBuffer_(m_dev, r.buf, nullptr); if (r.mem) vkFreeMemory_(m_dev, r.mem, nullptr); r = {}; }
    void ensure(uint32_t h, size_t size)
    {
        Raw &r = m_bufs[h];
        if (r.buf && r.size >= size) return;
        if (r.buf) cur().garbage.push_back(r);   // still used by recorded commands
        const size_t cap = r.buf ? std::max(size, r.size + r.size / 2) : std::max<size_t>(size, 16);
        Raw n;
        makeRaw(n, cap, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, false);
        r = n;
    }
    size_t stage(size_t size)
    {
        size = (size + 15) & ~size_t(15);
        if (size > kStaging) { std::fprintf(stderr, "[ts2gs] Vulkan: upload of %zu bytes too large\n", size); std::abort(); }
        if (cur().stUsed + size > kStaging) submit(false);
        const size_t a = cur().stUsed; cur().stUsed += size; return a;
    }
    // barriers only where a command depends on an earlier one (lazy): uploads back to back need none
    bool m_dirtyCompute = false, m_dirtyTransfer = false; std::vector<uint32_t> m_tWritten;
    void barrier()
    {
        m_dirtyCompute = m_dirtyTransfer = false; m_tWritten.clear();
        VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        mb.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
        mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
        const VkPipelineStageFlags st = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT | (m_interlock ? (VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT) : 0u);
        vkCmdPipelineBarrier_(cur().cb, st, st, 0, 1, &mb, 0, nullptr, 0, nullptr);
    }
    VkDescriptorSet descriptorSet(const uint32_t (&set)[17])
    {
        std::vector<VkBuffer> key(17);
        for (int i = 0; i < 17; ++i) key[i] = m_bufs[set[i]].buf;
        auto it = m_sets.find(key);
        if (it != m_sets.end()) return it->second;
        // drop sets that name a buffer which no longer exists (it grew): freed once the GPU is past them
        for (auto i = m_sets.begin(); i != m_sets.end();)
        {
            bool stale = false;
            for (VkBuffer b : i->first) { bool live = false; for (auto &r : m_bufs) if (r.buf == b) { live = true; break; } if (!live) { stale = true; break; } }
            if (stale) { cur().deadSets.push_back(i->second); i = m_sets.erase(i); } else ++i;
        }
        VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO}; ai.descriptorPool = m_dpool; ai.descriptorSetCount = 1; ai.pSetLayouts = &m_dsl;
        VkDescriptorSet ds = VK_NULL_HANDLE;
        if (vkAllocateDescriptorSets_(m_dev, &ai, &ds) != VK_SUCCESS) { std::fprintf(stderr, "[ts2gs] Vulkan: descriptor pool exhausted\n"); std::abort(); }
        VkDescriptorBufferInfo bi[17]; VkWriteDescriptorSet w[17];
        for (uint32_t i = 0; i < 17; ++i)
        {
            bi[i] = {key[i], 0, VK_WHOLE_SIZE};
            w[i] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, ds, i, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &bi[i], nullptr};
        }
        vkUpdateDescriptorSets_(m_dev, 17, w, 0, nullptr);
        m_sets[key] = ds;
        return ds;
    }
    void begin()
    {
        Slot &s = cur();
        vkWaitForFences_(m_dev, 1, &s.fence, VK_TRUE, UINT64_MAX);
        retire(s);
        vkResetFences_(m_dev, 1, &s.fence);
        vkResetCommandBuffer_(s.cb, 0);
        VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO}; bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        vkBeginCommandBuffer_(s.cb, &bi);
        if (s.qpool) vkCmdResetQueryPool_(s.cb, s.qpool, 0, kQueries);
        s.stUsed = 0; s.dispatches = 0; s.qUsed = 0; s.qTags.clear(); s.recording = true;
        barrier();   // earlier submissions' writes before this one's work (same queue, ordered, made visible)
    }
    // the GPU is past this slot: free what it held, read its timings
    void retire(Slot &s)
    {
        for (auto &r : s.garbage) destroyRaw(r);
        s.garbage.clear();
        if (!s.deadSets.empty()) { vkFreeDescriptorSets_(m_dev, m_dpool, uint32_t(s.deadSets.size()), s.deadSets.data()); s.deadSets.clear(); }
        if (s.qpool && s.qUsed)
        {
            std::vector<uint64_t> ts(s.qUsed);
            if (vkGetQueryPoolResults_(m_dev, s.qpool, 0, s.qUsed, ts.size() * 8, ts.data(), 8, VK_QUERY_RESULT_64_BIT) == VK_SUCCESS)
                for (uint32_t i = 0; i + 1 < s.qUsed; i += 2)
                {
                    const double ms = double(ts[i + 1] - ts[i]) * m_tsPeriod / 1e6;
                    m_doneMs += ms; if (s.qTags[i / 2]) m_doneTagMs += ms;
                }
            s.qUsed = 0;
        }
    }
    void submit(bool wait)
    {
        Slot &s = cur();
        if (!s.recording) return;
        vkEndCommandBuffer_(s.cb);
        VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO}; si.commandBufferCount = 1; si.pCommandBuffers = &s.cb;
        if (vkQueueSubmit_(m_queue, 1, &si, s.fence) != VK_SUCCESS) { std::fprintf(stderr, "[ts2gs] Vulkan: submit failed (device lost?)\n"); std::abort(); }
        s.recording = false; s.serial = ++m_serial;
        if (wait) { vkWaitForFences_(m_dev, 1, &s.fence, VK_TRUE, UINT64_MAX); retire(s); }
        m_cur = (m_cur + 1u) % kSlots;
        begin();
    }
};
} // namespace ts2gs
