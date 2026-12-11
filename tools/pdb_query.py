"""Query AtlasGame.pdb for symbols and type layouts, offline (no game running).

Usage:
  python tools/pdb_query.py sym  <wildcard>          e.g.  sym "UObject::ProcessEvent"
  python tools/pdb_query.py type <TypeName>          e.g.  type APrimalCharacter
  python tools/pdb_query.py types <wildcard>         e.g.  types "*InventoryComponent*"
  python tools/pdb_query.py sig  <wildcard>          e.g.  sig "UCanvas::DrawText*"

Uses the system DbgHelp.dll. The first load of the 460 MB PDB takes a while.
"""
import ctypes
import ctypes.wintypes as wt
import os
import sys

GAME_EXE = os.environ.get(
    "ATLAS_EXE",
    r"E:\SteamBlitz\steamapps\common\ATLAS\ShooterGame\Binaries\Win64\AtlasGame.exe",
)
FAKE_PROCESS = wt.HANDLE(0xA71A5)
BASE = 0x140000000

dbghelp = ctypes.WinDLL("dbghelp.dll")

MAX_NAME = 2000


class SYMBOL_INFOW(ctypes.Structure):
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
        ("Name", wt.WCHAR * MAX_NAME),
    ]


ENUM_CB = ctypes.WINFUNCTYPE(wt.BOOL, ctypes.POINTER(SYMBOL_INFOW), wt.ULONG, ctypes.c_void_p)

# IMAGEHLP_SYMBOL_TYPE_INFO
TI_GET_SYMTAG = 0
TI_GET_SYMNAME = 1
TI_GET_LENGTH = 2
TI_GET_TYPE = 4
TI_GET_TYPEID = 5
TI_GET_OFFSET = 10
TI_GET_CHILDRENCOUNT = 13
TI_FINDCHILDREN = 7
TI_GET_BITPOSITION = 17

SymTagData = 7
SymTagBaseClass = 18
SymTagFunction = 5
SymTagEnum = 12


def init():
    dbghelp.SymSetOptions(0x2 | 0x4 | 0x10000)  # UNDNAME | DEFERRED_LOADS | ... AUTO_PUBLICS-ish
    if not dbghelp.SymInitializeW(FAKE_PROCESS, os.path.dirname(GAME_EXE), False):
        raise OSError("SymInitialize failed")
    dbghelp.SymLoadModuleExW.restype = ctypes.c_ulonglong
    dbghelp.SymLoadModuleExW.argtypes = [wt.HANDLE, wt.HANDLE, wt.LPCWSTR, wt.LPCWSTR,
                                        ctypes.c_ulonglong, wt.DWORD, ctypes.c_void_p, wt.DWORD]
    base = dbghelp.SymLoadModuleExW(FAKE_PROCESS, None, GAME_EXE, None, BASE, 0, None, 0)
    if not base:
        raise OSError(f"SymLoadModuleEx failed: {ctypes.GetLastError()}")
    return base


def type_info(base, type_id, what, ctype):
    out = ctype()
    ok = dbghelp.SymGetTypeInfo(FAKE_PROCESS, ctypes.c_ulonglong(base), wt.ULONG(type_id), what, ctypes.byref(out))
    return out.value if ok else None


def type_name(base, type_id):
    p = ctypes.c_wchar_p()
    ok = dbghelp.SymGetTypeInfo(FAKE_PROCESS, ctypes.c_ulonglong(base), wt.ULONG(type_id), TI_GET_SYMNAME, ctypes.byref(p))
    if not ok:
        return None
    name = p.value
    ctypes.windll.kernel32.LocalFree(p)
    return name


def children(base, type_id):
    count = type_info(base, type_id, TI_GET_CHILDRENCOUNT, wt.ULONG) or 0
    if not count:
        return []

    class FINDCHILDREN(ctypes.Structure):
        _fields_ = [("Count", wt.ULONG), ("Start", wt.ULONG), ("ChildId", wt.ULONG * count)]

    fc = FINDCHILDREN(count, 0)
    if not dbghelp.SymGetTypeInfo(FAKE_PROCESS, ctypes.c_ulonglong(base), wt.ULONG(type_id), TI_FINDCHILDREN, ctypes.byref(fc)):
        return []
    return list(fc.ChildId)


def describe_type_id(base, tid):
    if tid is None:
        return "?"
    """Best-effort readable name of a field's type."""
    n = type_name(base, tid)
    if n:
        return n
    tag = type_info(base, tid, TI_GET_SYMTAG, wt.ULONG)
    inner = type_info(base, tid, TI_GET_TYPE, wt.ULONG)
    if tag == 14 and inner is not None:  # SymTagPointerType
        return describe_type_id(base, inner) + "*"
    if tag == 15 and inner is not None:  # SymTagArrayType
        length = type_info(base, tid, TI_GET_LENGTH, ctypes.c_ulonglong)
        return f"{describe_type_id(base, inner)}[{length}B]"
    if tag == 16:  # SymTagBaseType
        size = type_info(base, tid, TI_GET_LENGTH, ctypes.c_ulonglong)
        return f"<base {size}B>"
    return f"<tag {tag}>"


