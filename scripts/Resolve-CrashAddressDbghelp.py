"""Resolve module+rva pairs to symbols via dbghelp (PDB next to the DLL)."""
import ctypes, ctypes.wintypes as wt, sys, os

dbghelp = ctypes.WinDLL('dbghelp.dll')
k32 = ctypes.WinDLL('kernel32.dll')

k32.GetCurrentProcess.restype = ctypes.c_void_p
dbghelp.SymInitialize.argtypes = [ctypes.c_void_p, ctypes.c_char_p, wt.BOOL]
dbghelp.SymInitialize.restype = wt.BOOL
dbghelp.SymSetOptions.argtypes = [wt.DWORD]
dbghelp.SymSetOptions.restype = wt.DWORD
dbghelp.SymLoadModuleExW.argtypes = [ctypes.c_void_p, ctypes.c_void_p, wt.LPCWSTR, wt.LPCWSTR,
                                     ctypes.c_ulonglong, wt.DWORD, ctypes.c_void_p, wt.DWORD]
dbghelp.SymLoadModuleExW.restype = ctypes.c_ulonglong
dbghelp.SymFromAddr.argtypes = [ctypes.c_void_p, ctypes.c_ulonglong,
                                ctypes.POINTER(ctypes.c_ulonglong), ctypes.c_void_p]
dbghelp.SymFromAddr.restype = wt.BOOL
dbghelp.SymGetLineFromAddr64.argtypes = [ctypes.c_void_p, ctypes.c_ulonglong,
                                         ctypes.POINTER(wt.DWORD), ctypes.c_void_p]
dbghelp.SymGetLineFromAddr64.restype = wt.BOOL

class SYMBOL_INFO(ctypes.Structure):
    _fields_ = [
        ("SizeOfStruct", wt.ULONG),
        ("TypeIndex", wt.ULONG),
        ("Reserved", ctypes.c_ulonglong * 2),
        ("Index", wt.ULONG),
        ("Size", wt.ULONG),
        ("ModBase", ctypes.c_ulonglong),
        ("Flags", wt.ULONG),
        ("Value", ctypes.c_ulonglong),
        ("Address", ctypes.c_ulonglong),
        ("Register", wt.ULONG),
        ("Scope", wt.ULONG),
        ("Tag", wt.ULONG),
        ("NameLen", wt.ULONG),
        ("MaxNameLen", wt.ULONG),
        ("Name", ctypes.c_char * 2001),
    ]

class IMAGEHLP_LINE64(ctypes.Structure):
    _fields_ = [
        ("SizeOfStruct", wt.DWORD),
        ("Key", ctypes.c_void_p),
        ("LineNumber", wt.DWORD),
        ("FileName", ctypes.c_char_p),
        ("Address", ctypes.c_ulonglong),
    ]

SYMOPT_UNDNAME = 0x2
SYMOPT_LOAD_LINES = 0x10
SYMOPT_FAIL_CRITICAL_ERRORS = 0x200

def main():
    dll = sys.argv[1]
    base = int(sys.argv[2], 0)
    rvas = [int(a, 0) for a in sys.argv[3:]]
    h = k32.GetCurrentProcess()
    dbghelp.SymSetOptions(SYMOPT_UNDNAME | SYMOPT_LOAD_LINES | SYMOPT_FAIL_CRITICAL_ERRORS)
    if not dbghelp.SymInitialize(h, None, False):
        print("SymInitialize failed", ctypes.GetLastError()); return 1
    mod = dbghelp.SymLoadModuleExW(h, None, dll, None, base, 0, None, 0)
    if not mod:
        print("SymLoadModuleExW failed err=%d" % ctypes.GetLastError()); return 1
    for rva in rvas:
        addr = base + rva
        sym = SYMBOL_INFO()
        sym.SizeOfStruct = 88
        sym.MaxNameLen = 2000
        disp = ctypes.c_ulonglong(0)
        if dbghelp.SymFromAddr(h, ctypes.c_ulonglong(addr), ctypes.byref(disp), ctypes.byref(sym)):
            name = sym.Name.decode('mbcs', 'replace')
            line = IMAGEHLP_LINE64()
            line.SizeOfStruct = ctypes.sizeof(IMAGEHLP_LINE64) - 8  # fixed part
            ldisp = wt.DWORD(0)
            loc = ""
            if dbghelp.SymGetLineFromAddr64(h, ctypes.c_ulonglong(addr), ctypes.byref(ldisp), ctypes.byref(line)):
                loc = "  @ %s:%d" % (line.FileName.decode('mbcs', 'replace'), line.LineNumber)
            print("+0x%08X  %s+0x%X%s" % (rva, name, disp.value, loc))
        else:
            print("+0x%08X  <no symbol> err=%d" % (rva, ctypes.GetLastError()))
    return 0

sys.exit(main())
