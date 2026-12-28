# Vulkan per-GPU defaults

Some Vulkan settings are on by default only for certain GPUs or drivers, because they were measured or needed there.
Each default was tested on one driver, so other drivers with the same vendor get it untested. If a report comes from
one of these GPUs and looks like a rendering or speed bug, turn the default off with its switch (an environment
variable, `=0` off, `=1` on) and see if the problem goes away. The log names each choice and whether it came from the
switch or the default for that GPU (`[vk] ...` lines near the start).

The defaults are set in `runtime/nvn/vulkan/exec.c` (`vk_exec_init` and nearby) and `runtime/nvn/vulkan/device.c`.

Vendor IDs: 0x13B5 Arm (Mali), 0x5143 Qualcomm (Adreno), 0x8086 Intel, 0x1002 AMD, 0x10DE NVIDIA.

| Default | Where it's on | Tested on | Added | Switch |
|---|---|---|---|---|
| Structured shaders (static branch stacks, no jump loop) | Mali, Adreno | PanVK (RK3588), Turnip | #562 | `LARECOMP_VK_STRUCTURE` |
| c1 inlined, hot constant buffer words as push constants | Mali, Adreno | PanVK; Turnip (Adreno 643) | #563, #579 | `LARECOMP_VK_PUSH_CB`, `LARECOMP_VK_INLINE_C1` |
| Split pass barriers | Mali | PanVK | | `LARECOMP_VK_SPLIT_BARRIER` |
| Branch stacks as variables instead of arrays | Intel | | #462 | `LARECOMP_VK_STACK_ARRAYS=1` gives arrays |
| Placeholder colour attachment for depth-only passes | Intel | UHD 630 on Windows (a driver crash without it, #8, #46) | | `LARECOMP_VK_PLACEHOLDER_COLOR` |
| Guest heap as driver memory; with a smaller system memory heap, lazy chunks instead | RADV, with a cached system memory heap of 5376 MB or more | The block: PanVK (Mali-G610), RADV. The 5376 MB limit: not tested on Linux (one player ran chunks on an RX 550 with both switches set, #37) | #564, #483, #37 | `LARECOMP_VK_HEAP_DMABUF`, `LARECOMP_VK_GMEM_LAZY` |
| Upload ring in system memory (not the BAR window) | NVIDIA | RTX 4060 Laptop, 566.07 (18-40 FPS to 60 outside Mushroom Castle) | | `LARECOMP_VK_RING_SYSMEM` |
| NVIDIA Streamline: the instance, device, surface and swapchain through its proxies; DLSS, DLSS Frame Generation and Reflex (`vk_sl.cpp`) | NVIDIA, with its signed DLLs next to the executable (not in the public releases: NVIDIA's licenses) | RTX 4060 Laptop, with a build that had the DLLs: DLSS, DLSS Frame Generation (on screen, no trail) and Reflex | | `LARECOMP_SL=0` turns it off |
| Extended dynamic state enabled as a feature (the states are core already): RADV in Mesa 26.3.0-26.3.1 crashes in the first draw without it (Mesa issue 16948) | every driver with `VK_EXT_extended_dynamic_state` | RADV, Mesa 26.3.1 (ROG Ally, Bazzite) | #7 | `LARECOMP_VK_EDS` |
| Quad operations for a SHFL inside a quad (the game's hand-made derivatives): helper invocations are only sure to take part in quad operations, and an AMD shuffle reading a helper lane is undefined (black specks along edges on GCN, #23; a light vertical stripe through each character's shadow in the field on an RX 6750 XT, #29, reported, not tested here) | AMD: vendor 0x1002 with quad operations in fragment shaders (GCN subgroups only 64 wide, RDNA 32-64) | Not on GCN (reported on an RX 580); on an RX 9070 XT forcing it on or off gives the same picture | #23, #29 | `LARECOMP_VK_QUAD_SHFL` |
| Shader memory through copies (no heap import) | drivers without `VK_EXT_external_memory_host` | PanVK | #556 | none (automatic) |

Notes:

- The Adreno defaults were measured on Turnip (Mesa) only. Qualcomm's own Windows and Android drivers are untested.
  Signs to watch for there: wrong lighting or colours, black or flickering objects, a crash while building
  pipelines. Try `LARECOMP_VK_PUSH_CB=0` first.
- The shader and pipeline caches key on the shader text, so switching a shader default rebuilds those shaders once.

## Adding a default

Key it by vendor ID (or driver ID when one vendor has several drivers), give it a `LARECOMP_VK_*` switch that works
both ways, log the choice, say in a comment which driver it was measured on, and add a row here.
