"""A scriptable USB host, for testing the calculator in the device role.

CEmu's device-role model (``core/usb/usb.c``) talks to a host peer like this:

* The host sends ``TRANSFER_REQUEST`` events: a SETUP packet on endpoint 0
  (with an 8-byte buffer), the length of an OUT data packet on endpoint 0 or
  N, or an IN token on endpoint N (only answered when the endpoint is halted).
* When the calculator starts a DMA, the emulator sends a ``TRANSFER_REQUEST``
  with a buffer: IN data the device sends, or a request for the OUT data the
  device reads. The host must reply with a ``TRANSFER_RESPONSE`` (carrying
  the data, for OUT).
* The status stage (the device writing CXFIN) and a control STALL arrive as a
  ``TRANSFER_RESPONSE`` on endpoint 0, status COMPLETED or STALLED. So does a
  token sent to a halted endpoint.

The emulator only calls a host peer when it asks for a timer or when the
calculator acts, so the host keeps a 1 ms timer running while its script is
active and counts milliseconds by it. Each transaction (SETUP, OUT packet,
IN probe) starts on a timer tick, never as the reply to the calculator's
previous action, as on a real bus (see ``Host.tick``).

A script is a generator ``script(host)``. Every value it yields is the reply
to the most recent event (``None`` means no reply). It drives the host
through the helpers below with ``yield from``; for example::

    def script(host):
        yield from host.attach()
        status, data = yield from host.control(0x80, 6, 0x100, 0, 18)
"""
from __future__ import annotations

import struct
from typing import Callable, Generator, List, Optional, Tuple

from .device import Peer
from .protocol import Event, EventType, Speed, TimerMode, TransferStatus, TransferType

Script = Callable[["Host"], Generator[Optional[Event], Event, None]]