def cmd_sym(base, pattern):
    hits = []

    @ENUM_CB
    def cb(info, size, ctx):
        s = info.contents
        hits.append((s.Address - base, s.Size, s.Tag, s.Name[: s.NameLen]))
        return len(hits) < 500

    dbghelp.SymEnumSymbolsW(FAKE_PROCESS, ctypes.c_ulonglong(base), pattern, cb, None)
    for rva, size, tag, name in sorted(hits, key=lambda h: h[3]):
        print(f"rva=0x{rva:08X} size={size:<6} tag={tag:<3} {name}")
    print(f"-- {len(hits)} symbol(s)")


def cmd_types(base, pattern):
    hits = []

    @ENUM_CB
    def cb(info, size, ctx):
        s = info.contents
        hits.append((s.Size, s.Name[: s.NameLen]))
        return len(hits) < 500

    dbghelp.SymEnumTypesByNameW(FAKE_PROCESS, ctypes.c_ulonglong(base), pattern, cb, None)
    for size, name in sorted(set(hits), key=lambda h: h[1]):
        print(f"size=0x{size:<6X} {name}")
    print(f"-- {len(hits)} type(s)")


def cmd_type(base, name):
    info = SYMBOL_INFOW()
    info.SizeOfStruct = ctypes.sizeof(SYMBOL_INFOW) - MAX_NAME * 2 + 2
    info.MaxNameLen = MAX_NAME
    if not dbghelp.SymGetTypeFromNameW(FAKE_PROCESS, ctypes.c_ulonglong(base), name, ctypes.byref(info)):
        print(f"type {name!r} not found")
        return
    tid = info.TypeIndex
    print(f"{name}  size=0x{info.Size:X}")
    rows = []
    for i, c in enumerate(children(base, tid)):
        tag = type_info(base, c, TI_GET_SYMTAG, wt.ULONG)
        if info.Tag == SymTagEnum:
            rows.append((i, f"  [{i}] {type_name(base, c)}"))  # declaration order
        elif tag == SymTagBaseClass:
            ctype = type_info(base, c, TI_GET_TYPE, wt.ULONG)
            rows.append((-1, f"  : base {type_name(base, ctype)}"))
        elif tag == SymTagData:
            off = type_info(base, c, TI_GET_OFFSET, wt.ULONG)
            if off is None:
                continue  # static member
            ftype = type_info(base, c, TI_GET_TYPE, wt.ULONG)
            bit = type_info(base, c, TI_GET_BITPOSITION, wt.ULONG)
            bits = f" :bit{bit}" if bit is not None else ""
            rows.append((off, f"  +0x{off:04X} {describe_type_id(base, ftype)} {type_name(base, c)}{bits}"))
    for _, line in sorted(rows, key=lambda r: r[0]):
        print(line)


def cmd_sig(base, pattern):
    """Function signatures: return type and parameter types (excluding `this`)."""
    hits = []

    @ENUM_CB
    def cb(info, size, ctx):
        s = info.contents
        if s.Tag == SymTagFunction:
            hits.append((s.Address - base, s.TypeIndex, s.Name[: s.NameLen]))
        return len(hits) < 200

    dbghelp.SymEnumSymbolsW(FAKE_PROCESS, ctypes.c_ulonglong(base), pattern, cb, None)
    for rva, ti, name in sorted(hits, key=lambda h: h[2]):
        ret = describe_type_id(base, type_info(base, ti, TI_GET_TYPE, wt.ULONG))
        args = []
        for k in children(base, ti):
            t = type_info(base, k, TI_GET_TYPE, wt.ULONG)
            a = describe_type_id(base, t)
            # SymTagUDT by value: MSVC x64 passes classes with a user-declared copy ctor
            # or dtor (e.g. TEnumAsByte, FVector) by hidden reference. Check the disasm.
            if type_info(base, t, TI_GET_SYMTAG, wt.ULONG) == 11:
                a += " [by-value class: may be passed by pointer, check disasm]"
            args.append(a)
        print(f"rva=0x{rva:08X} {ret} {name}({', '.join(args)})")


def main():
    if len(sys.argv) < 3:
        print(__doc__)
        return 1
    base = init()
    cmd, arg = sys.argv[1], sys.argv[2]
    {"sym": cmd_sym, "type": cmd_type, "types": cmd_types, "sig": cmd_sig}[cmd](base, arg)
    return 0


if __name__ == "__main__":
    sys.exit(main())
