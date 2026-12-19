"""Cycle profile of a LibLoad library in CEmu, by function.

The program asks for a window with usbtest_profile() (REQ profile on|off).
The runner then needs the library's address in RAM. The program's stub for
an export (usb_Init) is a `jp` into the library's relocated export table,
which `jp`s to the function itself. Subtracting the function's offset in
the library's object file gives the base of .text. The base is then checked
by comparing RAM with the object's .text bytes, since relocated operands
differ but most bytes must match.
"""
from __future__ import annotations

import os
import shutil
import struct
import subprocess
from typing import Dict, List, Optional, Tuple

HERE = os.path.dirname(os.path.abspath(__file__))
TOOLCHAIN = os.path.normpath(os.path.join(HERE, "..", "..", ".."))
OBJECT = os.path.join(TOOLCHAIN, "src", "usbdrvce", "usbdrvce.o")


def _tool(name: str) -> str:
    path = shutil.which(name)
    if path is None:
        raise RuntimeError(f"{name} not found (source the CEdev environment)")
    return path


def symbols(obj: str = OBJECT) -> List[Tuple[int, str]]:
    """Code symbols of the object, sorted by offset in .text."""
    out = subprocess.run([_tool("z80-none-elf-nm"), "-n", obj], check=True,
                         capture_output=True, text=True).stdout
    syms = []
    for line in out.splitlines():
        parts = line.split()
        if len(parts) == 3 and parts[1] in "tT":
            syms.append((int(parts[0], 16), parts[2]))
    return syms


def absolute_symbol(name: str, obj: str = OBJECT) -> Optional[int]:
    """The value of an absolute symbol of the object (a RAM address the
    library fixes with .struct, such as freeList32Align32), or None."""
    out = subprocess.run([_tool("z80-none-elf-nm"), obj], check=True,
                         capture_output=True, text=True).stdout
    for line in out.splitlines():
        parts = line.split()
        if len(parts) == 3 and parts[1] in "aA" and parts[2] == name:
            return int(parts[0], 16)
    return None


def text_bytes(obj: str = OBJECT) -> bytes:
    tmp = obj + ".text.bin"
    subprocess.run([_tool("z80-none-elf-objcopy"), "-O", "binary", "--only-section=.text",
                    obj, tmp], check=True)
    with open(tmp, "rb") as f:
        data = f.read()
    os.unlink(tmp)
    return data


def _peek(h, addr: int, count: int) -> bytes:
    data = bytearray()
    while count:
        n = min(count, 4096)
        reply = h.cmd(f"peek {addr:06X} {n}")
        data += bytes.fromhex(reply.split()[-1])
        addr, count = addr + n, count - n
    return bytes(data)


def locate(h, pc: int, obj: str = OBJECT) -> str:
    """Name the library symbol at pc, as "symbol+offset", or "" if pc is not
    in usbdrvce. The library runs relocated in RAM, so its base is unknown
    after a hang: this looks for the bytes around pc in the object's .text,
    trying windows that avoid relocated addresses."""
    if pc < 0xD00000:  # flash (OS, boot): LibLoad puts the library in RAM
        return ""
    try:
        text = text_bytes(obj)
        ram = _peek(h, max(pc - 16, 0), 48)
    except Exception:  # pragma: no cover - diagnostics only
        return ""
    at = pc - max(pc - 16, 0)
    for length in (12, 8, 6):
        for start in range(at - length + 1, at + 1):
            window = ram[start:start + length]
            hits = [i for i in range(len(text) - length + 1) if text[i:i + length] == window]
            if len(hits) == 1:
                offset = hits[0] + at - start
                name, sym = "", 0
                for a, n in symbols(obj):
                    if a > offset:
                        break
                    name, sym = n, a
                return f"{name}+{offset - sym:#x}" if name else ""
    return "not found; bytes at pc-16: " + ram.hex()


def find_base(h, stub: int, export: str = "usb_Init", obj: str = OBJECT) -> Tuple[int, float]:
    """(base of .text in RAM, fraction of bytes matching the object)."""
    addr = stub
    for _ in range(3):  # program stub -> export table -> function
        b = _peek(h, addr, 4)
        if b[0] != 0xC3:
            break
        addr = b[1] | b[2] << 8 | b[3] << 16
    offset = dict((n, a) for a, n in symbols(obj))[export]
    base = addr - offset
    text = text_bytes(obj)
    ram = _peek(h, base, len(text))
    match = sum(a == b for a, b in zip(ram, text)) / len(text)
    return base, match


def report(profile: bytes, base: int, obj: str = OBJECT, top: int = 15) -> Tuple[Dict[str, int], str]:
    """Cycles per function (labels folded at the first '.') and a text report."""
    counts = struct.unpack(f"<{len(profile) // 4}I", profile)
    syms = symbols(obj)
    per: Dict[str, int] = {}
    total = 0
    k = 0
    for off, cycles in enumerate(counts):
        if not cycles:
            continue
        while k + 1 < len(syms) and syms[k + 1][0] <= off:
            k += 1
        name = syms[k][1].split(".")[0] if syms and syms[0][0] <= off else "?"
        per[name] = per.get(name, 0) + cycles
        total += cycles
    lines = [f"library cycles: {total}", f"{'cycles':>10} {'share':>6}  function"]
    for name, cycles in sorted(per.items(), key=lambda x: -x[1])[:top]:
        lines.append(f"{cycles:>10} {100 * cycles / max(total, 1):5.1f}%  {name}")
    return per, "\n".join(lines)
