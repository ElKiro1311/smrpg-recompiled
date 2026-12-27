// (SMRPG) Windows: the Vulkan 1.3 functions, looked up when first called instead of imported from vulkan-1.dll.
// Imported, a PC whose vulkan-1.dll is older (AMD's last driver for the Radeon R9 200 / 300 series offers Vulkan 1.2)
// couldn't even start the program: 0xC0000139 before main, with no log and no message. Now it starts, and pick_device
// (device.c) says what is missing. None of these is called before pick_device has found a Vulkan 1.3 GPU.
// A new Vulkan 1.3 function used anywhere has to be added here (check: the .exe's import table).
#ifdef _WIN32
#include <windows.h>
#include <vulkan/vulkan.h>

#define LOOK_UP(name)                                                                                           \
    static PFN_##name f;                                                                                        \
    if (!f) f = (PFN_##name)(void *)GetProcAddress(GetModuleHandleA("vulkan-1.dll"), #name)

#define VOID_FN(name, params, args) \
    VKAPI_ATTR void VKAPI_CALL name params { LOOK_UP(name); f args; }

VOID_FN(vkCmdBeginRendering, (VkCommandBuffer c, const VkRenderingInfo *i), (c, i))
VOID_FN(vkCmdEndRendering, (VkCommandBuffer c), (c))
VOID_FN(vkCmdPipelineBarrier2, (VkCommandBuffer c, const VkDependencyInfo *i), (c, i))
VOID_FN(vkCmdSetCullMode, (VkCommandBuffer c, VkCullModeFlags m), (c, m))
VOID_FN(vkCmdSetDepthBiasEnable, (VkCommandBuffer c, VkBool32 v), (c, v))
VOID_FN(vkCmdSetDepthCompareOp, (VkCommandBuffer c, VkCompareOp o), (c, o))
VOID_FN(vkCmdSetDepthTestEnable, (VkCommandBuffer c, VkBool32 v), (c, v))
VOID_FN(vkCmdSetDepthWriteEnable, (VkCommandBuffer c, VkBool32 v), (c, v))
VOID_FN(vkCmdSetFrontFace, (VkCommandBuffer c, VkFrontFace v), (c, v))
VOID_FN(vkCmdSetPrimitiveRestartEnable, (VkCommandBuffer c, VkBool32 v), (c, v))
VOID_FN(vkCmdSetPrimitiveTopology, (VkCommandBuffer c, VkPrimitiveTopology t), (c, t))
VOID_FN(vkCmdSetStencilOp,
        (VkCommandBuffer c, VkStencilFaceFlags m, VkStencilOp fail, VkStencilOp pass, VkStencilOp zfail, VkCompareOp o),
        (c, m, fail, pass, zfail, o))
VOID_FN(vkCmdSetStencilTestEnable, (VkCommandBuffer c, VkBool32 v), (c, v))
VOID_FN(vkCmdWriteTimestamp2, (VkCommandBuffer c, VkPipelineStageFlags2 s, VkQueryPool p, uint32_t q), (c, s, p, q))
VOID_FN(vkGetDeviceBufferMemoryRequirements,
        (VkDevice d, const VkDeviceBufferMemoryRequirements *i, VkMemoryRequirements2 *r), (d, i, r))
VOID_FN(vkGetDeviceImageMemoryRequirements,
        (VkDevice d, const VkDeviceImageMemoryRequirements *i, VkMemoryRequirements2 *r), (d, i, r))

VKAPI_ATTR VkResult VKAPI_CALL vkQueueSubmit2(VkQueue q, uint32_t n, const VkSubmitInfo2 *s, VkFence fence) {
    LOOK_UP(vkQueueSubmit2);
    return f(q, n, s, fence);
}
#endif
