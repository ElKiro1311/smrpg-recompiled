API headers of NVIDIA's Streamline SDK 2.14.16 (MIT license: LICENSE.txt, also at the top of most files), only the
ones runtime/nvn/vulkan/vk_sl.cpp uses (DLSS, DLSS Frame Generation, Reflex and PC Latency, and sl_security.h, which
checks NVIDIA's signature on sl.interposer.dll). They include each other with relative paths.

At run time Streamline's signed DLLs are needed next to smrpg-recomp.exe. They have NVIDIA's own licenses (the NVIDIA
RTX SDKs license for DLSS and DLSS Frame Generation, the NVIDIA SDK license for Reflex), which is why they are not in
the repository; `make installer` copies them from the SDK's bin/x64 folder (STREAMLINE=<the SDK's folder>, by default
../sdk-nvidia/sl, next to this repository's folder) together with their license texts:
  sl.interposer.dll, sl.common.dll, sl.pcl.dll          (Streamline itself and PC latency markers)
  sl.dlss.dll, nvngx_dlss.dll                           (DLSS super resolution / DLAA)
  sl.dlss_g.dll, nvngx_dlssg.dll                        (DLSS Frame Generation)
  sl.reflex.dll, NvLowLatencyVk.dll                     (Reflex)
For a build run from build/, copy them next to build/smrpg-recomp.exe. Without them, or on a GPU that is not NVIDIA,
the menu's "NVIDIA DLSS" option says it is not available and the game draws as usual. LARECOMP_SL=0 turns Streamline
off on NVIDIA too.
