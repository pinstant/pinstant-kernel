// pgl_capture.c - dev-PC tool (see run_pgl_capture.sh): drive Mesa's v3dv on the
// v3d drm-shim (V3D_GPU_ID=42) through the fixed shader variants of "pgl", the
// kernel's small OpenGL 1.1 subset for GLQuake, so Mesa dumps the QPU code,
// uniform descriptions, shader records, texture/sampler state and per-draw CL
// packets a known-good driver uses for V3D 4.2. Based on ../tri.c.
//
// Pipelines (one render pass, one draw each, in this order):
//   0 TEX        texture(tex,uv)*col, depth LEQUAL + write, no blend
//   1 TEX_ATEST  same + discard if a <= 0.666,  depth LEQUAL + write, no blend
//   2 COLOR      col,                          depth LEQUAL + write, no blend
//   3 TEX_BLEND  TEX shaders, SRC_ALPHA/ONE_MINUS_SRC_ALPHA, depth LEQUAL, no write
// Colour RT: 320x240 B8G8R8A8_UNORM linear (stored as RGBA8 + R/B swap, like
// our kernel). Depth: D24_UNORM_S8_UINT, cleared to 1.0, not stored.
// Texture: 64x64 R8G8B8A8_UNORM optimal tiling, full mip chain (7 levels),
// sampler linear min/mag, mipmap nearest, repeat.
// Vertex layout: one binding, stride 40: pos vec4 @0, uv vec2 @16, col vec4 @24.
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "pgl_tex_vert.h"
#include "pgl_color_vert.h"
#include "pgl_tex_frag.h"
#include "pgl_tex_atest_frag.h"
#include "pgl_color_frag.h"

#define W 320
#define H 240
#define TEX 64
#define TEX_LEVELS 7
#define CK(x) do { VkResult r_ = (x); if (r_ != VK_SUCCESS) { fprintf(stderr, "%s failed %d (line %d)\n", #x, r_, __LINE__); exit(1); } } while (0)

static PFN_vkGetInstanceProcAddr gipa;
static VkInstance inst;
static VkDevice dev;
#define IF(name) PFN_##name name = (PFN_##name)gipa(inst, #name)
#define DF(name) PFN_##name name = (PFN_##name)gdpa(dev, #name)

static uint32_t find_mem(const VkPhysicalDeviceMemoryProperties *mp, uint32_t bits, VkMemoryPropertyFlags want)
{
    for (uint32_t i = 0; i < mp->memoryTypeCount; i++)
        if ((bits & (1u << i)) && (mp->memoryTypes[i].propertyFlags & want) == want) return i;
    return 0;
}

