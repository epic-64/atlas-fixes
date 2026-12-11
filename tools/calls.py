"""List the functions a game function calls, with resolved names (offline).

Usage:
  python tools/calls.py "AShooterHUD::DrawHUD"            # direct calls, in order
  python tools/calls.py "AShooterHUD::DrawHUD" --strings  # also referenced string literals
  python tools/calls.py "AShooterHUD::DrawHUD" --asm      # the full disassembly

Disassembles with MSVC's dumpbin and resolves call targets through AtlasGame.pdb.
Indirect (virtual) calls show as `call qword ptr [reg+0xNN]`: 0xNN / 8 is the vtable slot.
"""
import ctypes
import ctypes.wintypes as wt
import os
import re
import subprocess
import sys

sys.path.insert(0, os.path.dirname(__file__))
import pdb_query as P  # noqa: E402

DUMPBIN = os.environ.get(
    "DUMPBIN",
    r"C:\Program Files (x86)\Microsoft Visual Studio\2019\Community\VC\Tools\MSVC\14.29.30133\bin\Hostx64\x64\dumpbin.exe",
)


def sym_from_addr(addr):
    info = P.SYMBOL_INFOW()
    info.SizeOfStruct = ctypes.sizeof(P.SYMBOL_INFOW) - P.MAX_NAME * 2 + 2
    info.MaxNameLen = P.MAX_NAME
    disp = ctypes.c_ulonglong()
    if P.dbghelp.SymFromAddrW(P.FAKE_PROCESS, ctypes.c_ulonglong(addr), ctypes.byref(disp), ctypes.byref(info)):
        name = info.Name[: info.NameLen]
        return name if disp.value == 0 else f"{name}+0x{disp.value:X}"
    return None


def find_function(base, name):
    hits = []

    @P.ENUM_CB
    def cb(info, size, ctx):
        s = info.contents
        if s.Tag == P.SymTagFunction:
            hits.append((s.Address, s.Size))
        return True

    P.dbghelp.SymEnumSymbolsW(P.FAKE_PROCESS, ctypes.c_ulonglong(base), name, cb, None)
    return hits


def read_wide_or_ascii(exe_bytes, sections, va, base):
    """Best-effort read of a string literal at a virtual address."""
    rva = va - base
    for vaddr, vsize, raw in sections:
        if vaddr <= rva < vaddr + vsize:
            off = raw + (rva - vaddr)
            chunk = exe_bytes[off: off + 400]
            if len(chunk) > 3 and chunk[1] == 0 and chunk[0] != 0:  # UTF-16
                end = chunk.find(b"\x00\x00")
                while end != -1 and end % 2:
                    end = chunk.find(b"\x00\x00", end + 1)
                s = chunk[: end if end != -1 else 200].decode("utf-16-le", "replace")
            else:
                s = chunk.split(b"\x00", 1)[0].decode("latin-1")
            return s if len(s) >= 2 and s.isprintable() else None
    return None


def pe_sections(data):
    pe = int.from_bytes(data[0x3C:0x40], "little")
    count = int.from_bytes(data[pe + 6: pe + 8], "little")
    opt = int.from_bytes(data[pe + 20: pe + 22], "little")
    table = pe + 24 + opt
    out = []
    for i in range(count):
        e = table + i * 40
        out.append((int.from_bytes(data[e + 12: e + 16], "little"),   # VirtualAddress
                    int.from_bytes(data[e + 8: e + 12], "little"),    # VirtualSize
                    int.from_bytes(data[e + 20: e + 24], "little")))  # PointerToRawData
    return out


_SPECIAL = {"0": ",", "1": "/", "2": "\\", "3": ":", "4": ".", "5": " ", "6": "\n", "7": "\t", "8": "'", "9": "-"}


def undecorate(name):
    buf = ctypes.create_unicode_buffer(4096)
    if P.dbghelp.UnDecorateSymbolNameW(name, buf, 4096, 0x1000):  # UNDNAME_NAME_ONLY
        return buf.value
    return name


def decode_literal(mangled):
    """Decode an MSVC string-literal symbol (??_C@_0 narrow / ??_C@_1 wide) to text.
    Long literals are truncated by the compiler, so this is a prefix."""
    parts = mangled.split("@")
    if len(parts) < 4:
        return None
    wide = parts[1] == "_1"
    body = "@".join(parts[3:-1]) if parts[-1] == "" else "@".join(parts[3:])
    out, i, raw = [], 0, []
    while i < len(body):
        c = body[i]
        if c == "?" and i + 1 < len(body):
            n = body[i + 1]
            if n == "$" and i + 3 < len(body):
                raw.append((ord(body[i + 2]) - 65) * 16 + (ord(body[i + 3]) - 65)); i += 4; continue
            if n in _SPECIAL:
                raw.append(ord(_SPECIAL[n])); i += 2; continue
            if n.isalpha():
                raw.append(ord(n.lower()) - ord("a") + 0xE1); i += 2; continue
            i += 2; continue
        raw.append(ord(c)); i += 1
    if wide:
        chars = [raw[k] * 256 + raw[k + 1] for k in range(0, len(raw) - 1, 2)]
    else:
        chars = raw
    text = "".join(chr(ch) for ch in chars if ch)
    return text


def main():
    if len(sys.argv) < 2:
        print(__doc__)
        return 1
    want_strings = "--strings" in sys.argv
    want_asm = "--asm" in sys.argv
    base = P.init()
    funcs = find_function(base, sys.argv[1])
    if not funcs:
        print("not found")
        return 1
    for addr, size in funcs:
        print(f"== {sys.argv[1]} @ rva 0x{addr - base:X} ({size} bytes)")
        out = subprocess.run([DUMPBIN, "/nologo", "/disasm:nobytes", f"/range:0x{addr:X},0x{addr + size:X}", P.GAME_EXE],
                             capture_output=True, text=True).stdout
        if want_asm:
            print(out)
            continue
        for line in out.splitlines():
            m = re.search(r"\bcall\s+(\S+)$", line)
            if m and not m.group(1).startswith("qword"):
                print(f"  call {undecorate(m.group(1))}")
                continue
            vm = re.search(r"\bcall\s+qword ptr \[(\w+)(?:\+([0-9A-F]+)h)?\]", line)
            if vm:
                if vm.group(1).startswith("__imp_"):
                    print(f"  call {vm.group(1)}")
                else:
                    off = int(vm.group(2), 16) if vm.group(2) else 0
                    print(f"  call virtual [{vm.group(1)}+0x{off:X}] (slot {off // 8})")
                continue
            if want_strings:
                sm = re.search(r"\[(\?\?_C@_[01]\S*?)\]", line)
                if sm:
                    t = decode_literal(sm.group(1))
                    if t:
                        print(f"    str {t!r}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
