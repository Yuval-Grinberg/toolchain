"""Peer models where the *peer* is a USB device (the calculator is host)."""
from __future__ import annotations

import struct
from dataclasses import dataclass, field
from typing import Callable, Dict, List, Optional, Tuple

from .protocol import Event, EventType, Speed, TransferStatus, TransferType

# A handler returns (status, data). data is bytes for IN, ignored for OUT.
Handler = Callable[[Event], Tuple[TransferStatus, Optional[bytes]]]


def device_descriptor(vid=0x1234, pid=0x5678, bcd_usb=0x0200, cls=0, subcls=0, proto=0,
                      mps0=64, bcd_device=0x0100, manufacturer=0, product=0, serial=0,
                      configurations=1) -> bytes:
    return struct.pack("<BBHBBBBHHHBBBB", 18, 1, bcd_usb, cls, subcls, proto, mps0,
                       vid, pid, bcd_device, manufacturer, product, serial, configurations)


def interface_descriptor(number, alt=0, endpoints=0, cls=0xFF, subcls=0, proto=0, string=0):
    return struct.pack("<BBBBBBBBB", 9, 4, number, alt, endpoints, cls, subcls, proto, string)


def endpoint_descriptor(address, attributes, mps, interval=0):
    return struct.pack("<BBBBHB", 7, 5, address, attributes, mps, interval)


def configuration_descriptor(value, body: bytes, interfaces=1, attributes=0x80, power=50):
    total = 9 + len(body)
    return struct.pack("<BBHBBBBB", 9, 2, total, interfaces, value, 0, attributes, power) + body


def string_descriptor(text: str) -> bytes:
    data = text.encode("utf-16-le")
    return bytes([2 + len(data), 3]) + data


LANGIDS = bytes([4, 3, 0x09, 0x04])


@dataclass
class Fault:
    """Inject a failure into matching transfers.

    action: 'stall' | 'nak' | 'error' | 'babble' | 'overflow' | 'drop'
    match:  predicate on the request event
    count:  how many times to fire (None = forever)
    after:  let this many matching transfers through first
    """
    action: str
    match: Callable[[Event], bool]
    count: Optional[int] = 1
    after: int = 0
    fired: int = 0
    seen: int = 0

    def take(self, ev: Event) -> bool:
        if not self.match(ev):
            return False
        self.seen += 1
        if self.seen <= self.after:
            return False
        if self.count is not None and self.fired >= self.count:
            return False
        self.fired += 1
        return True


STATUS_FOR = {
    "stall": TransferStatus.STALLED,
    "error": TransferStatus.ERRORED,
    "babble": TransferStatus.BABBLED,
    "overflow": TransferStatus.OVERFLOWED,
}


class Peer:
    """Base peer: dispatches by event type and builds the reply."""

    host = False
    speed = Speed.FULL

    def __init__(self):
        self.log: List[str] = []
        # (FRINDEX, what) for bus events, for timing from the bus side:
        # "power" (reset start), "reset" (reset end), "setup <8 bytes hex>",
        # "ep0 in|out <len>". FRINDEX counts 125 us microframes mod 0x4000.
        self.timeline: List[Tuple[int, str]] = []
        self.timer_request: Optional[Tuple[int, int]] = None  # (mode, useconds)

    def handle(self, ev: Event) -> Event:
        reply = Event(type=EventType.NO_EVENT, host=self.host, speed=self.speed)
        t = ev.type
        if len(self.timeline) < 20000:
            if t == EventType.POWER:
                self.timeline.append((ev.frindex, "power"))
            elif t == EventType.RESET:
                self.timeline.append((ev.frindex, "reset"))
            elif t == EventType.TRANSFER_REQUEST and ev.endpoint == 0:
                if ev.xfer_type == TransferType.SETUP:
                    self.timeline.append((ev.frindex, "setup " + (ev.buffer or b"")[:8].hex()))
                else:
                    self.timeline.append((ev.frindex, f"ep0 {'in' if ev.direction else 'out'} "
                                                      f"{ev.length}"))
        if t == EventType.INIT:
            self.on_init(ev, reply)
        elif t == EventType.RESET:
            self.on_reset()
        elif t in (EventType.TRANSFER_REQUEST, EventType.TRANSFER_RESPONSE):
            self.on_transfer(ev, reply)
        elif t == EventType.TIMER:
            self.on_timer(ev, reply)
        elif t == EventType.DESTROY:
            self.on_destroy()
        elif t == EventType.NO_EVENT:
            self.on_idle(reply)
        else:
            self.on_other(ev, reply)
        return reply

    # hooks
    def on_init(self, ev: Event, reply: Event) -> None:
        pass

    def on_reset(self) -> None:
        pass

    def on_transfer(self, ev: Event, reply: Event) -> None:
        pass

    def on_timer(self, ev: Event, reply: Event) -> None:
        pass

    def on_idle(self, reply: Event) -> None:
        if self.timer_request:
            mode, us = self.timer_request
            self.timer_request = None
            reply.type = EventType.TIMER
            reply.timer_mode, reply.timer_us = mode, us

    def on_destroy(self) -> None:
        pass

    def on_other(self, ev: Event, reply: Event) -> None:
        pass