int main(int argc, char **argv)
{
    void *lib = dlopen(argc > 1 ? argv[1] : "libvulkan_broadcom.so", RTLD_NOW);
    if (!lib) { fprintf(stderr, "dlopen: %s\n", dlerror()); return 1; }
    gipa = (PFN_vkGetInstanceProcAddr)dlsym(lib, "vk_icdGetInstanceProcAddr");
    PFN_vkCreateInstance vkCreateInstance = (PFN_vkCreateInstance)gipa(NULL, "vkCreateInstance");
    VkApplicationInfo ai = { VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_0 };
    VkInstanceCreateInfo ici = { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &ai };
    CK(vkCreateInstance(&ici, NULL, &inst));
    IF(vkEnumeratePhysicalDevices); IF(vkGetPhysicalDeviceMemoryProperties); IF(vkCreateDevice);
    IF(vkGetDeviceProcAddr); IF(vkGetPhysicalDeviceProperties);
    PFN_vkGetDeviceProcAddr gdpa = vkGetDeviceProcAddr;
    uint32_t n = 1; VkPhysicalDevice pd;
    CK(vkEnumeratePhysicalDevices(inst, &n, &pd));
    VkPhysicalDeviceProperties pp; vkGetPhysicalDeviceProperties(pd, &pp);
    fprintf(stderr, "device: %s\n", pp.deviceName);
    float prio = 1;
    VkDeviceQueueCreateInfo qci = { VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueFamilyIndex = 0, .queueCount = 1, .pQueuePriorities = &prio };
    VkDeviceCreateInfo dci = { VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .queueCreateInfoCount = 1, .pQueueCreateInfos = &qci };
    CK(vkCreateDevice(pd, &dci, NULL, &dev));
    DF(vkGetDeviceQueue); DF(vkCreateImage); DF(vkGetImageMemoryRequirements); DF(vkAllocateMemory);
    DF(vkBindImageMemory); DF(vkCreateImageView); DF(vkCreateRenderPass); DF(vkCreateFramebuffer);
    DF(vkCreateShaderModule); DF(vkCreatePipelineLayout); DF(vkCreateGraphicsPipelines);
    DF(vkCreateBuffer); DF(vkGetBufferMemoryRequirements); DF(vkBindBufferMemory); DF(vkMapMemory);
    DF(vkCreateCommandPool); DF(vkAllocateCommandBuffers); DF(vkBeginCommandBuffer); DF(vkCmdBeginRenderPass);
    DF(vkCmdBindPipeline); DF(vkCmdBindVertexBuffers); DF(vkCmdDraw); DF(vkCmdEndRenderPass);
    DF(vkEndCommandBuffer); DF(vkQueueSubmit); DF(vkQueueWaitIdle);
    DF(vkCreateSampler); DF(vkCreateDescriptorSetLayout); DF(vkCreateDescriptorPool);
    DF(vkAllocateDescriptorSets); DF(vkUpdateDescriptorSets); DF(vkCmdBindDescriptorSets);
    VkQueue q; vkGetDeviceQueue(dev, 0, 0, &q);
    VkPhysicalDeviceMemoryProperties mp; vkGetPhysicalDeviceMemoryProperties(pd, &mp);
    VkMemoryRequirements mr;

    // --- colour target: linear B8G8R8A8 (raster store, like tri.c / our kernel) ---
    fprintf(stderr, "== colour image\n");
    VkImageCreateInfo imci = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D,
        .format = VK_FORMAT_B8G8R8A8_UNORM, .extent = { W, H, 1 }, .mipLevels = 1, .arrayLayers = 1,
        .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_LINEAR,
        .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED };
    VkImage img; CK(vkCreateImage(dev, &imci, NULL, &img));
    vkGetImageMemoryRequirements(dev, img, &mr);
    VkMemoryAllocateInfo mai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size,
        .memoryTypeIndex = find_mem(&mp, mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) };
    VkDeviceMemory imem; CK(vkAllocateMemory(dev, &mai, NULL, &imem)); CK(vkBindImageMemory(dev, img, imem, 0));
    VkImageViewCreateInfo ivci = { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = img, .viewType = VK_IMAGE_VIEW_TYPE_2D,
        .format = imci.format, .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
    VkImageView iv; CK(vkCreateImageView(dev, &ivci, NULL, &iv));

    // --- depth/stencil: D24S8 optimal ---
    fprintf(stderr, "== depth image\n");
    VkImageCreateInfo dsci = imci;
    dsci.format = VK_FORMAT_D24_UNORM_S8_UINT; dsci.tiling = VK_IMAGE_TILING_OPTIMAL;
    dsci.usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
    VkImage dimg; CK(vkCreateImage(dev, &dsci, NULL, &dimg));
    vkGetImageMemoryRequirements(dev, dimg, &mr);
    mai.allocationSize = mr.size; mai.memoryTypeIndex = find_mem(&mp, mr.memoryTypeBits, 0);
    VkDeviceMemory dmem; CK(vkAllocateMemory(dev, &mai, NULL, &dmem)); CK(vkBindImageMemory(dev, dimg, dmem, 0));
    VkImageViewCreateInfo dvci = { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = dimg, .viewType = VK_IMAGE_VIEW_TYPE_2D,
        .format = dsci.format, .subresourceRange = { VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT, 0, 1, 0, 1 } };
    VkImageView dv; CK(vkCreateImageView(dev, &dvci, NULL, &dv));

    // --- texture: 64x64 RGBA8 optimal, full mip chain (contents irrelevant) ---
    fprintf(stderr, "== texture image\n");
    VkImageCreateInfo tci = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D,
        .format = VK_FORMAT_R8G8B8A8_UNORM, .extent = { TEX, TEX, 1 }, .mipLevels = TEX_LEVELS, .arrayLayers = 1,
        .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL,
        .usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED };
    VkImage timg; CK(vkCreateImage(dev, &tci, NULL, &timg));
    vkGetImageMemoryRequirements(dev, timg, &mr);
    fprintf(stderr, "texture: size %llu alignment %llu\n", (unsigned long long)mr.size, (unsigned long long)mr.alignment);
    mai.allocationSize = mr.size; mai.memoryTypeIndex = find_mem(&mp, mr.memoryTypeBits, 0);
    VkDeviceMemory tmem; CK(vkAllocateMemory(dev, &mai, NULL, &tmem)); CK(vkBindImageMemory(dev, timg, tmem, 0));
    VkImageViewCreateInfo tvci = { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = timg, .viewType = VK_IMAGE_VIEW_TYPE_2D,
        .format = tci.format, .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, TEX_LEVELS, 0, 1 } };
    VkImageView tv; CK(vkCreateImageView(dev, &tvci, NULL, &tv));
    fprintf(stderr, "== sampler\n");
    VkSamplerCreateInfo sci = { VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO, .magFilter = VK_FILTER_LINEAR, .minFilter = VK_FILTER_LINEAR,
        .mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST, .addressModeU = VK_SAMPLER_ADDRESS_MODE_REPEAT,
        .addressModeV = VK_SAMPLER_ADDRESS_MODE_REPEAT, .addressModeW = VK_SAMPLER_ADDRESS_MODE_REPEAT,
        .minLod = 0.0f, .maxLod = VK_LOD_CLAMP_NONE, .borderColor = VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK };
    VkSampler smp; CK(vkCreateSampler(dev, &sci, NULL, &smp));

    // --- descriptor set: set 0 binding 0 combined image sampler (FS) ---
    VkDescriptorSetLayoutBinding dslb = { 0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL };
    VkDescriptorSetLayoutCreateInfo dslci = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 1, .pBindings = &dslb };
    VkDescriptorSetLayout dsl; CK(vkCreateDescriptorSetLayout(dev, &dslci, NULL, &dsl));
    VkDescriptorPoolSize dps = { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1 };
    VkDescriptorPoolCreateInfo dpci = { VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = 1, .poolSizeCount = 1, .pPoolSizes = &dps };
    VkDescriptorPool dpool; CK(vkCreateDescriptorPool(dev, &dpci, NULL, &dpool));
    VkDescriptorSetAllocateInfo dsai = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = dpool, .descriptorSetCount = 1, .pSetLayouts = &dsl };
    VkDescriptorSet ds; CK(vkAllocateDescriptorSets(dev, &dsai, &ds));
    VkDescriptorImageInfo dii = { smp, tv, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
    VkWriteDescriptorSet wds = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = ds, .dstBinding = 0, .descriptorCount = 1,
        .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &dii };
    vkUpdateDescriptorSets(dev, 1, &wds, 0, NULL);

    // --- render pass: colour clear+store, depth clear, not stored ---
    VkAttachmentDescription ad[2] = {
        { 0, imci.format, VK_SAMPLE_COUNT_1_BIT, VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_STORE_OP_STORE,
          VK_ATTACHMENT_LOAD_OP_DONT_CARE, VK_ATTACHMENT_STORE_OP_DONT_CARE, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL },
        { 0, dsci.format, VK_SAMPLE_COUNT_1_BIT, VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_STORE_OP_DONT_CARE,
          VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_STORE_OP_DONT_CARE, VK_IMAGE_LAYOUT_UNDEFINED,
          VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL } };
    VkAttachmentReference ar = { 0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
    VkAttachmentReference dr = { 1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL };
    VkSubpassDescription sd = { 0, VK_PIPELINE_BIND_POINT_GRAPHICS, .colorAttachmentCount = 1, .pColorAttachments = &ar,
        .pDepthStencilAttachment = &dr };
    VkRenderPassCreateInfo rpci = { VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO, .attachmentCount = 2, .pAttachments = ad,
        .subpassCount = 1, .pSubpasses = &sd };
    VkRenderPass rp; CK(vkCreateRenderPass(dev, &rpci, NULL, &rp));
    VkImageView fbv[2] = { iv, dv };
    VkFramebufferCreateInfo fbci = { VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO, .renderPass = rp, .attachmentCount = 2,
        .pAttachments = fbv, .width = W, .height = H, .layers = 1 };
    VkFramebuffer fbo; CK(vkCreateFramebuffer(dev, &fbci, NULL, &fbo));

    // --- shaders ---
    VkShaderModule m_tvs, m_cvs, m_tfs, m_afs, m_cfs;
    VkShaderModuleCreateInfo smci = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO };
