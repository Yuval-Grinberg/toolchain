"""Write and read TI-84 Plus CE AppVar files (.8xv), for the hardware-mode
logs: UTPARAM (parameters, sent before a run) and UTLOG (results, read back).

File layout (TI-83 Plus family): a 55-byte header ("**TI83F*", 1A 0A 00, a
42-byte comment, the u16 length of the variable section), the variable
section, then the u16 sum of the variable section's bytes. A variable entry
is u16 0x0D, u16 data length, type (0x15 = AppVar), 8-byte name, version,
flags (0x80 = archived), u16 data length again, then the data. An AppVar's
data starts with its own u16 length.
"""
from __future__ import annotations

import struct
from typing import Dict, Tuple

APPVAR = 0x15
MAGIC = b"**TI83F*\x1a\x0a\x00"


def make_appvar(name: str, content: bytes, archived: bool = False,
                comment: str = "usbdrvce test") -> bytes:
    if not 1 <= len(name) <= 8:
        raise ValueError("an AppVar name has 1 to 8 characters")
    data = struct.pack("<H", len(content)) + content
    entry = struct.pack("<HHB8sBBH", 0x0D, len(data), APPVAR, name.encode("ascii"),
                        0, 0x80 if archived else 0, len(data)) + data
    header = MAGIC + comment.encode("ascii")[:42].ljust(42, b"\0") + struct.pack("<H", len(entry))
    return header + entry + struct.pack("<H", sum(entry) & 0xFFFF)


def read_appvar(blob: bytes) -> Tuple[str, bytes]:
    """(name, content) of the first variable of a .8xv file."""
    # The 11th byte is 00 from convbin and 0A from CEmu and others.
    if not blob.startswith(MAGIC[:10]) or len(blob) < 57:
        raise ValueError("not a TI-83 Plus family file")
    (section,) = struct.unpack_from("<H", blob, 53)
    entry = blob[55:55 + section]
    (checksum,) = struct.unpack_from("<H", blob, 55 + section)
    if sum(entry) & 0xFFFF != checksum:
        raise ValueError("bad checksum")
    header_len, data_len, kind = struct.unpack_from("<HHB", entry, 0)
    name = entry[5:13].rstrip(b"\0").decode("ascii", "replace")
    data = entry[4 + header_len:4 + header_len + data_len]  # after the second length
    if kind != APPVAR:
        raise ValueError(f"variable type {kind:#x} is not an AppVar")
    (inner,) = struct.unpack_from("<H", data, 0)
    return name, data[2:2 + inner]


def params_appvar(params: Dict[str, int]) -> bytes:
    """UTPARAM: one "name=value" line per parameter, as usbtest_param() reads it."""
    text = "".join(f"{k}={int(v)}\n" for k, v in sorted(params.items()))
    if len(text) > 255:
        raise ValueError("UTPARAM holds at most 255 bytes (usbtest_param's buffer)")
    return make_appvar("UTPARAM", text.encode("ascii"))