class Device(Peer):
    """A configurable USB 2.0 full-speed device.

    Standard requests are handled per USB 2.0 chapter 9; class/vendor requests
    go to ``control_handler``; non-zero endpoints go to ``endpoints``.
    """

    def __init__(self, device_desc: bytes = None, configs: List[bytes] = None,
                 strings: Dict[int, str] = None, speed: Speed = Speed.FULL):
        super().__init__()
        self.speed = speed
        self.device_desc = device_desc or device_descriptor()
        self.configs = configs or [configuration_descriptor(1, interface_descriptor(0))]
        self.strings = strings or {}
        self.address = 0
        self.configuration = 0
        self.alt_settings: Dict[int, int] = {}
        self.halted: set = set()
        self.endpoints: Dict[Tuple[int, int], Handler] = {}  # (ep, dir) -> handler
        self.control_handler: Optional[Callable[[bytes, Optional[bytes]],
                                                Tuple[TransferStatus, Optional[bytes]]]] = None
        self.faults: List[Fault] = []
        self.setup: Optional[bytes] = None
        self.setup_count = 0
        self.data_done = False
        self.out_data: Optional[bytes] = None
        # A data stage longer than one qTD arrives as several transfers:
        # bytes moved so far, and the IN response being delivered.
        self.data_moved = 0
        self.in_data: Optional[bytes] = None
        self.requests: List[Tuple[int, int, int, int, int]] = []
        self.addresses_assigned: List[int] = []
        self.resets = 0

    # -- helpers -------------------------------------------------------------
    def on_reset(self) -> None:
        self.resets += 1
        self.address = 0
        self.configuration = 0
        self.alt_settings.clear()
        self.halted.clear()

    def accepts(self, address: int) -> bool:
        return address == self.address

    def _fault(self, ev: Event) -> Optional[str]:
        for f in self.faults:
            if f.take(ev):
                return f.action
        return None

    @staticmethod
    def _respond(ev: Event, reply: Event, status: TransferStatus, data: Optional[bytes]) -> None:
        reply.type = EventType.TRANSFER_RESPONSE
        reply.address, reply.endpoint = ev.address, ev.endpoint
        reply.xfer_type, reply.direction = ev.xfer_type, ev.direction
        reply.max_pkt_size = ev.max_pkt_size
        reply.status = status
        if status == TransferStatus.COMPLETED and ev.direction and data is not None:
            data = bytes(data[:ev.length])
            reply.buffer, reply.length = data, len(data)
        else:
            reply.buffer, reply.length = None, 0
            if status == TransferStatus.COMPLETED and not ev.direction:
                # OUT: report every byte as accepted (drives the data toggle)
                reply.length = ev.length

    def on_transfer(self, ev: Event, reply: Event) -> None:
        if ev.type != EventType.TRANSFER_REQUEST:
            return
        if not self.accepts(ev.address) or ev.status != TransferStatus.COMPLETED:
            self._respond(ev, reply, TransferStatus.ERRORED, None)
            return
        action = self._fault(ev)
        if action == "nak":
            # Leave the transaction active; the host retries next frame.
            reply.type = EventType.TRANSFER_REQUEST
            reply.pending = True
            reply.address, reply.endpoint = ev.address, ev.endpoint
            reply.xfer_type, reply.direction = ev.xfer_type, ev.direction
            reply.length, reply.max_pkt_size = ev.length, ev.max_pkt_size
            return
        if action == "drop":
            return
        if action in STATUS_FOR:
            self._respond(ev, reply, STATUS_FOR[action], None)
            return
        if ev.xfer_type == TransferType.SETUP:
            self.setup = bytes(ev.buffer[:8]) if ev.buffer else bytes(8)
            self.setup_count += 1
            self.data_done = False
            self.data_moved, self.in_data, self.out_data = 0, None, None
            self._respond(ev, reply, TransferStatus.COMPLETED, None)
            return
        if ev.endpoint == 0:
            status, data = self._control(ev)
            self._respond(ev, reply, status, data)
            return
        key = (ev.endpoint, ev.direction)
        if key in self.halted:
            self._respond(ev, reply, TransferStatus.STALLED, None)
            return
        handler = self.endpoints.get(key)
        if handler is None:
            self._respond(ev, reply, TransferStatus.STALLED, None)
            return
        status, data = handler(ev)
        if status == "nak":
            reply.type = EventType.TRANSFER_REQUEST
            reply.pending = True
            reply.address, reply.endpoint = ev.address, ev.endpoint
            reply.xfer_type, reply.direction = ev.xfer_type, ev.direction
            reply.length, reply.max_pkt_size = ev.length, ev.max_pkt_size
            return
        self._respond(ev, reply, status, data)

    # -- control pipe ----------------------------------------------------------
    def _control(self, ev: Event) -> Tuple[TransferStatus, Optional[bytes]]:
        if self.setup is None:
            return TransferStatus.STALLED, None
        bm, req, value, index, length = struct.unpack("<BBHHH", self.setup)
        data_in = bool(bm & 0x80)
        is_data_stage = length > 0 and ev.direction == int(data_in) and not self.data_done
        out_data = ev.buffer[:ev.length] if (not ev.direction and ev.buffer) else None
        if is_data_stage:
            if not data_in:
                # OUT data stage: let the request see the data, apply at status
                self.out_data = (self.out_data or b"") + (out_data or b"")
                self.data_moved += ev.length
                self.data_done = self.data_moved >= length
                return TransferStatus.COMPLETED, None
            if self.in_data is None:
                status, data = self.request(bm, req, value, index, length, None, stage="data")
                if status != TransferStatus.COMPLETED or data is None:
                    self.data_done = True
                    return status, data
                self.in_data = bytes(data[:length])
            chunk = self.in_data[self.data_moved:self.data_moved + ev.length]
            self.data_moved += len(chunk)
            # a short packet or the last byte ends the data stage
            self.data_done = len(chunk) < ev.length or self.data_moved >= len(self.in_data)
            return TransferStatus.COMPLETED, chunk
        # status stage (or a request without data)
        self.requests.append((bm, req, value, index, length))
        if data_in and length > 0:
            return TransferStatus.COMPLETED, None
        status, _ = self.request(bm, req, value, index, length,
                                 getattr(self, "out_data", None), stage="status")
        self.out_data = None
        return status, None

    def request(self, bm, req, value, index, length, data, stage):
        """Answer one control request. Return (status, data_for_IN)."""
        if bm & 0x60:  # class or vendor
            if self.control_handler:
                return self.control_handler(self.setup, data if stage == "status" else None)
            return TransferStatus.STALLED, None
        recipient = bm & 0x1F
        if req == 0x06 and bm == 0x80:  # GET_DESCRIPTOR
            kind, idx = value >> 8, value & 0xFF
            desc = self.get_descriptor(kind, idx, index)
            if desc is None:
                return TransferStatus.STALLED, None
            return TransferStatus.COMPLETED, desc[:length]
        if req == 0x05 and bm == 0x00:  # SET_ADDRESS (takes effect after status)
            if value > 127:
                return TransferStatus.STALLED, None
            self.address = value
            self.addresses_assigned.append(value)
            return TransferStatus.COMPLETED, None
        if req == 0x09 and bm == 0x00:  # SET_CONFIGURATION
            if value and not any(c[5] == value for c in self.configs):
                return TransferStatus.STALLED, None
            self.configuration = value
            return TransferStatus.COMPLETED, None
        if req == 0x08 and bm == 0x80:  # GET_CONFIGURATION
            return TransferStatus.COMPLETED, bytes([self.configuration])
        if req == 0x00 and data_in_request(bm):  # GET_STATUS
            if recipient == 2:
                return TransferStatus.COMPLETED, bytes([1 if self._ep_key(index) in self.halted else 0, 0])
            return TransferStatus.COMPLETED, bytes([0, 0])
        if req in (0x01, 0x03) and recipient == 2 and value == 0:  # CLEAR/SET_FEATURE(HALT)
            key = self._ep_key(index)
            if req == 0x01:
                self.halted.discard(key)
            else:
                self.halted.add(key)
            return TransferStatus.COMPLETED, None
        if req == 0x0B and bm == 0x01:  # SET_INTERFACE
            self.alt_settings[index] = value
            return TransferStatus.COMPLETED, None
        if req == 0x0A and bm == 0x81:  # GET_INTERFACE
            return TransferStatus.COMPLETED, bytes([self.alt_settings.get(index, 0)])
        return TransferStatus.STALLED, None

    @staticmethod
    def _ep_key(index: int) -> Tuple[int, int]:
        return (index & 0x0F, 1 if index & 0x80 else 0)

    def get_descriptor(self, kind: int, idx: int, langid: int) -> Optional[bytes]:
        if kind == 1:
            return self.device_desc
        if kind == 2:
            return self.configs[idx] if idx < len(self.configs) else None
        if kind == 3:
            if idx == 0:
                return LANGIDS
            return string_descriptor(self.strings[idx]) if idx in self.strings else None
        return None