#define MOD(var, arr) smci.codeSize = sizeof(arr); smci.pCode = arr; CK(vkCreateShaderModule(dev, &smci, NULL, &var))
    MOD(m_tvs, pgl_tex_vert); MOD(m_cvs, pgl_color_vert);
    MOD(m_tfs, pgl_tex_frag); MOD(m_afs, pgl_tex_atest_frag); MOD(m_cfs, pgl_color_frag);

    // --- fixed state shared by all pipelines ---
    VkVertexInputBindingDescription vb = { 0, 40, VK_VERTEX_INPUT_RATE_VERTEX };
    VkVertexInputAttributeDescription va[3] = {
        { 0, 0, VK_FORMAT_R32G32B32A32_SFLOAT, 0 },
        { 1, 0, VK_FORMAT_R32G32_SFLOAT, 16 },
        { 2, 0, VK_FORMAT_R32G32B32A32_SFLOAT, 24 } };
    VkPipelineVertexInputStateCreateInfo vi = { VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
        .vertexBindingDescriptionCount = 1, .pVertexBindingDescriptions = &vb, .vertexAttributeDescriptionCount = 3, .pVertexAttributeDescriptions = va };
    VkPipelineInputAssemblyStateCreateInfo ia = { VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST };
    VkViewport vp = { 0, 0, W, H, 0, 1 }; VkRect2D sc = { { 0, 0 }, { W, H } };
    VkPipelineViewportStateCreateInfo vps = { VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, .viewportCount = 1, .pViewports = &vp, .scissorCount = 1, .pScissors = &sc };
    VkPipelineRasterizationStateCreateInfo rs = { VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, .polygonMode = VK_POLYGON_MODE_FILL,
        .cullMode = VK_CULL_MODE_NONE, .frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE, .lineWidth = 1 };
    VkPipelineMultisampleStateCreateInfo ms = { VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT };
    VkPipelineDepthStencilStateCreateInfo dss = { VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO,
        .depthTestEnable = VK_TRUE, .depthWriteEnable = VK_TRUE, .depthCompareOp = VK_COMPARE_OP_LESS_OR_EQUAL,
        .minDepthBounds = 0, .maxDepthBounds = 1 };
    VkPipelineDepthStencilStateCreateInfo dss_nowrite = dss; dss_nowrite.depthWriteEnable = VK_FALSE;
    VkPipelineColorBlendAttachmentState cba = { .colorWriteMask = 0xf };
    VkPipelineColorBlendAttachmentState cba_blend = { .blendEnable = VK_TRUE,
        .srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA, .dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
        .colorBlendOp = VK_BLEND_OP_ADD,
        .srcAlphaBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA, .dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
        .alphaBlendOp = VK_BLEND_OP_ADD, .colorWriteMask = 0xf };
    VkPipelineColorBlendStateCreateInfo cb = { VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, .attachmentCount = 1, .pAttachments = &cba };
    VkPipelineColorBlendStateCreateInfo cb_blend = cb; cb_blend.pAttachments = &cba_blend;
    VkPipelineLayoutCreateInfo plci = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &dsl };
    VkPipelineLayout pl; CK(vkCreatePipelineLayout(dev, &plci, NULL, &pl));

    static const char *names[4] = { "TEX", "TEX_ATEST", "COLOR", "TEX_BLEND" };
    VkShaderModule vsm[4] = { m_tvs, m_tvs, m_cvs, m_tvs };
    VkShaderModule fsm[4] = { m_tfs, m_afs, m_cfs, m_tfs };
    VkPipeline pipe[4];
    for (int i = 0; i < 4; i++) {
        VkPipelineShaderStageCreateInfo st[2] = {
            { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = vsm[i], .pName = "main" },
            { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .module = fsm[i], .pName = "main" } };
        VkGraphicsPipelineCreateInfo gp = { VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .stageCount = 2, .pStages = st,
            .pVertexInputState = &vi, .pInputAssemblyState = &ia, .pViewportState = &vps, .pRasterizationState = &rs,
            .pMultisampleState = &ms, .pDepthStencilState = i == 3 ? &dss_nowrite : &dss,
            .pColorBlendState = i == 3 ? &cb_blend : &cb, .layout = pl, .renderPass = rp };
        fprintf(stderr, "PGL PIPELINE_BEGIN %d %s\n", i, names[i]);
        CK(vkCreateGraphicsPipelines(dev, VK_NULL_HANDLE, 1, &gp, NULL, &pipe[i]));
        fprintf(stderr, "PGL PIPELINE_END %d %s\n", i, names[i]);
    }

    // --- vertex buffer: one triangle per draw, 10 floats per vertex ---
    float verts[4][3][10];
    for (int d = 0; d < 4; d++)
        for (int v = 0; v < 3; v++) {
            static const float xy[3][2] = { { 0.0f, -0.8f }, { 0.8f, 0.8f }, { -0.8f, 0.8f } };
            static const float uv[3][2] = { { 0.5f, 0.0f }, { 1.0f, 1.0f }, { 0.0f, 1.0f } };
            float *p = verts[d][v];
            p[0] = xy[v][0] * (1.0f - 0.2f * d); p[1] = xy[v][1] * (1.0f - 0.2f * d);
            p[2] = 0.5f - 0.1f * d; p[3] = 1.0f;
            p[4] = uv[v][0]; p[5] = uv[v][1];
            p[6] = v == 0; p[7] = v == 1; p[8] = v == 2; p[9] = 0.75f;
        }
    VkBufferCreateInfo bci = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = sizeof(verts), .usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT };
    VkBuffer vbuf; CK(vkCreateBuffer(dev, &bci, NULL, &vbuf));
    vkGetBufferMemoryRequirements(dev, vbuf, &mr);
    mai.allocationSize = mr.size; mai.memoryTypeIndex = find_mem(&mp, mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT);
    VkDeviceMemory bmem; CK(vkAllocateMemory(dev, &mai, NULL, &bmem)); CK(vkBindBufferMemory(dev, vbuf, bmem, 0));
    void *p; CK(vkMapMemory(dev, bmem, 0, sizeof(verts), 0, &p)); memcpy(p, verts, sizeof(verts));

    // --- record: one render pass, one draw per pipeline ---
    VkCommandPoolCreateInfo cpci = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .queueFamilyIndex = 0 };
    VkCommandPool cp; CK(vkCreateCommandPool(dev, &cpci, NULL, &cp));
    VkCommandBufferAllocateInfo cbai = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = cp, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1 };
    VkCommandBuffer cmd; CK(vkAllocateCommandBuffers(dev, &cbai, &cmd));
    VkCommandBufferBeginInfo cbbi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    fprintf(stderr, "== record\n");
    CK(vkBeginCommandBuffer(cmd, &cbbi));
    VkClearValue cv[2] = { { .color = { .float32 = { 0.06f, 0.05f, 0.10f, 1.0f } } },
                           { .depthStencil = { 1.0f, 0 } } };
    VkRenderPassBeginInfo rpbi = { VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, .renderPass = rp, .framebuffer = fbo,
        .renderArea = { { 0, 0 }, { W, H } }, .clearValueCount = 2, .pClearValues = cv };
    vkCmdBeginRenderPass(cmd, &rpbi, VK_SUBPASS_CONTENTS_INLINE);
    VkDeviceSize off = 0; vkCmdBindVertexBuffers(cmd, 0, 1, &vbuf, &off);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pl, 0, 1, &ds, 0, NULL);
    for (int i = 0; i < 4; i++) {
        fprintf(stderr, "PGL DRAW_BEGIN %d %s\n", i, names[i]);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe[i]);
        vkCmdDraw(cmd, 3, 1, 3 * i, 0);
        fprintf(stderr, "PGL DRAW_END %d %s\n", i, names[i]);
    }
    vkCmdEndRenderPass(cmd);
    CK(vkEndCommandBuffer(cmd));
    VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cmd };
    fprintf(stderr, "== submit\n");
    CK(vkQueueSubmit(q, 1, &si, VK_NULL_HANDLE));
    CK(vkQueueWaitIdle(q));
    fprintf(stderr, "submitted\n");
    return 0;
}
