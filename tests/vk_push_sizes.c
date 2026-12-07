// What length() a compute shader sees for a storage buffer bound through a push descriptor set versus an ordinary
// set (tests/vk_push_sizes_test.py builds and runs it). Binding 0 gets a 256-byte range of floats (64 expected),
// binding 1 a 64-byte range of uints (16 expected). The shader is tests/vk_push_sizes.comp, compiled by the test into
// vk_push_sizes_spv.h (spv, spv_len). A third run pushes the set to the module runtime/spirv_ssbo_len.c rewrote, which
// takes its lengths from push constants holding the bound ranges, as the runtime's compute stages do on MoltenVK.
// Prints one line per kind of set; the exit status has bit 0 set when the ordinary set reads wrong lengths, bit 1 when
// the push set does and bit 2 when the rewritten module in a push set does. MoltenVK 1.4.2 sets bit 1: its push sets
// bind no buffer size table, the bug runtime/vk_pipeline.c push_fits works around.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan.h>
#include "vk_push_sizes_spv.h"
#include "spirv_ssbo_len.h"

#define CK(x) do { VkResult r_ = (x); if (r_) { printf("%s -> %d\n", #x, r_); exit(1); } } while (0)

int main(void) {
    const char *iext[] = {VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME, VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME};
    VkApplicationInfo app = {.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_3};
    VkInstanceCreateInfo ici = {.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app,
                                .flags = VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR, .enabledExtensionCount = 2,
                                .ppEnabledExtensionNames = iext};
    VkInstance inst; CK(vkCreateInstance(&ici, NULL, &inst));
    uint32_t n = 1; VkPhysicalDevice pd; vkEnumeratePhysicalDevices(inst, &n, &pd);
    float pri = 1; VkDeviceQueueCreateInfo q = {.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueCount = 1, .pQueuePriorities = &pri};
    const char *dext[] = {VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME, "VK_KHR_portability_subset"};
    VkDeviceCreateInfo dci = {.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .queueCreateInfoCount = 1, .pQueueCreateInfos = &q,
                              .enabledExtensionCount = 2, .ppEnabledExtensionNames = dext};
    VkDevice dev; CK(vkCreateDevice(pd, &dci, NULL, &dev));
    VkQueue queue; vkGetDeviceQueue(dev, 0, 0, &queue);
    PFN_vkCmdPushDescriptorSetKHR push = (PFN_vkCmdPushDescriptorSetKHR)vkGetDeviceProcAddr(dev, "vkCmdPushDescriptorSetKHR");

    VkBufferCreateInfo bci = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = 65536, .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT};
    VkBuffer buf; CK(vkCreateBuffer(dev, &bci, NULL, &buf));
    VkMemoryRequirements mr; vkGetBufferMemoryRequirements(dev, buf, &mr);
    VkPhysicalDeviceMemoryProperties mp; vkGetPhysicalDeviceMemoryProperties(pd, &mp);
    uint32_t mt = 0;
    for (; mt < mp.memoryTypeCount; mt++)
        if ((mr.memoryTypeBits >> mt & 1) && (mp.memoryTypes[mt].propertyFlags & (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) ==
            (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) break;
    VkMemoryAllocateInfo mai = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size, .memoryTypeIndex = mt};
    VkDeviceMemory mem; CK(vkAllocateMemory(dev, &mai, NULL, &mem)); CK(vkBindBufferMemory(dev, buf, mem, 0));
    uint32_t *map; CK(vkMapMemory(dev, mem, 0, VK_WHOLE_SIZE, 0, (void **)&map));

    VkShaderModuleCreateInfo smi = {.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = spv_len, .pCode = (const uint32_t *)spv};
    VkShaderModule sm; CK(vkCreateShaderModule(dev, &smi, NULL, &sm));
    uint64_t ln = 0; unsigned nlen = 0;
    uint32_t *lw = spirv_ssbo_len((const uint32_t *)spv, spv_len / 4, &ln, &nlen);
    if (!lw || nlen != 2) { printf("spirv_ssbo_len rewrote %u lengths (expected 2)\n", lw ? nlen : 0); return 4; }
    VkShaderModuleCreateInfo lmi = {.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = ln * 4, .pCode = lw};
    VkShaderModule lsm; CK(vkCreateShaderModule(dev, &lmi, NULL, &lsm));
    VkDescriptorSetLayoutBinding b[2] = {{0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT},
                                         {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT}};
    VkCommandPoolCreateInfo cpi = {.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT};
    VkCommandPool pool; CK(vkCreateCommandPool(dev, &cpi, NULL, &pool));
    VkCommandBufferAllocateInfo cai = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = pool, .commandBufferCount = 1};
    VkCommandBuffer cb; CK(vkAllocateCommandBuffers(dev, &cai, &cb));
    VkDescriptorPoolSize ps = {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 4};
    VkDescriptorPoolCreateInfo dpi = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = 2, .poolSizeCount = 1, .pPoolSizes = &ps};
    VkDescriptorPool dp; CK(vkCreateDescriptorPool(dev, &dpi, NULL, &dp));

    int bad = 0;
    for (int mode = 0; mode < 3; mode++) {   // 0: ordinary set, 1: push set, 2: push set, lengths from push constants
        VkDescriptorSetLayoutCreateInfo li = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 2, .pBindings = b,
                                              .flags = mode ? VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR : 0};
        VkDescriptorSetLayout dsl; CK(vkCreateDescriptorSetLayout(dev, &li, NULL, &dsl));
        VkPushConstantRange pcr = {VK_SHADER_STAGE_COMPUTE_BIT, 0, SPIRV_SSBO_LEN_BYTES};
        VkPipelineLayoutCreateInfo pli = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &dsl,
                                          .pushConstantRangeCount = mode == 2, .pPushConstantRanges = &pcr};
        VkPipelineLayout pl; CK(vkCreatePipelineLayout(dev, &pli, NULL, &pl));
        VkComputePipelineCreateInfo cpci = {.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, .layout = pl,
            .stage = {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT,
                      .module = mode == 2 ? lsm : sm, .pName = "main"}};
        VkPipeline pipe; CK(vkCreateComputePipelines(dev, VK_NULL_HANDLE, 1, &cpci, NULL, &pipe));
        VkDescriptorBufferInfo bi[2] = {{buf, 4096, 256}, {buf, 0, 64}};
        VkWriteDescriptorSet wr[2] = {{.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = 0, .descriptorCount = 1,
                                       .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &bi[0]},
                                      {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = 1, .descriptorCount = 1,
                                       .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &bi[1]}};
        memset(map, 0xab, 64);
        VkCommandBufferBeginInfo cbi = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        CK(vkBeginCommandBuffer(cb, &cbi));
        vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pipe);
        if (mode == 2) {
            uint32_t range[SPIRV_SSBO_LEN_SLOTS] = {256, 64};
            vkCmdPushConstants(cb, pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof range, range);
        }
        if (mode) push(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pl, 0, 2, wr);
        else {
            VkDescriptorSetAllocateInfo dai = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = dp,
                                               .descriptorSetCount = 1, .pSetLayouts = &dsl};
            VkDescriptorSet ds; CK(vkAllocateDescriptorSets(dev, &dai, &ds));
            wr[0].dstSet = wr[1].dstSet = ds;
            vkUpdateDescriptorSets(dev, 2, wr, 0, NULL);
            vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pl, 0, 1, &ds, 0, NULL);
        }
        vkCmdDispatch(cb, 1, 1, 1);
        CK(vkEndCommandBuffer(cb));
        VkSubmitInfo si = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cb};
        CK(vkQueueSubmit(queue, 1, &si, VK_NULL_HANDLE)); CK(vkQueueWaitIdle(queue));
        printf("%s set: length() of the 256-byte float range = %u (expected 64), of the 64-byte uint range = %u (expected 16)\n",
               mode == 2 ? "push, lengths from push constants," : mode ? "push    " : "ordinary", map[0], map[1]);
        if (map[0] != 64 || map[1] != 16) bad |= 1 << mode;
    }
    return bad;
}