def data_in_request(bm: int) -> bool:
    return bool(bm & 0x80)


class LoopbackDevice(Device):
    """Vendor device with a bulk OUT endpoint whose data the bulk IN echoes,
    plus an optional interrupt IN endpoint.

    With nothing to echo, the bulk IN sends a zero-length packet, or NAKs
    when nak_when_empty is set (so an IN transfer stays pending)."""

    def __init__(self, mps: int = 64, interrupt_interval: int = 0, isoc: bool = False,
                 nak_when_empty: bool = False, **kw):
        eps = endpoint_descriptor(0x81, 2, mps) + endpoint_descriptor(0x02, 2, mps)
        count = 2
        if interrupt_interval:
            eps += endpoint_descriptor(0x83, 3, 8, interrupt_interval)
            count += 1
        if isoc:
            eps += endpoint_descriptor(0x84, 1, 64, 1)
            count += 1
        cfg = configuration_descriptor(1, interface_descriptor(0, endpoints=count) + eps)
        super().__init__(configs=[cfg], **kw)
        self.pending = bytearray()
        self.nak_when_empty = nak_when_empty
        self.received: List[bytes] = []  # one entry per OUT event (a frame's share of a transfer)
        # [frame number, bulk bytes moved in it (both directions)], in time order;
        # frame numbers wrap every 2048 ms, so only consecutive events are merged
        self.bulk_frames: List[List[int]] = []
        self.interrupt_polls = 0
        self.endpoints[(2, 0)] = self._bulk_out
        self.endpoints[(1, 1)] = self._bulk_in
        self.endpoints[(3, 1)] = self._intr_in

    def _count_frame(self, ev: Event, nbytes: int) -> None:
        frame = ev.frindex >> 3
        if self.bulk_frames and self.bulk_frames[-1][0] == frame:
            self.bulk_frames[-1][1] += nbytes
        else:
            self.bulk_frames.append([frame, nbytes])

    def _bulk_out(self, ev: Event):
        data = ev.buffer[:ev.length] if ev.buffer else b""
        self._count_frame(ev, len(data))
        self.received.append(bytes(data))
        self.pending += data
        return TransferStatus.COMPLETED, None

    def _bulk_in(self, ev: Event):
        if self.nak_when_empty and not self.pending:
            return "nak", None
        data = bytes(self.pending[:ev.length])
        del self.pending[:len(data)]
        self._count_frame(ev, len(data))
        return TransferStatus.COMPLETED, data

    def _intr_in(self, ev: Event):
        self.interrupt_polls += 1
        return TransferStatus.COMPLETED, bytes([self.interrupt_polls & 0xFF])


