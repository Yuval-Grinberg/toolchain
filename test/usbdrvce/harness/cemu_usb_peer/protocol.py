"""Wire format of CEmu's USB bridge backend (version 1).

Every message is ``u32 length`` followed by a 20-byte header and an optional
payload, all little endian::

    0  u8  event type (usb_event_type_t)
    1  u8  flags: 1 host, 2 deferred, 4 supports_hnp, 8 pending, 16 has_buffer
    2  u8  speed (usb_speed_t)
    3  u8  protocol version (1)
    4  u16 transfer length
    6  u16 transfer max packet size
    8  u8  transfer status
    9  u8  device address
    10 u8  endpoint number
    11 u8  transfer type
    12 u8  direction (1 = IN / device to host)
    13 u8  timer mode
    14 u16 frame index (FRINDEX) when the emulator sent the event; 0 from the peer
    16 u32 timer microseconds, or argument count for INIT
    20 ... payload: transfer data, or NUL separated INIT arguments
"""
from __future__ import annotations

import enum
import struct
from dataclasses import dataclass, field
from typing import List, Optional

VERSION = 1
HEADER = struct.Struct("<BBBBHHBBBBBBHI")
assert HEADER.size == 20


class EventType(enum.IntEnum):
    NO_EVENT = 0
    INIT = 1
    POWER = 2
    RESET = 3
    SESSION_START = 4
    SESSION_END = 5
    SESSION_REQUEST = 6
    HNP = 7
    ROLE_SWITCH = 8
    ROLE_SWITCH_READY = 9
    ROLE_RESTORE_REQUEST = 10
    ROLE_RESTORE = 11
    ROLE_RESTORE_READY = 12
    TRANSFER_REQUEST = 13
    TRANSFER_RESPONSE = 14
    TIMER = 15
    DESTROY = 16


class Speed(enum.IntEnum):
    FULL = 0
    LOW = 1
    HIGH = 2
    SUPER = 3


class TransferType(enum.IntEnum):
    CONTROL = 0
    ISOCHRONOUS = 1
    BULK = 2
    INTERRUPT = 3
    SETUP = 4


class TransferStatus(enum.IntEnum):
    COMPLETED = 0
    STALLED = 1
    OVERFLOWED = 2
    BABBLED = 3
    ERRORED = 4


class TimerMode(enum.IntEnum):
    NONE = 0
    ABSOLUTE = 1
    RELATIVE = 2


F_HOST, F_DEFERRED, F_HNP, F_PENDING, F_BUFFER = 1, 2, 4, 8, 16


@dataclass
class Event:
    type: EventType = EventType.NO_EVENT
    host: bool = False
    deferred: bool = False
    supports_hnp: bool = False
    pending: bool = False
    speed: Speed = Speed.FULL
    length: int = 0
    max_pkt_size: int = 0
    status: TransferStatus = TransferStatus.COMPLETED
    address: int = 0
    endpoint: int = 0
    xfer_type: TransferType = TransferType.CONTROL
    direction: int = 0
    timer_mode: TimerMode = TimerMode.NONE
    timer_us: int = 0
    frindex: int = 0  # controller FRINDEX (125 us microframes) when sent; not encoded
    args: List[str] = field(default_factory=list)
    buffer: Optional[bytes] = None

    # -- convenience -------------------------------------------------------
    @property
    def is_in(self) -> bool:
        return bool(self.direction)

    def reply(self, type: EventType = EventType.NO_EVENT) -> "Event":
        """A reply that keeps the connection flags but carries a new type."""
        return Event(type=type, host=self.host, supports_hnp=self.supports_hnp,
                     speed=self.speed)

    def describe(self) -> str:
        t = self.type.name
        if self.type in (EventType.TRANSFER_REQUEST, EventType.TRANSFER_RESPONSE):
            d = "IN" if self.direction else "OUT"
            return (f"{t} addr={self.address} ep={self.endpoint} {self.xfer_type.name} {d} "
                    f"len={self.length} mps={self.max_pkt_size} {self.status.name}"
                    + (" pending" if self.pending else ""))
        if self.type == EventType.TIMER:
            return f"{t} {self.timer_mode.name} {self.timer_us}us"
        if self.type == EventType.INIT:
            return f"{t} args={self.args}"
        return t


def decode(frame: bytes) -> Event:
    if len(frame) < HEADER.size:
        raise ValueError("short bridge frame")
    (etype, flags, speed, version, length, mps, status, address, endpoint,
     xtype, direction, tmode, frindex, word) = HEADER.unpack_from(frame)
    if version != VERSION:
        raise ValueError(f"bridge protocol version {version}, expected {VERSION}")
    payload = frame[HEADER.size:]
    ev = Event(type=EventType(etype), host=bool(flags & F_HOST),
               deferred=bool(flags & F_DEFERRED), supports_hnp=bool(flags & F_HNP),
               pending=bool(flags & F_PENDING), speed=Speed(speed & 3), frindex=frindex)
    if ev.type == EventType.INIT:
        ev.args = [a.decode() for a in payload.split(b"\0")[:word]] if word else []
    elif ev.type in (EventType.TRANSFER_REQUEST, EventType.TRANSFER_RESPONSE):
        ev.length, ev.max_pkt_size = length, mps
        ev.status = TransferStatus(status)
        ev.address, ev.endpoint = address, endpoint
        ev.xfer_type, ev.direction = TransferType(xtype), direction & 1
        ev.buffer = bytes(payload) if flags & F_BUFFER else None
    elif ev.type == EventType.TIMER:
        # The emulator leaves its own timer events' mode unset: don't trust it.
        mode = TimerMode(tmode) if tmode in TimerMode._value2member_map_ else TimerMode.NONE
        ev.timer_mode, ev.timer_us = mode, word
    return ev


def encode(ev: Event) -> bytes:
    flags = ((F_HOST if ev.host else 0) | (F_DEFERRED if ev.deferred else 0) |
             (F_HNP if ev.supports_hnp else 0) | (F_PENDING if ev.pending else 0))
    payload = b""
    length = mps = status = address = endpoint = xtype = direction = tmode = 0
    word = 0
    if ev.type in (EventType.TRANSFER_REQUEST, EventType.TRANSFER_RESPONSE):
        length, mps, status = ev.length, ev.max_pkt_size, int(ev.status)
        address, endpoint, xtype, direction = ev.address, ev.endpoint, int(ev.xfer_type), ev.direction
        if ev.buffer is not None:
            flags |= F_BUFFER
            payload = bytes(ev.buffer)
            length = min(length, len(payload)) if payload else length
    elif ev.type == EventType.TIMER:
        tmode, word = int(ev.timer_mode), ev.timer_us
    elif ev.type == EventType.INIT:
        word = len(ev.args)
        payload = b"".join(a.encode() + b"\0" for a in ev.args)
    header = HEADER.pack(int(ev.type), flags, int(ev.speed), VERSION, length, mps, status,
                         address, endpoint, xtype, direction, tmode, 0, word)
    return header + payload


def frame(ev: Event) -> bytes:
    body = encode(ev)
    return struct.pack("<I", len(body)) + body
