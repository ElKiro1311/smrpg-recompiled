"""The built .exe must not import any Vulkan 1.3 function from vulkan-1.dll.

A PC whose vulkan-1.dll stops at Vulkan 1.2 (AMD's last driver for the Radeon R9 200 / 300 series) closes the program
with 0xC0000139 before main if the .exe asks Windows for a Vulkan 1.3 function as it loads: no log, no message. The
Vulkan 1.3 functions are looked up when called instead (runtime/nvn/vulkan/vk13_win.c), so pick_device can explain
the problem in the crash dialog (runtime/crash_explain.c).

Checks the import table (and delay imports) of build/smrpg-recomp.exe against every Vulkan 1.3 core command. Fails if
the .exe has not been built (never skips).
"""
import struct
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
EXE = ROOT / 'build/smrpg-recomp.exe'

# Every core Vulkan 1.3 command (VK_API_VERSION_1_3 in vk.xml, api="vulkan"): feature VK_VERSION_1_3, 37 commands.
VK13 = {
    'vkCmdBeginRendering', 'vkCmdBlitImage2', 'vkCmdBindVertexBuffers2', 'vkCmdCopyBuffer2', 'vkCmdCopyBufferToImage2',
    'vkCmdCopyImage2', 'vkCmdCopyImageToBuffer2', 'vkCmdEndRendering', 'vkCmdPipelineBarrier2', 'vkCmdResetEvent2',
    'vkCmdResolveImage2', 'vkCmdSetCullMode', 'vkCmdSetDepthBiasEnable', 'vkCmdSetDepthBoundsTestEnable',
    'vkCmdSetDepthCompareOp', 'vkCmdSetDepthTestEnable', 'vkCmdSetDepthWriteEnable', 'vkCmdSetEvent2',
    'vkCmdSetFrontFace', 'vkCmdSetPrimitiveRestartEnable', 'vkCmdSetPrimitiveTopology', 'vkCmdSetRasterizerDiscardEnable',
    'vkCmdSetScissorWithCount', 'vkCmdSetStencilOp', 'vkCmdSetStencilTestEnable', 'vkCmdSetViewportWithCount',
    'vkCmdWaitEvents2', 'vkCmdWriteTimestamp2', 'vkCreatePrivateDataSlot', 'vkDestroyPrivateDataSlot', 'vkGetPrivateData',
    'vkGetDeviceBufferMemoryRequirements', 'vkGetDeviceImageMemoryRequirements',
    'vkGetDeviceImageSparseMemoryRequirements', 'vkGetPhysicalDeviceToolProperties', 'vkQueueSubmit2', 'vkSetPrivateData',
}


class PE:
    """Import and delay-import names of a PE file (no dependencies)."""

    def __init__(self, data):
        self.d = data
        pe = struct.unpack_from('<I', data, 0x3C)[0]
        if data[pe:pe + 4] != b'PE\0\0':
            raise ValueError('not a PE file')
        nsec, optsz = struct.unpack_from('<H', data, pe + 6)[0], struct.unpack_from('<H', data, pe + 20)[0]
        opt = pe + 24
        self.plus = struct.unpack_from('<H', data, opt)[0] == 0x20B
        nd = struct.unpack_from('<I', data, opt + (108 if self.plus else 92))[0]
        dd = opt + (112 if self.plus else 96)
        self.dirs = [struct.unpack_from('<II', data, dd + 8 * i) for i in range(nd)]
        self.secs = []
        s = opt + optsz
        for i in range(nsec):
            _, vsz, va, rsz, rptr = struct.unpack_from('<8sIIII', data, s + 40 * i)
            self.secs.append((va, max(vsz, rsz), rptr))

    def off(self, rva):
        for va, sz, rptr in self.secs:
            if va <= rva < va + sz:
                return rva - va + rptr
        return None

    def cstr(self, rva):
        o = self.off(rva)
        if o is None:
            return ''
        return self.d[o:self.d.index(b'\0', o)].decode('latin1')

    def thunks(self, rva):
        out, o, sz, flag = [], self.off(rva), (8 if self.plus else 4), (1 << (63 if self.plus else 31))
        if o is None:
            return out
        while o + sz <= len(self.d):
            v = struct.unpack_from('<Q' if self.plus else '<I', self.d, o)[0]
            if not v:
                break
            out.append('#%d' % (v & 0xFFFF) if v & flag else self.cstr((v & 0x7FFFFFFF) + 2))
            o += sz
        return out

    def imports(self):
        res = {}
        if len(self.dirs) <= 1 or not self.dirs[1][0]:
            return res
        o = self.off(self.dirs[1][0])
        while o is not None:
            ilt, _, _, name, iat = struct.unpack_from('<IIIII', self.d, o)
            if not name and not iat:
                break
            res.setdefault(self.cstr(name), []).extend(self.thunks(ilt or iat))
            o += 20
        return res

    def delay_imports(self):
        res = {}
        if len(self.dirs) <= 13 or not self.dirs[13][0]:
            return res
        o = self.off(self.dirs[13][0])
        while o is not None:
            _, name, _, _, intt = struct.unpack_from('<IIIII', self.d, o)
            if not name:
                break
            res.setdefault(self.cstr(name), []).extend(self.thunks(intt))
            o += 32
        return res


def main():
    if not EXE.is_file():
        print(f'FAIL  {EXE.relative_to(ROOT)} does not exist: build the .exe first (make build/smrpg-recomp.exe)')
        return 1
    pe = PE(EXE.read_bytes())
    vulkan = {}
    for table in (pe.imports(), pe.delay_imports()):
        for dll, names in table.items():
            if dll.lower() == 'vulkan-1.dll':
                vulkan.setdefault(dll, []).extend(names)
    names = [n for ns in vulkan.values() for n in ns]
    found = sorted(set(names) & VK13)
    if found:
        print(f'FAIL  {EXE.name} imports {len(found)} Vulkan 1.3 function(s) from vulkan-1.dll: '
              + ', '.join(found))
        print('      a PC whose vulkan-1.dll is Vulkan 1.2 closes the program with 0xC0000139 before main')
        return 1
    print(f'PASS: {EXE.name} imports {len(names)} function(s) from vulkan-1.dll and none of the {len(VK13)} '
          f'Vulkan 1.3 ones')
    return 0


if __name__ == '__main__':
    sys.exit(main())