class MixDevice(LoopbackDevice):
    """LoopbackDevice (bulk 0x02 -> 0x81, NAK when empty) plus a second bulk
    OUT stream on 0x06 that is only counted, and `interrupts` interrupt IN
    endpoints 0x88, 0x89, ... at interval 1 answering 8 bytes (Phase 3c
    BW-mix). `polls[ep]` holds each poll's frame number; `stream_frames[ep]`
    the [frame, bytes] of each bulk OUT stream (2 and 6), merged as in
    bulk_frames; `sink` what arrived on 0x06."""

    def __init__(self, interrupts: int = 8, **kw):
        super().__init__(nak_when_empty=True, **kw)
        eps = (endpoint_descriptor(0x81, 2, 64) + endpoint_descriptor(0x02, 2, 64) +
               endpoint_descriptor(0x06, 2, 64) +
               b"".join(endpoint_descriptor(0x88 + i, 3, 8, 1) for i in range(interrupts)))
        self.configs = [configuration_descriptor(
            1, interface_descriptor(0, endpoints=3 + interrupts) + eps)]
        self.polls: Dict[int, List[int]] = {}
        self.stream_frames: Dict[int, List[List[int]]] = {2: [], 6: []}
        self.sink = bytearray()
        self.endpoints[(6, 0)] = self._sink_out
        for i in range(interrupts):
            self.polls[8 + i] = []
            self.endpoints[(8 + i, 1)] = self._make_poll(8 + i)

    def _make_poll(self, ep):
        def handler(ev: Event):
            self.polls[ep].append(ev.frindex >> 3)
            return TransferStatus.COMPLETED, bytes([ep]) + bytes(7)
        return handler

    def _stream_count(self, ep: int, ev: Event, nbytes: int) -> None:
        frames, frame = self.stream_frames[ep], ev.frindex >> 3
        if frames and frames[-1][0] == frame:
            frames[-1][1] += nbytes
        else:
            frames.append([frame, nbytes])

    def _bulk_out(self, ev: Event):
        self._stream_count(2, ev, ev.length if ev.buffer else 0)
        return super()._bulk_out(ev)

    def _sink_out(self, ev: Event):
        data = ev.buffer[:ev.length] if ev.buffer else b""
        self._stream_count(6, ev, len(data))
        self._count_frame(ev, len(data))
        self.sink += data
        return TransferStatus.COMPLETED, None