class Host(Peer):
    host = True
    # A real controller takes an OUT packet into its FIFO and the host is done;
    # here bulk_out ends when the program reads it.
    acks_into_fifo = False
    TICK_US = 1000

    def __init__(self, script: Script):
        super().__init__()
        self.script = script
        self.gen = None
        self.ms = 0
        self.timer_armed = False
        self.done = False
        self.address = 0
        self.results: dict = {}
        self.flags: dict = {}  # set by scenario requests, read by the script
        self.unexpected: List[str] = []
        self.in_queue: dict = {}  # endpoint -> IN packets that arrived before bulk_in
        # endpoint -> faults for its next device DMAs, in order: "drop" (never
        # answer it), "error" (answer with ERRORED) or "pass" (no fault). See wait().
        self.dma_faults: dict = {}
        self.fault_log: List[Tuple[str, int, int]] = []  # (fault, ms, endpoint)
        self.error: Optional[str] = None

    # -- event plumbing ---------------------------------------------------------
    def handle(self, ev: Event) -> Event:
        reply = Event(type=EventType.NO_EVENT, host=True, speed=Speed.FULL)
        if ev.type == EventType.SESSION_REQUEST:
            reply.type = EventType.SESSION_START
            return reply
        if ev.type == EventType.DESTROY:
            return reply
        if ev.type == EventType.TIMER:
            self.timer_armed = False
            self.ms += 1
        if ev.type == EventType.INIT:
            self.gen = self.script(self)
            ev = None  # the generator's first send must be None
        if self.gen is None or self.done:
            return reply
        try:
            action = self.gen.send(ev)
        except StopIteration:
            self.done = True
            return reply
        except Exception as e:  # a script bug: stop driving, report it
            self.done = True
            self.error = f"{type(e).__name__}: {e}"
            raise
        if action is not None:
            action.host, action.speed = True, Speed.FULL
            return action
        if not self.timer_armed:
            self.timer_armed = True
            reply.type = EventType.TIMER
            reply.timer_mode, reply.timer_us = TimerMode.ABSOLUTE, self.TICK_US
        return reply

    @staticmethod
    def _xfer(kind: EventType, endpoint: int, xfer_type: TransferType, direction: int,
              length: int, buffer: Optional[bytes] = None, address: int = 0,
              status: TransferStatus = TransferStatus.COMPLETED, mps: int = 64) -> Event:
        return Event(type=kind, address=address, endpoint=endpoint, xfer_type=xfer_type,
                     direction=direction, length=length, buffer=buffer, status=status,
                     max_pkt_size=mps)

    @staticmethod
    def _is_dma(ev: Event) -> bool:
        return ev is not None and ev.type == EventType.TRANSFER_REQUEST and ev.buffer is not None

    def _dma_reply(self, ev: Event, data: Optional[bytes] = None,
                   status: TransferStatus = TransferStatus.COMPLETED) -> Event:
        """Accept a device DMA: IN data (data None) or supply OUT data."""
        if ev.direction or status != TransferStatus.COMPLETED:
            return self._xfer(EventType.TRANSFER_RESPONSE, ev.endpoint, ev.xfer_type,
                              ev.direction, ev.length, address=ev.address,
                              status=status, mps=ev.max_pkt_size)
        data = bytes(data or b"")[:ev.length]
        return self._xfer(EventType.TRANSFER_RESPONSE, ev.endpoint, ev.xfer_type, 0,
                          len(data), buffer=data.ljust(ev.length, b"\0")[:ev.length] if data
                          else b"", address=ev.address, mps=ev.max_pkt_size)

    def wait(self, match: Callable[[Event], bool], timeout_ms: int, first: Optional[Event] = None):
        """Reply nothing until an event matches (returned) or the timeout (None).

        ``first`` is the event the caller's last yield received: it is checked
        before waiting, because the emulator answers some actions at once.
        A device DMA that does not match is answered (IN data accepted, OUT
        given zeros) and recorded in ``unexpected``, so the device never hangs
        on a transfer the script did not ask for.
        """
        deadline = self.ms + timeout_ms
        ev = first if first is not None else (yield None)
        while True:
            faults = self.dma_faults.get(ev.endpoint) if self._is_dma(ev) else None
            fault = faults.pop(0) if faults else "pass"
            if fault != "pass":
                self.fault_log.append((fault, self.ms, ev.endpoint))
                if fault == "drop":
                    ev = yield None
                else:
                    ev = yield self._dma_reply(ev, status=TransferStatus.ERRORED)
                continue
            if ev is not None and match(ev):
                return ev
            if self._is_dma(ev):
                ev = yield self._absorb(ev)
                continue
            if self.ms >= deadline:
                return None
            ev = yield None

    def _absorb(self, ev: Event) -> Event:
        """Answer a DMA the script is not waiting for: queue IN data for a
        later bulk_in, record anything else as unexpected."""
        if ev.direction and ev.endpoint:
            self.in_queue.setdefault(ev.endpoint, []).append(ev)
        else:
            self.unexpected.append(ev.describe())
        return self._dma_reply(ev)

    def until(self, condition: Callable[[], bool], timeout_ms: int):
        """Wait until condition() is true (True) or the timeout passes (False)."""
        deadline = self.ms + timeout_ms
        ev = None
        while not condition():
            if self._is_dma(ev):
                ev = yield self._absorb(ev)
                continue
            if self.ms >= deadline:
                return False
            ev = yield None
        return True

    def wait_halted(self, endpoint: int, timeout_ms: int):
        """Wait until the device has halted OUT endpoint ``endpoint``: here the
        device's REQ sync-halted says so (hw/physical_host.py asks GET_STATUS)."""
        return (yield from self.until(lambda: self.flags.get("halted"), timeout_ms))

    def tick(self):
        """Wait for the next timer tick, so the caller's next yield answers it.

        A host starts each transaction (SETUP, OUT packet, IN token) on a
        tick, never as the reply to the device's previous action: a real
        host cannot send a new SETUP while the device is still writing CXFIN.
        """
        yield from self.wait(lambda ev: ev.type == EventType.TIMER, 1000)

    def sleep(self, ms: int):
        """Let ``ms`` milliseconds of emulated time pass."""
        yield from self.wait(lambda ev: False, ms)

    # -- bus operations -----------------------------------------------------------
    def attach(self, settle_ms: int = 20):
        """Power the bus and reset the device, as dusb does."""
        yield from self.sleep(10)
        yield from self.tick()
        yield Event(type=EventType.POWER)
        yield from self.sleep(settle_ms)
        yield from self.tick()
        yield Event(type=EventType.RESET)
        yield from self.sleep(settle_ms)
        self.address = 0

    def control(self, bm: int, req: int, value: int, index: int, length: int,
                data: Optional[bytes] = None, timeout_ms: int = 500):
        """One control transfer. Returns (status, IN data or None).

        status is a TransferStatus, or None when the device never finished it.
        """
        setup = struct.pack("<BBHHH", bm, req, value, index, length)
        device_to_host = bool(bm & 0x80)
        yield from self.tick()
        ev = yield self._xfer(EventType.TRANSFER_REQUEST, 0, TransferType.SETUP, 0, 8, setup,
                              self.address)
        received = bytearray()
        payload = bytes(data or b"")[:length]
        if not device_to_host and length:
            yield from self.tick()
            ev = yield self._xfer(EventType.TRANSFER_REQUEST, 0, TransferType.CONTROL, 0,
                                  len(payload), None, self.address)

        def ep0(ev: Event) -> bool:
            return ev.endpoint == 0 and ev.type in (EventType.TRANSFER_REQUEST,
                                                    EventType.TRANSFER_RESPONSE)
        deadline = self.ms + timeout_ms
        while True:
            ev = yield from self.wait(ep0, max(deadline - self.ms, 0), first=ev)
            if ev is None:
                return None, bytes(received) if received else None
            if ev.type == EventType.TRANSFER_RESPONSE:  # status stage or STALL
                if ev.status == TransferStatus.COMPLETED and device_to_host:
                    return ev.status, bytes(received)
                return ev.status, None
            if self._is_dma(ev):
                if ev.direction:
                    received += ev.buffer[:ev.length]
                    ev = yield self._dma_reply(ev)
                else:
                    ev = yield self._dma_reply(ev, payload)
            else:
                ev = None  # anything else on ep0: ignore and keep waiting

    def bulk_out(self, endpoint: int, data: bytes, mps: int = 64, timeout_ms: int = 500,
                 zlp: bool = False):
        """Send data as packets of mps (a ZLP if data is empty, or after a
        last full packet when zlp is set). Returns the status."""
        chunks = [data[i:i + mps] for i in range(0, len(data), mps)] or [b""]
        if zlp and len(data) and len(data) % mps == 0:
            chunks.append(b"")
        def match(ev: Event, ep=endpoint) -> bool:
            return ev.endpoint == ep and (self._is_dma(ev) and not ev.direction or
                                          ev.type == EventType.TRANSFER_RESPONSE)
        ev = None
        for chunk in chunks:
            yield from self.tick()
            ev = yield self._xfer(EventType.TRANSFER_REQUEST, endpoint, TransferType.BULK, 0,
                                  len(chunk), None, self.address, mps=mps)
            if ev is not None and ev.type == EventType.TRANSFER_RESPONSE and \
                    ev.endpoint == endpoint:
                return ev.status  # halted endpoint
            if not chunk:
                ev = None  # the emulator echoes a ZLP back as a completed request
                continue
            ev = yield from self.wait(match, timeout_ms, first=ev)
            if ev is None:
                return None
            if ev.type == EventType.TRANSFER_RESPONSE:
                return ev.status
            ev = yield self._dma_reply(ev, chunk)
        return TransferStatus.COMPLETED

    def bulk_in(self, endpoint: int, length: int, timeout_ms: int = 500, mps: int = 64):
        """Collect IN data until length bytes or a short packet. Returns (status, data)."""
        received = bytearray()
        deadline = self.ms + timeout_ms

        def match(ev: Event, ep=endpoint) -> bool:
            return self._is_dma(ev) and ev.direction and ev.endpoint == ep
        ev = None
        queued = self.in_queue.get(endpoint, [])
        while len(received) < length:
            if queued:
                packet = queued.pop(0)
                received += packet.buffer[:packet.length]
                if packet.length < packet.max_pkt_size:
                    break
                continue
            ev = yield from self.wait(match, max(deadline - self.ms, 0), first=ev)
            if ev is None:
                return None, bytes(received)
            received += ev.buffer[:ev.length]
            short = ev.length < ev.max_pkt_size
            ev = yield self._dma_reply(ev)
            if short:
                break
        return TransferStatus.COMPLETED, bytes(received)

    def probe_in(self, endpoint: int):
        """Send an IN token; returns STALLED for a halted endpoint, else None."""
        yield from self.tick()
        ev = yield self._xfer(EventType.TRANSFER_REQUEST, endpoint, TransferType.BULK, 1, 64,
                              None, self.address)
        ev = yield from self.wait(lambda ev: ev.type == EventType.TRANSFER_RESPONSE and
                                  ev.endpoint == endpoint, 5, first=ev)
        return ev.status if ev is not None else None

    # -- standard requests ----------------------------------------------------------
    def get_descriptor(self, kind: int, index: int = 0, length: int = 255, langid: int = 0):
        return (yield from self.control(0x80, 0x06, kind << 8 | index, langid, length))

    def set_address(self, address: int):
        status, _ = yield from self.control(0x00, 0x05, address, 0, 0)
        if status == TransferStatus.COMPLETED:
            self.address = address
        return status

    def set_configuration(self, value: int):
        status, _ = yield from self.control(0x00, 0x09, value, 0, 0)
        return status

    def select_configuration(self, value: int):
        """set_configuration, also after transfers in another configuration
        (hw/physical_host.py must let go of the interface first)."""
        status = yield from self.set_configuration(value)
        self.in_queue.clear()  # packets of the old configuration
        return status

    def set_unknown_configuration(self, value: int):
        """set_configuration with a value that no descriptor has
        (hw/physical_host.py must go around the kernel)."""
        return (yield from self.set_configuration(value))

    def enumerate(self, address: int = 1):
        """Reset, read the device descriptor, address and configure the device.

        Returns (device descriptor, configuration descriptor) or (None, None).
        """
        yield from self.attach()
        status, head = yield from self.get_descriptor(1, length=8)
        if status != TransferStatus.COMPLETED or not head or len(head) < 8:
            self.results["enumerate"] = f"first GET_DESCRIPTOR: {status} {head!r}"
            return None, None
        if (yield from self.set_address(address)) != TransferStatus.COMPLETED:
            self.results["enumerate"] = "SET_ADDRESS failed"
            return None, None
        yield from self.sleep(2)
        status, device = yield from self.get_descriptor(1, length=18)
        if status != TransferStatus.COMPLETED or len(device or b"") != 18:
            self.results["enumerate"] = f"device descriptor: {status} {device!r}"
            return None, None
        status, head = yield from self.get_descriptor(2, length=9)
        total = struct.unpack_from("<H", head, 2)[0] if head and len(head) >= 4 else 0
        status, config = yield from self.get_descriptor(2, length=total)
        if status != TransferStatus.COMPLETED or len(config or b"") != total:
            self.results["enumerate"] = f"configuration descriptor: {status} {config!r}"
            return device, None
        self.results["enumerate"] = "ok"
        return device, config
