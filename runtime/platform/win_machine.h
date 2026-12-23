// (SMRPG) The PC's real processor, for the log and for the setup: the game can't be set up on Windows on ARM yet (the
// game code generator does not survive the x64 emulation there, issue #27). Used by runtime/platform/windows.c and by
// the installer (tools/installer/installer.c).
#pragma once
#include <windows.h>
#include <string.h>

// The machine Windows itself runs on (IMAGE_FILE_MACHINE_*), also for this x64 program emulated on an ARM PC, where
// GetNativeSystemInfo still answers x64. 0: unknown, which is not ARM (a Windows without IsWow64Process2).
static inline unsigned short win_native_machine(void) {
    char test[8];  // (tests: SMRPG_TEST_NATIVE_MACHINE=arm64 or x64, a PC that is not this one)
    DWORD n = GetEnvironmentVariableA("SMRPG_TEST_NATIVE_MACHINE", test, sizeof test);
    if (n && n < sizeof test) {
        if (!_stricmp(test, "arm64")) return IMAGE_FILE_MACHINE_ARM64;
        if (!_stricmp(test, "x64")) return IMAGE_FILE_MACHINE_AMD64;
    }
    typedef BOOL(WINAPI * IsWow64Process2Fn)(HANDLE, USHORT *, USHORT *);
    HMODULE kernel = GetModuleHandleA("kernel32.dll");
    IsWow64Process2Fn is_wow = kernel ? (IsWow64Process2Fn)(void *)GetProcAddress(kernel, "IsWow64Process2") : NULL;
    USHORT process = 0, native = 0;
    return is_wow && is_wow(GetCurrentProcess(), &process, &native) ? native : 0;
}