class VendorTestDevice(LoopbackDevice):
    """LoopbackDevice plus vendor requests that script control-pipe faults.

    bRequest 0x01 (OUT, no data): the first wValue attempts of each distinct
                                  wIndex fail with a transaction error.
    bRequest 0x02:                always STALLs.
    bRequest 0x03 (IN):           returns wValue bytes 0, 1, 2, ...
    bRequest 0x04:                NAKs forever (to test unplug mid-transfer).
    """

    def __init__(self, **kw):
        super().__init__(**kw)
        self.attempts: Dict[int, int] = {}

    def on_transfer(self, ev: Event, reply: Event) -> None:
        if ev.type == EventType.TRANSFER_REQUEST and ev.xfer_type == TransferType.SETUP \
                and ev.buffer and self.accepts(ev.address):
            bm, req, value, index, _ = struct.unpack("<BBHHH", ev.buffer[:8])
            if bm & 0x60 == 0x40 and req == 0x01:
                n = self.attempts.get(index, 0) + 1
                self.attempts[index] = n
                if n <= value:
                    self._respond(ev, reply, TransferStatus.ERRORED, None)
                    return
            if bm & 0x60 == 0x40 and req == 0x04:
                self.setup = bytes(ev.buffer[:8])
                self.data_done = False
                self.data_moved, self.in_data, self.out_data = 0, None, None
                self._respond(ev, reply, TransferStatus.COMPLETED, None)
                self.nak_forever = True
                return
        if ev.type == EventType.TRANSFER_REQUEST and ev.endpoint == 0 and \
                ev.xfer_type == TransferType.CONTROL and getattr(self, "nak_forever", False):
            reply.type = EventType.TRANSFER_REQUEST
            reply.pending = True
            reply.address, reply.endpoint = ev.address, ev.endpoint
            reply.xfer_type, reply.direction = ev.xfer_type, ev.direction
            reply.length, reply.max_pkt_size = ev.length, ev.max_pkt_size
            return
        if ev.type == EventType.TRANSFER_REQUEST and ev.xfer_type == TransferType.SETUP:
            self.nak_forever = False
        super().on_transfer(ev, reply)

    def request(self, bm, req, value, index, length, data, stage):
        if bm & 0x60 == 0x40:
            if req == 0x01:
                return TransferStatus.COMPLETED, None
            if req == 0x03:
                return TransferStatus.COMPLETED, bytes(i & 0xFF for i in range(value))[:length]
            return TransferStatus.STALLED, None
        return super().request(bm, req, value, index, length, data, stage)


class InterruptDevice(Device):
    """Vendor device with one interrupt IN endpoint per entry of `intervals`
    (addresses 0x81, 0x82, ...), each answering 8 bytes. `polls[ep]` records
    the controller frame index (FRINDEX) of every poll."""

    def __init__(self, intervals=(1, 8, 32, 255), **kw):
        eps = b"".join(endpoint_descriptor(0x81 + i, 3, 8, iv) for i, iv in enumerate(intervals))
        cfg = configuration_descriptor(1, interface_descriptor(0, endpoints=len(intervals)) + eps)
        super().__init__(configs=[cfg], **kw)
        self.intervals = list(intervals)
        self.polls: Dict[int, List[int]] = {1 + i: [] for i in range(len(intervals))}
        for ep in self.polls:
            self.endpoints[(ep, 1)] = self._make_handler(ep)

    def _make_handler(self, ep):
        def handler(ev: Event):
            self.polls[ep].append(ev.frindex)
            return TransferStatus.COMPLETED, bytes([ep, len(self.polls[ep]) & 0xFF]) + bytes(6)
        return handler
