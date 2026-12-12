"""Census of every live object's ODF name in the running game (no filter)."""
import ctypes
import ctypes.wintypes as wt
import subprocess
from collections import Counter

k32 = ctypes.WinDLL('kernel32.dll', use_last_error=True)
psapi = ctypes.WinDLL('psapi.dll', use_last_error=True)
k32.OpenProcess.restype = wt.HANDLE
k32.OpenProcess.argtypes = [wt.DWORD, wt.BOOL, wt.DWORD]
k32.ReadProcessMemory.argtypes = [wt.HANDLE, ctypes.c_void_p, ctypes.c_void_p,
                                  ctypes.c_size_t, ctypes.POINTER(ctypes.c_size_t)]
k32.ReadProcessMemory.restype = wt.BOOL
psapi.EnumProcessModules.argtypes = [wt.HANDLE, ctypes.POINTER(wt.HMODULE), wt.DWORD,
                                     ctypes.POINTER(wt.DWORD)]
psapi.GetModuleBaseNameW.argtypes = [wt.HANDLE, wt.HMODULE, wt.LPWSTR, wt.DWORD]
psapi.GetModuleBaseNameW.restype = wt.DWORD

ARENA, SLOT, SLOTS = 0x0260DB20, 0x400, 4096


def main():
    out = subprocess.run(['tasklist', '/FO', 'CSV', '/FI', 'IMAGENAME eq battlezone98redux.exe'],
                         capture_output=True, text=True).stdout
    pid = None
    for line in out.splitlines()[1:]:
        if 'battlezone98redux' in line:
            pid = int(line.split('","')[1])
            break
    if not pid:
        print("game not running")
        return
    h = k32.OpenProcess(0x0410, False, pid)
    mods = (wt.HMODULE * 1024)()
    need = wt.DWORD()
    psapi.EnumProcessModules(h, mods, ctypes.sizeof(mods), ctypes.byref(need))
    exe_base = 0
    for i in range(need.value // ctypes.sizeof(wt.HMODULE)):
        buf = ctypes.create_unicode_buffer(260)
        psapi.GetModuleBaseNameW(h, mods[i], buf, 260)
        if buf.value.lower() == 'battlezone98redux.exe':
            exe_base = mods[i]
            break
    hdr = (ctypes.c_ubyte * 0x400)()
    read = ctypes.c_size_t()
    k32.ReadProcessMemory(h, ctypes.c_void_p(exe_base), hdr, 0x400, ctypes.byref(read))
    e = int.from_bytes(bytes(hdr[0x3C:0x40]), 'little')
    size = int.from_bytes(bytes(hdr[e + 0x50:e + 0x54]), 'little')
    base_hi = exe_base + size

    def rd(addr, n):
        b = (ctypes.c_ubyte * n)()
        r = ctypes.c_size_t()
        if not k32.ReadProcessMemory(h, ctypes.c_void_p(addr), b, n, ctypes.byref(r)) or r.value != n:
            return None
        return bytes(b)

    cnt = Counter()
    for i in range(SLOTS):
        base = ARENA + i * SLOT
        head = rd(base, 0x180)
        if head is None:
            continue
        vt = int.from_bytes(head[0:4], 'little')
        if not (exe_base <= vt < base_hi):
            continue
        if int.from_bytes(head[0x15C:0x160], 'little') == 0:
            continue
        cls = int.from_bytes(head[0xF8:0xFC], 'little')
        team = int.from_bytes(head[0x174:0x178], 'little')
        if cls == 0:
            continue
        odf = (rd(cls + 0x30, 24) or b'').split(b'\0')[0].decode('ascii', 'replace')
        cnt[(team, odf)] += 1
    print(f"live objects: {sum(cnt.values())}")
    for (team, odf), n in sorted(cnt.items()):
        print(f"  team {team}  {n:4d}  {odf}")


if __name__ == '__main__':
    main()
