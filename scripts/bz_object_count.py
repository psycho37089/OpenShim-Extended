"""Count live Battlezone 98 Redux objects per team / category by reading the running game.

Usage: python bz_object_count.py [pid]   (pid optional; battlezone98redux.exe looked up)

Reads the GameObject arena (0x0260DB20, 4096 slots x 0x400) out of the live process:
  +0x000 vtable   (must point inside Battlezone98Redux.exe)
  +0x0F8 class    -> +0x13C min slot, +0x140 max slot, +0x30 odf name (char[])
  +0x15C sequence (non-zero = live)
  +0x174 team number (int)
"""
import ctypes, ctypes.wintypes as wt, sys
from collections import Counter

PROCESS_QUERY_INFORMATION = 0x0400
PROCESS_VM_READ = 0x0010

k32 = ctypes.WinDLL('kernel32.dll', use_last_error=True)
psapi = ctypes.WinDLL('psapi.dll', use_last_error=True)

k32.OpenProcess.restype = wt.HANDLE
k32.OpenProcess.argtypes = [wt.DWORD, wt.BOOL, wt.DWORD]
k32.ReadProcessMemory.argtypes = [wt.HANDLE, ctypes.c_void_p, ctypes.c_void_p, ctypes.c_size_t, ctypes.POINTER(ctypes.c_size_t)]
k32.ReadProcessMemory.restype = wt.BOOL
psapi.EnumProcessModules.argtypes = [wt.HANDLE, ctypes.POINTER(wt.HMODULE), wt.DWORD, ctypes.POINTER(wt.DWORD)]

ARENA = 0x0260DB20
SLOT = 0x400
SLOTS = 4096
OFF_CLASS = 0xF8
OFF_SEQ = 0x15C
OFF_TEAM = 0x174

CATS = [
    ("offense", 5, 14), ("defense", 15, 24), ("utility", 25, 34),
    ("power", 45, 54), ("comm", 55, 59), ("repair", 60, 64), ("supply", 65, 69),
    ("silo", 70, 74), ("barracks", 75, 79), ("gtower", 80, 89),
]
SLOT_LIMITS = {"power": 10, "gtower": 10, "comm": 5, "repair": 5, "supply": 5, "silo": 5, "barracks": 5,
               "offense": 10, "defense": 10, "utility": 10}


def cat_of(lo, hi):
    for name, a, b in CATS:
        if lo == a and hi == b:
            return name
    return None


def main(pid):
    h = k32.OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ, False, pid)
    if not h:
        print("OpenProcess failed", ctypes.get_last_error()); return 1

    mods = (wt.HMODULE * 1024)()
    need = wt.DWORD()
    psapi.EnumProcessModules(h, mods, ctypes.sizeof(mods), ctypes.byref(need))
    exe_base = exe_size = 0
    for i in range(need.value // ctypes.sizeof(wt.HMODULE)):
        buf = ctypes.create_unicode_buffer(260)
        psapi.GetModuleBaseNameW(h, mods[i], buf, 260)
        if buf.value.lower() == 'battlezone98redux.exe':
            exe_base = mods[i]
            mi = (ctypes.c_byte * 64)()
            psapi.GetModuleInformation(h, mods[i], ctypes.byref(mi), ctypes.sizeof(mi))
            # IMAGEINFO layout varies; use PE header instead
            break
    # module size via PE headers in the target
    hdr = (ctypes.c_ubyte * 0x400)()
    read = ctypes.c_size_t()
    if not k32.ReadProcessMemory(h, ctypes.c_void_p(exe_base), hdr, 0x400, ctypes.byref(read)):
        print("cannot read PE header"); return 1
    e_lfanew = int.from_bytes(bytes(hdr[0x3C:0x40]), 'little')
    size_of_image = int.from_bytes(bytes(hdr[e_lfanew + 0x50:e_lfanew + 0x54]), 'little')
    print("exe base 0x%08X size 0x%X" % (exe_base, size_of_image))

    def rd(addr, n):
        b = (ctypes.c_ubyte * n)()
        r = ctypes.c_size_t()
        if not k32.ReadProcessMemory(h, ctypes.c_void_p(addr), b, n, ctypes.byref(r)) or r.value != n:
            return None
        return bytes(b)

    def in_exe(p):
        return exe_base <= p < exe_base + size_of_image

    counts = Counter()          # (team, cat, odf) -> n
    live = 0
    for i in range(SLOTS):
        base = ARENA + i * SLOT
        head = rd(base, 0x180)
        if head is None:
            continue
        vt = int.from_bytes(head[0:4], 'little')
        if not in_exe(vt):
            continue
        if int.from_bytes(head[OFF_SEQ:OFF_SEQ + 4], 'little') == 0:
            continue
        cls = int.from_bytes(head[OFF_CLASS:OFF_CLASS + 4], 'little')
        team = int.from_bytes(head[OFF_TEAM:OFF_TEAM + 4], 'little')
        if cls == 0:
            continue
        cb = rd(cls + 0x130, 0x40)
        if cb is None:
            continue
        lo = int.from_bytes(cb[0x13C - 0x130:0x140 - 0x130], 'little')
        hi = int.from_bytes(cb[0x140 - 0x130:0x144 - 0x130], 'little')
        name = None
        for c in CATS:
            if lo == c[1] and hi == c[2]:
                name = c[0]
                break
        if name is None:
            continue
        odf = rd(cls + 0x30, 24) or b''
        odf = odf.split(b'\0')[0].decode('ascii', 'replace')
        live += 1
        counts[(team, name, odf)] += 1

    print("live classified objects:", live)
    teams = sorted({t for (t, _, _) in counts})
    for team in teams:
        total = sum(n for (t, _, _), n in counts.items() if t == team)
        print("\n== team %d (%d objects) ==" % (team, total))
        for cat in [c[0] for c in CATS]:
            rows = sorted(((odf, n) for (t, c, odf), n in counts.items() if t == team and c == cat),
                          key=lambda x: -x[1])
            if not rows:
                continue
            n = sum(v for _, v in rows)
            lim = SLOT_LIMITS[cat]
            flag = "  <== OVER LIMIT (%d)" % lim if n > lim else ("  (full)" if n == lim else "")
            print("  %-9s %2d/%-2d%s" % (cat, n, lim, flag))
            for odf, v in rows:
                print("      %-14s %d" % (odf, v))
    return 0


def find_pid():
    import subprocess
    out = subprocess.run(['tasklist', '/FI', 'IMAGENAME eq battlezone98redux.exe', '/FO', 'CSV', '/NH'],
                         capture_output=True, text=True).stdout
    for line in out.splitlines():
        parts = [p.strip('"') for p in line.split(',')]
        if len(parts) > 1 and parts[0].lower().startswith('battlezone98redux'):
            return int(parts[1])
    return None


if __name__ == '__main__':
    pid = int(sys.argv[1]) if len(sys.argv) > 1 else find_pid()
    if not pid:
        print("battlezone98redux.exe is not running"); sys.exit(2)
    sys.exit(main(pid))
