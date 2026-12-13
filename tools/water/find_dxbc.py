# Copyright 2026  Aemony. Licensed under the MIT License (see LICENSE).

"""Find DXBC shader blobs in a process by Special K's CRC32C (seed 0) and save them."""
import ctypes, ctypes.wintypes as wt, struct, sys, os

pid = int(sys.argv[1])
wanted = {int(x, 16) for x in sys.argv[2].split(',')}
outdir = sys.argv[3]

# CRC32C table
POLY = 0x82F63B78
T = []
for i in range(256):
    c = i
    for _ in range(8):
        c = (c >> 1) ^ POLY if c & 1 else c >> 1
    T.append(c)

def crc32c(data, crc=0):
    crc ^= 0xFFFFFFFF
    for b in data:
        crc = T[(crc ^ b) & 0xFF] ^ (crc >> 8)
    return crc ^ 0xFFFFFFFF

k32 = ctypes.WinDLL('kernel32', use_last_error=True)
PROCESS_QUERY_INFORMATION, PROCESS_VM_READ = 0x400, 0x10
h = k32.OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ, False, pid)
if not h:
    sys.exit(f"OpenProcess failed {ctypes.get_last_error()}")

class MBI(ctypes.Structure):
    _fields_ = [("BaseAddress", ctypes.c_void_p), ("AllocationBase", ctypes.c_void_p),
                ("AllocationProtect", wt.DWORD), ("PartitionId", wt.WORD),
                ("RegionSize", ctypes.c_size_t), ("State", wt.DWORD),
                ("Protect", wt.DWORD), ("Type", wt.DWORD)]

k32.VirtualQueryEx.argtypes = [wt.HANDLE, ctypes.c_void_p, ctypes.POINTER(MBI), ctypes.c_size_t]
k32.ReadProcessMemory.argtypes = [wt.HANDLE, ctypes.c_void_p, ctypes.c_void_p, ctypes.c_size_t, ctypes.POINTER(ctypes.c_size_t)]

addr, found, seen = 0, {}, 0
mbi = MBI()
while k32.VirtualQueryEx(h, ctypes.c_void_p(addr), ctypes.byref(mbi), ctypes.sizeof(mbi)):
    base, size = mbi.BaseAddress or 0, mbi.RegionSize
    readable = mbi.State == 0x1000 and not (mbi.Protect & 0x101) and (mbi.Protect & 0xEE)
    if readable and size < (1 << 31):
        buf = ctypes.create_string_buffer(size)
        n = ctypes.c_size_t()
        if k32.ReadProcessMemory(h, ctypes.c_void_p(base), buf, size, ctypes.byref(n)):
            data = buf.raw[:n.value]
            i = data.find(b'DXBC')
            while i != -1:
                if i + 32 <= len(data):
                    total = struct.unpack_from('<I', data, i + 24)[0]
                    if 32 < total < 4 << 20 and i + total <= len(data):
                        seen += 1
                        blob = data[i:i + total]
                        c = crc32c(blob)
                        if c in wanted and c not in found:
                            found[c] = blob
                            path = os.path.join(outdir, f"{c:08x}.cso")
                            open(path, 'wb').write(blob)
                            print(f"found {c:08x} at {base + i:#x} size {total}")
                i = data.find(b'DXBC', i + 4)
    addr = base + size
    if addr >= 0x7FFFFFFFFFFF:
        break

print(f"DXBC blobs checked: {seen}; missing: {[f'{w:08x}' for w in wanted - set(found)]}")
