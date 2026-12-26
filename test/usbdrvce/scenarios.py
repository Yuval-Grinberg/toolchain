"""usbdrvce runtime test scenarios: a calculator program plus a USB peer.

``xfail`` maps a test id to the audit item it demonstrates. Those tests show a
known bug or doc mismatch on master. A fix removes its entry, and the test
then has to pass.
"""
from __future__ import annotations

import os
import tempfile
from dataclasses import dataclass, field
from typing import Callable, Dict, List, Optional

from cemu_usb_peer.cdc import CdcAcmDevice
from cemu_usb_peer.device import (Device, Fault, InterruptDevice, LoopbackDevice,
                                  MixDevice, VendorTestDevice, device_descriptor)
from cemu_usb_peer.host import Host
from cemu_usb_peer.protocol import Event, EventType
from cemu_usb_peer.msd import MsdDevice
from cemu_usb_peer.hub import Hub
from cemu_usb_peer.protocol import TransferStatus
from cemu_usb_peer.protocol import TransferType
from cemu_usb_peer.protocol import Speed

import perf


@dataclass
class Scenario:
    name: str
    program: str
    factory: Optional[Callable[[], object]] = None
    plug_at_start: bool = False
    plug_delay_ms: int = 300
    timeout_ms: int = 20000
    slice_ms: int = 20
    expected: List[str] = field(default_factory=list)
    xfail: Dict[str, str] = field(default_factory=dict)
    post_check: Optional[Callable] = None
    seed: Optional[int] = None  # override the runner's CEMU_SEED
    params: Dict[str, int] = field(default_factory=dict)  # answers to REQ param
    factories: Dict[str, Callable[[], object]] = field(default_factory=dict)  # REQ plug <name>
    # Launch the program this many times; param "run" is the launch index.
    # between_runs(ctx, run) is called after each DONE, before the next launch.
    runs: int = 1
    # Headless commands sent once before the first launch (e.g. flash-cycles).
    headless_setup: List[str] = field(default_factory=list)
    between_runs: Optional[Callable] = None
    # Phase 7: expected failures on real hardware only, each with a reason
    # (hw/run_hw_tests.py merges it with xfail).
    hw_xfail: Dict[str, str] = field(default_factory=dict)
    # Expected failures in CEmu only: what its model does, and hardware may not
    # (run_usb_tests.py merges it with xfail; the hardware report ignores it).
    cemu_xfail: Dict[str, str] = field(default_factory=dict)
    # What a person does for this scenario on a calculator: equipment and
    # how to answer its prompts (hw/run_hw_tests.py prepare, CHECKLIST.md).
    hw_steps: str = ""
    # On hardware: params that replace these in UTPARAM, and the PC host's
    # script when it differs from the CEmu one (hw/pc_host.py).
    hw_params: Dict[str, int] = field(default_factory=dict)
    hw_factory: Optional[Callable[[], object]] = None

    @property
    def needs_peer(self) -> bool:
        """True when the scenario needs a USB peer (a CEmu model, a gadget or a PC)."""
        return bool(self.factory or self.factories or self.plug_at_start)

    def on_request(self, ctx, word: str, arg: str) -> None:
        handler = REQUESTS.get(word)
        if handler is None:
            raise RuntimeError(f"{self.name}: unknown request {word!r}")
        handler(ctx, arg)


def _plug(ctx, arg):
    ctx.plug(ctx.factories[arg] if arg else None)


def _unplug(ctx, arg):
    ctx.unplug()


def _replug(ctx, arg):
    ctx.unplug()
    ctx.h.run(20)
    ctx.plug()


def _stall_set_address():
    """LoopbackDevice that STALLs the status stage of its first SET_ADDRESS, so
    enumeration fails after the host reserved an address."""
    d = LoopbackDevice()
    d.faults.append(Fault("stall", lambda ev: ev.xfer_type == TransferType.CONTROL
                          and d.setup is not None and d.setup[1] == 0x05))
    return d


def _child(port):
    """Loopback device that identifies its hub port through idProduct."""
    return LoopbackDevice(device_desc=device_descriptor(pid=0x1000 + port))


_hubs_made: List[Hub] = []  # every hub model of the current run, for the post-check log


def _hub(ports, populated):
    def make():
        hub = Hub(ports=ports, children={p: (lambda p=p: _child(p)) for p in populated})
        _hubs_made.append(hub)
        return hub
    return make


def _hub_request(ctx, arg):
    """REQ hub connect|disconnect|bounce|swap <port>"""
    action, port = arg.split()
    port = int(port)
    hub = ctx.model
    if action == "connect":
        hub.connect(port, _child(port))
    elif action == "disconnect":
        hub.disconnect(port)
    elif action == "bounce":
        # Connect, then disconnect right after the host has read the port
        # status reporting the connection: B4's window.
        hub.connect(port, _child(port))
        hub.after_port_status[port] = lambda h, p: h.disconnect(p.number)
    elif action == "swap":
        # Unplug the port's device, and plug another one (idProduct
        # 0x1100 + port) right after the host has read the status reporting
        # the disconnect: B4's window on a port that has a device.
        hub.disconnect(port)
        hub.after_port_status[port] = lambda h, p: h.connect(
            p.number, LoopbackDevice(device_desc=device_descriptor(pid=0x1100 + p.number)))
    else:
        raise RuntimeError(f"unknown hub request {arg!r}")


def _hub_post_check(ctx):
    if ctx.verbose:
        for hub in _hubs_made:
            for line in hub.log:
                print(f"    hub{hub.nports}:", line)
    _hubs_made.clear()
    yield from ()


def _dev_script(host, halt=False):
    """Host side of T-dev; see dev/src/main.c for the matching device side.
    With halt, the dev-halt scenario: configure, then only the halt test."""
    r = host.results
    done = TransferStatus.COMPLETED
    device, config = yield from host.enumerate(address=5)
    r["host.enumerated"] = (device is not None and config is not None and
                            device[8:12] == bytes([0x34, 0x12, 0x0C, 0xDE]),
                            host.results.get("enumerate"))
    if halt:
        status = yield from host.set_configuration(1)
        r["host.set_configuration"] = (status == done, status)
        yield from _dev_halt_script(host)
        return
    status, langids = yield from host.get_descriptor(3, 0, 255)
    status, product = yield from host.get_descriptor(3, 1, 255, langid=0x0409)
    text = product[2:].decode("utf-16-le", "replace") if product else None
    r["host.string_descriptor"] = (text == "usbdrvce test", f"{langids!r} {text!r}")
    status = yield from host.set_configuration(1)
    r["host.set_configuration"] = (status == done, status)
    status, data = yield from host.control(0x80, 0x08, 0, 0, 1)
    r["host.get_configuration"] = (status == done and data == b"\x01", f"{status} {data!r}")
    status, data = yield from host.control(0x80, 0x00, 0, 0, 2)
    r["host.get_status"] = (status == done and data is not None and len(data) == 2,
                            f"{status} {data!r}")
    # D23: the library STALLs GET_INTERFACE and SET_INTERFACE.
    status, data = yield from host.control(0x81, 0x0A, 0, 0, 1)
    r["host.get_interface"] = (status == done and data == b"\x00", f"{status} {data!r}")
    status, _ = yield from host.control(0x01, 0x0B, 0, 0, 0)
    r["host.set_interface_alt0"] = (status == done, status)
    status, data = yield from host.control(0xC0, 0x02, 0, 0, 4)
    r["host.vendor_in"] = (status == done and data == b"PONG", f"{status} {data!r}")
    status, _ = yield from host.control(0x40, 0x01, 0, 0, 4, b"\x01\x02\x03\x04")
    r["host.vendor_out"] = (status == done, status)
    status, data = yield from host.control(0xC0, 0x7F, 0, 0, 4)
    r["host.unknown_vendor_request_stalls"] = (status == TransferStatus.STALLED,
                                               f"{status} {data!r}")
    # The same for a request without a data stage: on the calculator (OS
    # 5.8.1) SET_INTERFACE and SET_CONTROL_LINE_STATE, which the library
    # STALLs in CEmu, completed; neither has a data stage.
    status, _ = yield from host.control(0x40, 0x7E, 0, 0, 0)
    r["host.unknown_vendor_nodata_stalls"] = (status == TransferStatus.STALLED, status)
    echoes = []
    for size in (1, 40, 64):
        payload = bytes((size + i) & 0xFF for i in range(size))
        status = yield from host.bulk_out(2, payload, timeout_ms=1000)
        st_in, data = yield from host.bulk_in(1, size, timeout_ms=1000)
        echoes.append(status == done and st_in == done and data == payload)
    r["host.bulk_echo"] = (all(echoes), echoes)
    r["host.no_unexpected_dma"] = (not host.unexpected, host.unexpected[:3])


BWDEV_CHUNK = 4096


def _bwdev_reference() -> bytes:
    """bwdev/src/main.c's make_reference()."""
    return bytes((i * 7 + (i >> 8) * 13 + 1) & 0xFF for i in range(BWDEV_CHUNK))


def _bwdev_rate(nbytes: int, ms: int) -> str:
    return f"{nbytes * 1000 // ms} B/s" if ms > 0 else "too fast to time"


_stale_first_results: dict = {}


def _stale_fifo_script(host):
    """Host side of stale-fifo: configure, then one bulk OUT packet to
    endpoint 2, which the calculator never schedules a transfer for."""
    r = host.results
    _stale_first_results.clear()
    _stale_first_results.update(r)
    host.results = r = _stale_first_results  # read again by the second host
    device, config = yield from host.enumerate(address=5)
    status = yield from host.set_configuration(1)
    r["host.enumerated"] = (device is not None and status == TransferStatus.COMPLETED, status)
    # The calculator never takes it: no completion to wait for.
    yield from host.bulk_out(2, bytes(range(64)), timeout_ms=200)


def _hsprobe_script(host):
    """Host side of hsprobe: enumerate and configure, nothing else (CEmu has
    no high speed, so this only checks the program's flow)."""
    yield from host.enumerate(address=7)
    yield from host.set_configuration(1)
    yield from host.sleep(200)


def _stale_fresh_script(host):
    """Second host of stale-fifo: 16 bytes of 0xA5 to endpoint 2, then a
    64-byte packet nobody takes before the host goes away (the unplug race).
    The post-check reads the last host: it carries the first one's results."""
    r = host.results
    r.update(_stale_first_results)
    device, config = yield from host.enumerate(address=6)
    status = yield from host.set_configuration(1)
    r["host.fresh_enumerated"] = (device is not None and status == TransferStatus.COMPLETED,
                                  status)
    yield from host.bulk_out(2, bytes([0xA5] * 16), timeout_ms=3000)
    yield from host.sleep(50)
    yield from host.bulk_out(2, bytes(range(64)), timeout_ms=200)


def _stream_wait_ready(host, timeout_ms: int = 60000):
    """The ready handshake (common/stream.h): poll vendor IN 0xC0/0x13 until
    the calculator answers 1, i.e. its first transfer is queued."""
    t0 = host.ms
    while host.ms - t0 < timeout_ms:
        status, data = yield from host.control(0xC0, 0x13, 0, 0, 1)
        if status == TransferStatus.COMPLETED and data == b"\x01":
            return True
        yield from host.sleep(10)
    return False


FRAME_BYTES = 320 * 240
_FRAME_OUT_BASE = bytes((i + (i >> 8) * 3) & 0xFF for i in range(FRAME_BYTES))
_FRAME_IN_BASE = [bytes((i * 7 + (i >> 8) + b * 85) & 0xFF for i in range(FRAME_BYTES))
                  for b in (0, 1)]


def _frame_out(f: int) -> bytes:
    """PC -> calculator frame f (frames/src/main.c): byte i is
    (i + (i >> 8) * 3 + f * 5) & 0xFF, f in bytes 0-3."""
    k = f * 5 & 0xFF
    body = _FRAME_OUT_BASE.translate(bytes((v + k) & 0xFF for v in range(256)))
    return f.to_bytes(4, "little") + body[4:]


def _frame_in(f: int) -> bytes:
    """calculator -> PC frame f: buffer f & 1's pattern, f in bytes 0-3."""
    return f.to_bytes(4, "little") + _FRAME_IN_BASE[f & 1][4:]


def _frames_script(host, frames: int):
    """Host side of the picture stream (frames/src/main.c): N frames of
    76800 bytes each way, each direction as one transfer after the ready
    answer, then the done request.  Rates are timed from the transfer's
    start (the calculator is ready then)."""
    r = host.results
    done = TransferStatus.COMPLETED
    device, config = yield from host.enumerate(address=5)
    r["host.enumerated"] = (device is not None and config is not None,
                            host.results.get("enumerate"))
    status = yield from host.set_configuration(1)
    r["host.set_configuration"] = (status == done, status)
    timeout = 10000 + 200 * frames

    ready = yield from _stream_wait_ready(host)
    r["host.frames_ready_out"] = (ready, "no ready answer")
    t0 = host.ms
    status = yield from host.bulk_out(2, b"".join(_frame_out(f) for f in range(frames)),
                                      timeout_ms=timeout)
    ms = host.ms - t0
    fps = f"{frames * 1000 / ms:.1f} frames/s" if ms > 0 else "too fast to time"
    r["host.frames_out"] = (status == done, f"{status}, {fps}, "
                            f"{_bwdev_rate(frames * FRAME_BYTES, ms)}")
    host.flags["frames_out_ms"] = ms

    ready = yield from _stream_wait_ready(host)
    r["host.frames_ready_in"] = (ready, "no ready answer")
    t0 = host.ms
    status, data = yield from host.bulk_in(1, frames * FRAME_BYTES, timeout_ms=timeout)
    ms = host.ms - t0
    good = sum(data[f * FRAME_BYTES:(f + 1) * FRAME_BYTES] == _frame_in(f)
               for f in range(frames)) if status == done else 0
    fps = f"{frames * 1000 / ms:.1f} frames/s" if ms > 0 else "too fast to time"
    r["host.frames_in"] = (good == frames, f"{good} of {frames} frames intact, {fps}, "
                           f"{_bwdev_rate(frames * FRAME_BYTES, ms)}")
    host.flags["frames_in_ms"] = ms
    # The program may still be reporting the IN stream: in CEmu its profile
    # request (usbtest_profile) spins without handling events until the
    # runner answers, which can outlast 500 ms (as bw-dev's vendor phase).
    status, _ = yield from host.control(0x40, 0x12, 0, 0, 0, timeout_ms=3000)
    r["host.frames_done"] = (status == done, status)


FRAMES_EXPECTED = ["frames.init", "frames.configured", "frames.host_polled", "frames.out_intact", "frames.in_sent",
                   "frames.host_finished", "host.enumerated", "host.set_configuration",
                   "host.frames_ready_out", "host.frames_out", "host.frames_ready_in",
                   "host.frames_in", "host.frames_done"]


def _bwdev_script(host, kib: int, burst: bool = False, sync: bool = False):
    """Host side of BW-dev (bwdev/src/main.c): kib KiB OUT then IN in 4 KiB
    chunks, then 64-byte vendor INs, then the done request. Rates are timed
    from the first chunk's completion (before it the calculator may still be
    waiting for [enter]), so they cover all but the first chunk. In CEmu the
    host sends one packet per millisecond: the rates mean nothing there.

    burst: after the first chunk, the rest goes as one transfer each way, so
    the PC queues it back to back instead of one 4 KiB transfer (and a gap)
    at a time; the calculator still takes it in 4 KiB transfers.  Then the
    calculator and usbdrvce, not the PC, set the rate.

    sync (param sync 1): wait for the calculator's ready answer before each
    stream; then nothing waits for [enter] and every chunk is timed, from
    the first transfer's start (burst sends the whole stream as one)."""
    r = host.results
    done = TransferStatus.COMPLETED
    ref = _bwdev_reference()
    chunks = kib // 4
    device, config = yield from host.enumerate(address=5)
    r["host.enumerated"] = (device is not None and config is not None, host.results.get("enumerate"))
    status = yield from host.set_configuration(1)
    r["host.set_configuration"] = (status == done, status)

    def chunk(n):
        return bytes([n & 0xFF, n >> 8]) + ref[2:]

    if sync:
        groups = [list(range(chunks))] if burst else [[n] for n in range(chunks)]
    else:
        groups = [[0], list(range(1, chunks))] if burst and chunks > 1 else [[n] for n in range(chunks)]
    timed = chunks if sync else chunks - 1

    sent, first = 0, None
    if sync:
        r["host.bwdev_ready_out"] = ((yield from _stream_wait_ready(host)), "no ready answer")
        first = host.ms
    for group in groups:
        status = yield from host.bulk_out(2, b"".join(chunk(n) for n in group),
                                          timeout_ms=5000 + 50 * len(group))
        if status != done:
            break
        sent += len(group)
        first = host.ms if first is None else first
    ms = host.ms - first if first is not None else 0
    r["host.bwdev_out"] = (sent == chunks, f"{sent} of {chunks} chunks, "
                           f"{_bwdev_rate(timed * BWDEV_CHUNK, ms)}")
    host.flags["bwdev_out_ms"] = ms

    good, first = 0, None
    if sync:
        r["host.bwdev_ready_in"] = ((yield from _stream_wait_ready(host)), "no ready answer")
        first = host.ms
    for group in groups:
        length = BWDEV_CHUNK * len(group)
        status, data = yield from host.bulk_in(1, length, timeout_ms=5000 + 50 * len(group))
        if status != done or len(data) != length:
            break
        first = host.ms if first is None else first
        good += sum(data[i * BWDEV_CHUNK:(i + 1) * BWDEV_CHUNK] == chunk(n)
                    for i, n in enumerate(group))
    ms = host.ms - first if first is not None else 0
    r["host.bwdev_in"] = (good == chunks, f"{good} of {chunks} chunks intact, "
                          f"{_bwdev_rate(timed * BWDEV_CHUNK, ms)}")
    host.flags["bwdev_in_ms"] = ms

    # The program answers ready again once it has reported the streams and
    # pumps events for this phase.  Before, a request could arrive while it
    # was still reporting: in CEmu its profile request (usbtest_profile)
    # spins without handling events until the runner answers, which can
    # outlast the 500 ms timeout (it depends on the runner's own speed), and
    # one request in 200 was lost.  A lost poll here is retried.
    r["host.bwdev_ready_vendor"] = ((yield from _stream_wait_ready(host)), "no ready answer")
    good, t0, bad = 0, host.ms, None
    for i in range(BWDEV_CONTROLS):
        status, data = yield from host.control(0xC0, 0x11, 0, 0, 64)
        ok = status == done and data == ref[:64]
        good += ok
        if not ok and bad is None:
            data = bytes(data or b"")
            diff = next((j for j in range(min(len(data), 64)) if data[j] != ref[j]), None)
            bad = (f"; first bad: #{i}, status {status}, {len(data)} bytes"
                   + (f", byte {diff} {data[diff]:02X} not {ref[diff]:02X}" if diff is not None else "")
                   + f", starts {data[:8].hex()}")
    ms = host.ms - t0
    rate = f"{BWDEV_CONTROLS * 1000 // ms} per second" if ms > 0 else "too fast to time"
    r["host.bwdev_vendor_in"] = (good == BWDEV_CONTROLS,
                                 f"{good} of {BWDEV_CONTROLS} intact, {rate}{bad or ''}")
    status, _ = yield from host.control(0x40, 0x12, 0, 0, 0)
    r["host.bwdev_done"] = (status == done, status)


BWDEV_CONTROLS = 200
BWDEV_4M_EXPECTED = ["bwdev.init", "bwdev.configured", "bwdev.host_polled", "bwdev.out_intact", "bwdev.in_sent",
                     "bwdev.host_finished", "bwdev.pool_intact", "host.enumerated",
                     "host.set_configuration", "host.bwdev_ready_out", "host.bwdev_out",
                     "host.bwdev_ready_in", "host.bwdev_in", "host.bwdev_ready_vendor", "host.bwdev_vendor_in",
                     "host.bwdev_done"]


def _dev_halt_script(host):
    r = host.results
    done = TransferStatus.COMPLETED
    # D13: the device halts its OUT endpoint with a receive pending.
    yield from host.wait_halted(2, 2000)
    status = yield from host.bulk_out(2, b"x", timeout_ms=50)
    r["host.halted_out_stalls"] = (status == TransferStatus.STALLED, status)
    status, _ = yield from host.control(0x02, 0x01, 0, 0x02, 0)  # CLEAR_FEATURE(HALT)
    r["host.clear_halt"] = (status == done, status)
    status = yield from host.bulk_out(2, b"after", timeout_ms=1000)
    st_in, data = yield from host.bulk_in(1, 5, timeout_ms=1000)
    # B20: on hardware the STALLed "x" stayed in the FIFO and came back here.
    r["host.bulk_after_clear_halt"] = (status == done and data == b"after",
                                       f"{status} {st_in} {data!r}")
    # B22: DATA1 then DATA0 again; a toggle held in reset would lose the first.
    echoes = []
    for payload in (b"two", b"three"):
        status = yield from host.bulk_out(2, payload, timeout_ms=1000)
        st_in, data = yield from host.bulk_in(1, len(payload), timeout_ms=1000)
        echoes.append(status == done and data == payload)
    r["host.toggle_after_clear_halt"] = (all(echoes), echoes)


def _dev_dma_script(host):
    """Host side of T-dev-dma (B6); see dev-dma/src/main.c."""
    r = host.results
    done, stalled = TransferStatus.COMPLETED, TransferStatus.STALLED
    device, config = yield from host.enumerate(address=6)
    r["host.enumerated"] = (device is not None and config is not None,
                            host.results.get("enumerate"))
    status = yield from host.set_configuration(1)
    r["host.set_configuration"] = (status == done, status)

    # The control data stage (the library's own GET_DESCRIPTOR answer).
    def descriptor_ok():
        status, data = yield from host.get_descriptor(1, length=18)
        return status == done and len(data or b"") == 18, f"{status} {data!r}"
    host.dma_faults[0] = ["error"]
    status, data = yield from host.control(0x80, 0x06, 0x200, 0, 255, timeout_ms=1000)
    r["host.cx_dma_error_stalls"] = (status == stalled, f"{status} {data!r}")
    r["host.cx_after_dma_error"] = yield from descriptor_ok()
    host.dma_faults[0] = ["drop"]
    status, data = yield from host.control(0x80, 0x06, 0x200, 0, 255, timeout_ms=1000)
    took = host.ms - host.fault_log[-1][1] if host.fault_log else None
    r["host.cx_dma_timeout_stalls"] = (status == stalled and took is not None and
                                       240 <= took <= 300,
                                       f"{status} {data!r} after {took} ms (expected ~250)")
    r["host.cx_after_dma_timeout"] = yield from descriptor_ok()
    # The same in the second packet of a longer answer (B30): string 2, 100 bytes.
    host.dma_faults[0] = ["pass", "error"]
    status, data = yield from host.get_descriptor(3, 2, 255, langid=0x0409)
    r["host.cx_second_dma_error_stalls"] = (status == stalled, f"{status} {data!r}")
    host.dma_faults[0] = ["pass", "drop"]
    status, data = yield from host.control(0x80, 0x06, 0x302, 0x0409, 255, timeout_ms=1000)
    r["host.cx_second_dma_timeout_stalls"] = (status == stalled, f"{status} {data!r}")
    host.dma_faults[0] = []
    status, data = yield from host.get_descriptor(3, 2, 255, langid=0x0409)
    r["host.cx_after_second_dma_faults"] = (status == done and len(data or b"") == 100,
                                            f"{status} {data!r}")

    # Bulk IN through _ExecuteDma; the device checks these (dev.bulk_*).
    acks = []
    for case, fault in ((1, "drop"), (2, "error"), (3, None)):
        if fault:
            host.dma_faults[1] = [fault]
        status, _ = yield from host.control(0x40, 0x03, case, 0, 0)
        acks.append(status)
        if fault:
            yield from host.sleep(400)
        else:
            st, data = yield from host.bulk_in(1, 8, timeout_ms=1000)
            r["host.bulk_after_dma_faults"] = (st == done and data == b"DMA-OK!\n",
                                               f"{st} {data!r}")
    r["host.commands_acked"] = (acks == [done] * 3, acks)

    # A bus reset ends the wait for a DMA at once.
    host.dma_faults[1] = ["drop"]
    logged = len(host.fault_log)
    yield from host.control(0x40, 0x03, 4, 0, 0)
    seen = yield from host.wait(lambda ev: len(host.fault_log) > logged, 200)
    yield from host.sleep(20)
    yield from host.tick()
    yield Event(type=EventType.RESET)
    device, config = yield from host.enumerate(address=7)
    status = None
    if device is not None:
        status = yield from host.set_configuration(1)
    r["host.enumerated_after_reset_during_dma"] = (
        len(host.fault_log) > logged and device is not None and status == done,
        f"drop seen {len(host.fault_log) > logged}, {host.results.get('enumerate')}, {status}")
    yield from host.sleep(50)
    yield from host.control(0x40, 0x03, 5, 0, 0)
    r["host.no_unexpected_dma"] = (not host.unexpected, host.unexpected[:3])
    r["host.faults_applied"] = ([f for f, _, _ in host.fault_log] ==
                                ["error", "drop", "error", "drop", "drop", "error", "drop"],
                                host.fault_log)


def _os_device_script(host):
    """os-device: enumerate and configure the calculator, nothing more."""
    r = host.results
    device, config = yield from host.enumerate(address=7)
    r["host.enumerated"] = (device is not None and config is not None,
                            host.results.get("enumerate"))
    status = yield from host.set_configuration(1)
    r["host.set_configuration"] = (status == TransferStatus.COMPLETED, status)


# epnum: the configurations of epnum/src/main.c, in the same order, as
# (name, [(endpoint address, max packet, works)]).  works None: not predicted
# by the library's code, so only shown (host.epnum_notes).  LOST: a real
# controller takes the packet, but the program never gets it.  An address: the
# read gets that endpoint's packet.
LOST = "lost"
_EPNUM_BASE = ("base", [(0x81, 64, True), (0x02, 64, True), (0x83, 8, True)])
EPNUM_LOW = [
    _EPNUM_BASE,
    ("ep5_ep6", [(0x81, 64, True), (0x02, 64, True), (0x85, 64, False), (0x06, 64, LOST)]),
    ("ep7_ep8", [(0x83, 64, True), (0x04, 64, True), (0x87, 64, False), (0x08, 64, LOST)]),
    ("in4_in7", [(0x84, 64, True), (0x02, 64, True), (0x87, 64, 0x84)]),
    ("type_after", [(0x81, 64, True), (0x02, 64, True), (0x85, 64, False)]),
    ("type_before", [(0x85, 64, False), (0x02, 64, True), (0x81, 64, True)]),
    ("two_7_8", [(0x08, 64, True), (0x87, 64, True)]),
    ("two_5_6", [(0x06, 64, True), (0x85, 64, True)]),
]
EPNUM_HIGH = [
    _EPNUM_BASE,
    ("in9", [(0x01, 64, True), (0x82, 64, True), (0x89, 8, False)]),
    ("out11", [(0x81, 64, False), (0x02, 64, LOST), (0x0B, 64, False)]),
    ("two_in9", [(0x01, 64, LOST), (0x89, 8, False)]),
    ("in9_to_12", [(0x01, 64, None), (0x82, 64, None)] + [(0x80 | n, 8, False) for n in range(9, 13)]),
    ("in13_to_15", [(0x01, 64, None), (0x82, 64, None)] + [(0x80 | n, 8, False) for n in range(13, 16)]),
    ("out9_to_12", [(0x81, 64, False), (0x02, 64, None)] + [(n, 64, False) for n in range(9, 13)]),
    ("out13_to_15", [(0x81, 64, None), (0x02, 64, None)] + [(n, 64, False) for n in range(13, 16)]),
]


# dev-desc: what dev-desc/src/main.c presents.
DESC_STRINGS = {2: 64, 3: 66, 4: 128, 5: 254}  # index -> bytes
DESC_CONFIG = 81
DESC_REPLY = 200


def _dev_desc_script(host):
    """Host side of T-dev-desc (B30): control IN data stages over 64 bytes."""
    r = host.results
    done = TransferStatus.COMPLETED
    device, config = yield from host.enumerate(address=5)
    r["host.enumerated"] = (device is not None and config is not None and device[17] == 2,
                            host.results.get("enumerate"))
    endpoints = b"".join(bytes([7, 5, (i // 2 + 1) | (i & 1) << 7, 2, 64, 0, 0]) for i in range(9))

    def config_ok(data, length):
        return (data is not None and len(data) == length and
                data[:6] == bytes([9, 2, DESC_CONFIG, 0, 1, 2])[:length] and
                data[18:] == endpoints[:max(length - 18, 0)])

    def got(status, data):
        return f"{status} {len(data or b'')} bytes {bytes(data or b'').hex()}"

    # 255: the host asks for more than there is, and a short packet ends it.
    for asked in (9, 64, 65, DESC_CONFIG, 255):
        status, data = yield from host.get_descriptor(2, 1, asked)
        r[f"host.config_asked_{asked}"] = (
            status == done and config_ok(data, min(asked, DESC_CONFIG)), got(status, data))
    # A multiple of 64, shorter than asked for, ends with a zero-length packet.
    for index, length in DESC_STRINGS.items():
        text = "".join(chr(ord("A") + (index - 2 + c) % 26) for c in range(1, length // 2))
        status, data = yield from host.get_descriptor(3, index, 255, langid=0x0409)
        r[f"host.string_{length}"] = (
            status == done and data == bytes([length, 3]) + text.encode("utf-16-le"),
            got(status, data))
    bad = []
    for i in range(50):
        status, data = yield from host.get_descriptor(2, 1, DESC_CONFIG)
        if status != done or not config_ok(data, DESC_CONFIG):
            bad.append((i, got(status, data)))
    r["host.config_50_times"] = (not bad, f"{len(bad)} bad, first {bad[:1]}")
    bad = []
    for i in range(20):
        status, data = yield from host.control(0xC0, 0x04, 0, 0, DESC_REPLY)
        if status != done or data != bytes(range(DESC_REPLY)):
            bad.append((i, got(status, data)))
    r["host.app_reply_200"] = (not bad, f"{len(bad)} bad, first {bad[:1]}")
    yield from host.control(0xC0, 0x06, 0, 0, 128)  # only measured: the "probe" notes
    status, data = yield from host.get_descriptor(1, length=18)
    r["host.control_still_works"] = (status == done and data == device, got(status, data))
    yield from host.control(0xC0, 0x05, 0, 0, 2)
    r["host.no_unexpected_dma"] = (not host.unexpected, host.unexpected[:3])


# dev-configs: what dev-configs/src/main.c presents, value -> (OUT, IN) endpoints.
CONFIG_ENDPOINTS = {1: (2, 1), 2: (1, 2), 7: (4, 3)}
CONFIG_ORDER = (1, 2, 7, 1, 7, 2, 1)
CONFIG_UNKNOWN = (3, 8)  # one between the values in use, one above them


def _dev_configs_script(host):
    """Host side of T-dev-configs (B29): select every configuration, and
    exchange data on its endpoints; values that do not exist are refused."""
    r = host.results
    done = TransferStatus.COMPLETED
    device, config = yield from host.enumerate(address=5)
    r["host.enumerated"] = (device is not None and config is not None and
                            device[17] == len(CONFIG_ENDPOINTS), host.results.get("enumerate"))

    def works(value):
        """The device reports this configuration and echoes on its endpoints."""
        status, data = yield from host.control(0x80, 0x08, 0, 0, 1)
        if status != done or data != bytes([value]):
            return False, f"GET_CONFIGURATION: {status} {data!r}"
        out, into = CONFIG_ENDPOINTS[value]
        for i in range(3):
            packet = bytes((value * 16 + i + n) & 0xFF for n in range(64))
            status = yield from host.bulk_out(out, packet)
            if status != done:
                return False, f"OUT {out}, packet {i}: {status}"
            status, data = yield from host.bulk_in(into, 64)
            if status != done or data != bytes([value]) + packet[1:]:
                return False, f"IN {into}, packet {i}: {status} {bytes(data or b'').hex()}"
        return True, ""

    host.min_timeout_ms = 5000  # a real host: nobody has to press a key
    for step, value in enumerate(CONFIG_ORDER, 1):
        status = yield from host.select_configuration(value)
        yield from host.sleep(10)
        result = (False, f"SET_CONFIGURATION: {status}")
        if status == done:
            result = yield from works(value)
        r[f"host.step{step}_configuration_{value}"] = result
        if step == 3:
            for unknown in CONFIG_UNKNOWN:
                status = yield from host.set_unknown_configuration(unknown)
                r[f"host.unknown_configuration_{unknown}_stalls"] = (
                    status == TransferStatus.STALLED, status)
                yield from host.sleep(10)
            r["host.refusal_changes_nothing"] = yield from works(value)
    yield from host.control(0xC0, 0x05, 0, 0, 2)
    r["host.no_unexpected_dma"] = (not host.unexpected, host.unexpected[:3])


def _epnum_script(host, cases):
    """Host side of T-epnum (B27): select each configuration, try every
    endpoint, and return to the first one (supported numbers only) after each,
    to see whether the damage lasts."""
    r = host.results
    done = TransferStatus.COMPLETED
    device, config = yield from host.enumerate(address=5)
    r["host.enumerated"] = (device is not None and config is not None and
                            device[17] == len(cases), host.results.get("enumerate"))

    def ready(value, timeout_ms):
        deadline = host.ms + timeout_ms
        while host.ms < deadline:
            status, data = yield from host.control(0xC0, 0x03, 0, 0, 2)
            if status == done and data == bytes([value, 1]):
                return True
            yield from host.sleep(50)
        return False

    def attempt(address, mps):
        """One packet: "ok", or what happened instead."""
        if address & 0x80:
            status, data = yield from host.bulk_in(address & 0x7F, mps, timeout_ms=200, mps=mps)
            if status == done and data == bytes([address]) * mps:
                return "ok"
            return f"{status} {len(data or b'')} bytes" + (f" from {data[0]:02X}" if data else "")
        status = yield from host.bulk_out(address, bytes([address]) * mps, timeout_ms=200)
        return "ok" if status == done else str(status)

    def as_documented(outcome, works):
        if works is LOST:
            return (outcome == "ok") == host.acks_into_fifo
        if isinstance(works, bool):
            return (outcome == "ok") == works
        return outcome.endswith(f" from {works:02X}")

    def run_case(value, timeout_ms=10000):
        """(configured, {address: outcomes}).  The endpoints that should work
        go again after the others, which must not have disturbed them."""
        eps = cases[value - 1][1]
        yield from host.control(0xC0, 0x03, value, 0, 2)  # B29: announce it first
        yield from host.sleep(10)  # CEmu can lose a SETUP right behind another request
        status = yield from host.select_configuration(value)
        if status != done or not (yield from ready(value, timeout_ms)):
            return False, {}
        outcomes = {}
        host.min_timeout_ms = 1000  # a real host: do not wait 30 s for the dead ones
        for again in (False, True):
            for address, mps, works in sorted(eps, key=lambda ep: ep[2] not in (True, None)):
                if not again or works in (True, None):
                    outcomes.setdefault(address, []).append((yield from attempt(address, mps)))
        host.min_timeout_ms = 5000
        return True, outcomes

    notes = {}
    # The first time, a person may still have to press [enter].
    order = [1] + [v for n in range(2, len(cases) + 1) for v in (n, 1)]
    previous = None
    for value in order:
        name, eps = cases[value - 1]
        configured, outcomes = yield from run_case(value, 10000 if previous else 120000)
        text = " ".join(f"{a:02X}:{'/'.join(o)}" for a, o in outcomes.items())
        test = f"host.base_after_{previous}" if value == 1 and previous else f"host.{name}"
        good = configured and all(
            works is None or all(as_documented(o, works) for o in outcomes[address])
            for address, _, works in eps)
        r[test] = (good, text if configured else "not configured, or the program did not answer")
        if any(works is None for _, _, works in eps):
            notes[name] = text
        previous = name
    r["host.epnum_notes"] = (True, notes)
    yield from host.control(0xC0, 0x03, 0xFF, 0, 2)


def _epnum_expected(cases):
    names = [name for name, _ in cases]
    return (["epnum.init", "epnum.all_cases_ran", "host.enumerated"] +
            [f"epnum.{n}_{what}" for n in names
             for what in ("accepted", "registers", "transfers", "own_packets")] +
            [f"host.{n}" for n in names] + [f"host.base_after_{n}" for n in names[1:]])


def _example_device_script(host):
    """A PC using the device_echo example: identify it, echo, select the
    configuration again (as a PC's driver does, D30), and echo again."""
    r = host.results
    done = TransferStatus.COMPLETED
    device, config = yield from host.enumerate(address=5)
    r["host.enumerated"] = (device is not None and config is not None and
                            device[8:12] == bytes([0x34, 0x12, 0x0C, 0xDE]),
                            host.results.get("enumerate"))
    status, product = yield from host.get_descriptor(3, 1, 255, langid=0x0409)
    text = product[2:].decode("utf-16-le", "replace") if product else None
    r["host.string_descriptor"] = (text == "Echo demo", f"{status} {text!r}")
    for test in ("host.example_echo", "host.example_echo_after_reconfigure"):
        status = yield from host.select_configuration(1)
        ok, log = status == done, [status]
        yield from host.sleep(10)
        for size in (1, 40, 63, 64, 64, 5):
            payload = bytes((size * 3 + i) & 0xFF for i in range(size))
            status = yield from host.bulk_out(2, payload, timeout_ms=1000)
            st_in, data = yield from host.bulk_in(1, 64, timeout_ms=1000)
            ok = ok and status == done and st_in == done and data == payload
            log.append((size, status, st_in, len(data or b"")))
        r[test] = (ok, log)
    r["host.no_unexpected_dma"] = (not host.unexpected, host.unexpected[:3])


# The last device of each kind that example-host-echo plugged.
_EXAMPLE_DEVICES: Dict[str, LoopbackDevice] = {}


def _example_device(kind: str, pid: int):
    def factory():
        d = LoopbackDevice(nak_when_empty=True, device_desc=device_descriptor(pid=pid))
        _EXAMPLE_DEVICES[kind] = d
        return d
    return factory


def _example_host_post_check(ctx):
    """What the devices got: both messages, and nothing for the wrong device."""
    got = b"".join(_EXAMPLE_DEVICES["echo"].received) if "echo" in _EXAMPLE_DEVICES else None
    want = b"Hello from the calculator!And hello again."
    yield "example.host_messages_received", "PASS" if got == want else "FAIL", repr(got)
    other = _EXAMPLE_DEVICES.get("other")
    ok = other is not None and not other.received
    yield "example.host_sends_nothing_to_others", "PASS" if ok else "FAIL", "" if ok else repr(other and other.received)


def _dev_post_check(ctx):
    host = ctx.model
    if not isinstance(host, Host):
        return
    if host.error:
        yield "host.script", "FAIL", host.error
    for test, result in host.results.items():
        if test.startswith("host."):
            ok, detail = result
            yield test, "PASS" if ok else "FAIL", "" if ok else str(detail)


def _sync_halted(ctx, arg):
    ctx.model.flags["halted"] = True


def _sync(ctx, arg):
    addr, label, window = arg.split()
    ctx.sync(int(addr, 16), label, int(window))


def _profile(ctx, arg):
    """REQ profile on|off <addr> <label> <stub>: see harness/libprofile.py."""
    import libprofile
    state, addr, label, stub = arg.split()
    if state == "on":
        if not hasattr(ctx, "lib_base"):
            ctx.lib_base, match = libprofile.find_base(ctx.h, int(stub, 16))
            ctx.lib_size = len(libprofile.text_bytes())
            if match < 0.8:
                raise RuntimeError(f"library base {ctx.lib_base:06X} matches only "
                                   f"{match:.0%} of usbdrvce.o: rebuild the object")
        ctx.h.cmd(f"pc-profile on {ctx.lib_base:06X} {ctx.lib_base + ctx.lib_size:06X}")
    else:
        path = os.path.join(ctx.workdir, f"{ctx.scenario}-{label}.prof")
        ctx.h.cmd(f"pc-profile save {path}")
        ctx.h.cmd("pc-profile off")
        with open(path, "rb") as f:
            data = f.read()
        # The file holds the profiled range, or the whole address space.
        lo = 0 if len(data) == ctx.lib_size * 4 else ctx.lib_base * 4
        per, text = libprofile.report(data[lo:lo + ctx.lib_size * 4], ctx.lib_base)
        with open(path[:-5] + "-profile.txt", "w") as f:
            f.write(text + "\n")
        ctx.profiles = getattr(ctx, "profiles", {})
        ctx.profiles[label] = per
        if ctx.verbose:
            print("\n".join(f"    {line}" for line in text.splitlines()))
    ctx.h.cmd(f"poke {int(addr, 16):06X} 01")


def _param(ctx, arg):
    name, addr, default = arg.split()
    ctx.param(name, int(addr, 16), int(default))


def _intr_post_check(ctx):
    """Polling gaps seen by the peer, in frames (FRINDEX >> 3, modulo 2048)."""
    models = [m for m in (ctx.server.models if ctx.server else []) if isinstance(m, InterruptDevice)]
    if not models:
        return
    dev = models[0]
    for ep, interval in zip(sorted(dev.polls), dev.intervals):
        expect = 1 << (interval.bit_length() - 1)  # rounded down to a power of two
        frames = [f >> 3 for f in dev.polls[ep]]
        gaps = [(b - a) % 2048 for a, b in zip(frames, frames[1:])]
        test = f"intr.ep{ep}_polled_every_{expect}_frames"
        # The program polls for about a second.
        if len(frames) < 900 // expect:
            yield test, "FAIL", f"only {len(frames)} polls (expected about {1000 // expect})"
            continue
        hist = {g: gaps.count(g) for g in sorted(set(gaps))}
        on_time = gaps.count(expect) / len(gaps)
        # Every poll should land exactly one interval after the previous one.
        # At interval 1 the next transfer is queued from the completion
        # callback, so a slow event loop can miss a frame: allow 5 %.
        ok = min(gaps) == expect and (on_time >= 0.95 if expect == 1 else max(gaps) == expect)
        yield (test, "PASS" if ok else "FAIL",
               f"bInterval {interval}: {len(frames)} polls, gaps {hist}")
        yield ("metric", f"ep{ep}_max_gap_frames", max(gaps), "frames", 0.0)
        yield ("metric", f"ep{ep}_on_time", round(1000 * on_time), "permille", 0.02)


def _fault(ctx, arg):
    """REQ fault <action> [ep=N] [dir=0|1] [type=bulk|control|interrupt] [after=N] [count=N]"""
    action, *opts = arg.split()
    kv = dict(o.split("=", 1) for o in opts)
    ep = int(kv["ep"]) if "ep" in kv else None
    direction = int(kv["dir"]) if "dir" in kv else None
    xtype = {"bulk": TransferType.BULK, "control": TransferType.CONTROL,
             "interrupt": TransferType.INTERRUPT}.get(kv.get("type", "bulk"))

    def match(ev):
        return (ev.xfer_type == xtype and (ep is None or ev.endpoint == ep)
                and (direction is None or ev.direction == direction))

    count = kv.get("count", "1")
    ctx.model.faults.append(Fault(action, match, None if count == "forever" else int(count),
                                  int(kv.get("after", "0"))))
    ctx.received_at_fault = len(getattr(ctx.model, "received", []))


def _bw_fill(n: int) -> bytes:
    """bw/src/main.c's fill(): a 24-bit LCG seeded with the size."""
    seed, out = n, bytearray(n)
    for i in range(n):
        seed = (seed * 75 + 74) & 0xFFFFFF
        out[i] = (seed >> 8) & 0xFF
    return bytes(out)


def _mix(ctx, arg):
    """REQ mix <k> <first frame> <last frame>: a BW-mix bulk window."""
    ctx.mix = getattr(ctx, "mix", []) + [tuple(int(x) for x in arg.split())]


# CEmu's budget (usb-bandwidth): 12 000 bit times a full-speed frame, a
# transaction costs (bytes + 13) * 8; an 8-byte interrupt IN 168, a 64-byte
# bulk packet 616.
def _bulk_left(polls: int) -> int:
    return (12000 - polls * 168) // 616 * 64


def _mix_post_check(ctx):
    """BW-mix (bw mode 3), from MixDevice's frame records in each window
    the program reported (REQ mix); the edge frames are partial."""
    dev = ctx.model
    if not isinstance(dev, MixDevice):
        return
    windows = getattr(ctx, "mix", [])
    if len(windows) != 4:
        yield "bwm.windows", "FAIL", f"{len(windows)} windows reported"
        return
    per_frame, polls = {}, {}
    for frame, n in dev.bulk_frames:
        per_frame[frame] = per_frame.get(frame, 0) + n
    for ep_polls in dev.polls.values():
        for f in ep_polls:
            polls[f] = polls.get(f, 0) + 1
    for k, a, b in windows:
        inside = [(a + 1 + i) % 2048 for i in range((b - a - 1) % 2048)]
        over = [f for f in inside if per_frame.get(f, 0) > _bulk_left(polls.get(f, 0))]
        yield (f"bwm.intr{k}_bulk_within_what_polls_leave", "PASS" if not over else "FAIL",
               f"{len(over)} frames over, e.g. {over[:3]}")
        # While a transfer is pending the controller should give bulk what
        # the polls leave; the frames with no bulk at all are the turnaround
        # between the OUT and the IN (the CPU's latency, reported).
        active = [f for f in inside if per_frame.get(f, 0)]
        moved = sum(per_frame[f] for f in active)
        room = sum(_bulk_left(polls.get(f, 0)) for f in active)
        yield (f"bwm.intr{k}_bulk_at_least_90pct_of_left",
               "PASS" if room and moved * 10 >= room * 9 else "FAIL",
               f"{moved} of {room} bytes in {len(active)} frames with bulk")
        ctx.metrics.append(perf.Metric(ctx.scenario,
                                       f"bwm/intr{k}_frames_without_bulk",
                                       float(len(inside) - len(active)), "frames", 1.0))
    yield ("bwm.peer_sink_intact", "PASS" if bytes(dev.sink) == _bw_fill(16384) else "FAIL",
           f"{len(dev.sink)} bytes")


def _sched(ctx, arg):
    """REQ sched <speed> <figures>: BW-sched's measurements (sched/src/main.c)."""
    ctx.sched = arg


# BW-sched: the library's periodic budget model (usbdrvce.s FS_SBP_PER_FRAME
# and the cost comments in _CreateEndpoint), in full-speed stuffed bit pairs.
SCHED_BUDGET = 4617


def _sched_cost(low: bool, out: bool, size: int) -> int:
    return 32 * size + (350 if out else 348) if low else 4 * size + 54


def sched_model(low: bool) -> List[int]:
    """What sched/src/main.c should measure: per_slot_in, per_slot_out,
    edge_in, edge_out, at_interval2, at_interval4 (30 addresses, 15 OUT)."""
    top = 8 if low else 64

    def per_slot(out):
        return SCHED_BUDGET // _sched_cost(low, out, top)

    def edge(out):
        left = SCHED_BUDGET - per_slot(out) * _sched_cost(low, out, top)
        sizes = [m for m in range(top + 1) if _sched_cost(low, out, m) <= left]
        return max(sizes) if sizes else 0
    return [min(per_slot(False), 30), min(per_slot(True), 15), edge(False), edge(True),
            min(2 * per_slot(False), 30), min(4 * per_slot(False), 30)]


SCHED_FS_TESTS = [
    'sched.unscheduled_endpoint_not_left',
    'sched.budget_intact_after_failures',
    'sched.replaced_endpoints_freed',
    'sched.fs_per_slot_in_matches_model',
    'sched.fs_per_slot_out_matches_model',
    'sched.fs_edge_in_matches_model',
    'sched.fs_edge_out_matches_model',
    'sched.fs_interval2_matches_model',
    'sched.fs_interval4_matches_model',
]


def _sched_post_check(ctx):
    got = getattr(ctx, "sched", None)
    if got is None:
        yield "sched.model", "FAIL", "no REQ sched"
        return
    speed, *figures = got.split()
    figures = [int(f) for f in figures]
    want = sched_model(speed == "ls")
    names = ["per_slot_in", "per_slot_out", "edge_in", "edge_out", "interval2", "interval4"]
    for name, g, w in zip(names, figures, want):
        yield f"sched.{speed}_{name}_matches_model", "PASS" if g == w else "FAIL", f"{g}, model {w}"


REQUESTS = {"plug": _plug, "unplug": _unplug, "replug": _replug, "fault": _fault,
            "sync": _sync, "param": _param, "hub": _hub_request,
            "sync-halted": _sync_halted, "profile": _profile, "sched": _sched, "mix": _mix}


def _ctrl_post_check(ctx):
    model = ctx.model
    faults = [f for f in getattr(model, "faults", []) if f.action == "error"]
    if not faults:
        yield ("ctrl.peer_fault_fired", "FAIL", "no control fault was requested")
        return
    f = faults[-1]
    yield ("ctrl.peer_fault_fired", "PASS" if f.fired == 1 else "FAIL",
           f"the data-stage fault saw {f.seen} matching transfers and fired {f.fired} times "
           f"(expected once)")


def _bulk_post_check(ctx):
    model = ctx.model
    if model is None:
        return []
    before = model.received[:getattr(ctx, "received_at_fault", len(model.received))]
    zlps = sum(1 for chunk in before if not chunk)
    yield ("bulk.peer_saw_two_zlps", "PASS" if zlps == 2 else "FAIL",
           f"{zlps} zero-length OUT packets (expected: explicit one + auto-terminate)")
    after = model.received[len(before):]
    yield ("bulk.peer_got_each_byte_once", "PASS" if sum(map(len, after)) == 0x5100 else "FAIL",
           f"after the fault the peer accepted {sum(map(len, after))} bytes in "
           f"{[len(c) for c in after]} for a 0x5100-byte transfer")


OS_LINK_TEXT = b"usbdrvce os link"  # os/src/main.c checks these bytes


def make_8xv(name: str, data: bytes, archived: bool = False) -> bytes:
    """A TI-83 Premium CE / TI-84 Plus CE AppVar file (.8xv)."""
    body = len(data).to_bytes(2, "little") + data
    entry = (b"\x0d\x00" + len(body).to_bytes(2, "little") + b"\x15" +
             name.encode("ascii").ljust(8, b"\0") + b"\x00" + (b"\x80" if archived else b"\x00") +
             len(body).to_bytes(2, "little") + body)
    header = b"**TI83F*\x1a\x0a\x00" + b"usbdrvce test".ljust(42, b"\0")
    return header + len(entry).to_bytes(2, "little") + entry + \
        (sum(entry) & 0xFFFF).to_bytes(2, "little")


# "sym_<name>" parameters a program asks for: the library's absolute
# symbols (fixed RAM addresses) from usbdrvce.o. In CEmu the runner answers
# REQ param with them; on the calculator (and --hw-mode) they go in UTPARAM.
PROGRAM_SYMBOLS = {"perf": ("freeList32Align32", "freeList64Align256"),
                   "bwdev": ("freeList32Align32", "freeList64Align256",
                             "tracePos", "traceEnd")}  # trace: only in a USBDRVCE_TRACE build


def symbol_params(program: str) -> Dict[str, int]:
    import libprofile
    out = {}
    for name in PROGRAM_SYMBOLS.get(program, ()):
        value = libprofile.absolute_symbol(name)
        if value is not None:
            out[f"sym_{name}"] = value
    return out


def _send_link_file(ctx, run):
    """Between the os scenario's runs: unplug the peer and send UOSLINK
    over the OS link. The second run checks that it arrived."""
    ctx.h.usb("disconnect", check=False)
    ctx.h.run(500)
    path = os.path.join(ctx.workdir, f"{ctx.scenario}-UOSLINK.8xv")
    with open(path, "wb") as f:
        f.write(make_8xv("UOSLINK", OS_LINK_TEXT))
    # P-os: emulated time for the OS to take the file over its own link,
    # compared between scenarios (os-none never ran the library). send-file
    # runs the emulator in 10 ms steps until the transfer ends, then 100 ms.
    start = ctx.stats()[0]
    ctx.h.send(path)
    ms = round((ctx.stats()[0] - start) / 48000) - 100
    ctx.metrics.append(perf.Metric(ctx.scenario, "os/link_send_ms", ms, "ms", 0.1))
    ctx.h.run(3000)


def _srl_host_post_check(ctx):
    model = ctx.model
    if not isinstance(model, CdcAcmDevice):
        return
    ok = model.baud == 115200
    yield ("srl.peer_baud", "PASS" if ok else "FAIL",
           "" if ok else f"line coding {model.line_coding.hex()}, requests {model.class_requests}")


def _srl_device_script(host):
    """srl-device: the host side of srl/src/main.c mode 1."""
    r = host.results
    done = TransferStatus.COMPLETED
    device, config = yield from host.enumerate(address=9)
    r["host.enumerated"] = (device is not None and device[4] == 2,
                            host.results.get("enumerate"))
    status = yield from host.set_configuration(1)
    r["host.set_configuration"] = (status == done, status)
    coding = (57600).to_bytes(4, "little") + bytes([0, 0, 8])
    status, _ = yield from host.control(0x21, 0x20, 0, 0, 7, coding)  # SET_LINE_CODING
    r["host.set_line_coding"] = (status == done, status)
    status, data = yield from host.control(0xA1, 0x21, 0, 0, 7)  # GET_LINE_CODING
    r["host.get_line_coding"] = (status == done and data == coding, f"{status} {data!r}")
    # srldrvce's ACM descriptor declares no capabilities (bmCapabilities 0)
    # and the library STALLs SET_CONTROL_LINE_STATE, which CDC allows.
    status, _ = yield from host.control(0x21, 0x22, 3, 0, 0)  # SET_CONTROL_LINE_STATE
    r["host.set_control_line_state_stalls"] = (status == TransferStatus.STALLED, status)
    status = yield from host.bulk_out(4, b"ping serial", timeout_ms=2000)
    st_in, data = yield from host.bulk_in(3, 11, timeout_ms=3000)
    r["host.serial_echo"] = (status == done and data == b"ping serial",
                             f"{status} {st_in} {data!r}")


def _frames(a: int, b: int) -> float:
    """Milliseconds between two FRINDEX values (125 us units, mod 0x4000)."""
    return ((b - a) & 0x3FFF) / 8


def _perf_post_check(ctx):
    """Bus-side enumeration timing from the peer's timeline (USB 2.0 §7.1.7):
    root-port reset at least 50 ms (TDRSTR), reset recovery at least 10 ms
    (TRSTRCY), SET_ADDRESS recovery at least 2 ms (TDSETADDR)."""
    model = ctx.model
    if model is None:
        return
    tl = model.timeline
    power = next((f for f, w in tl if w == "power"), None)
    reset = next((f for f, w in tl if w == "reset"), None)
    setups = [(i, f, w) for i, (f, w) in enumerate(tl) if w.startswith("setup ")]
    if power is None or reset is None or not setups:
        yield "perf.bus_timeline", "FAIL", f"timeline incomplete: {tl[:6]}"
        return
    pulse = _frames(power, reset)
    recovery = _frames(reset, setups[0][1])
    yield ("metric", "enum/reset_pulse_ms_x100", int(pulse * 100), "ms/100", 0)
    yield ("metric", "enum/reset_recovery_ms_x100", int(recovery * 100), "ms/100", 0)
    # BW-model (Phase 3c): CEmu holds the bus to its per-frame budget. A
    # full-speed frame carries at most 19 bulk packets of 64 bytes (USB 2.0
    # Table 5-9); a 20 KiB transfer needs 17 frames.
    frames = getattr(model, "bulk_frames", None)
    if frames:
        busiest = max(n for _, n in frames)
        yield ("perf.bus_bulk_bytes_per_frame_at_most_1216",
               "PASS" if 18 * 64 <= busiest <= 19 * 64 else "FAIL",
               f"busiest frame {busiest} bytes ({busiest / 64:g} packets)")
        yield ("metric", "bus/bulk_bytes_busiest_frame", busiest, "bytes", 0)
        out = next((m for m in ctx.metrics if m.id == "bulk/out_20480"), None)
        if out is not None:
            ms = out.value / 48000
            yield ("perf.bus_bulk_20480_takes_16ms_or_more", "PASS" if ms >= 16 else "FAIL",
                   f"{ms:.1f} ms")
    yield ("perf.reset_pulse_at_least_50ms", "PASS" if pulse >= 50 else "FAIL", f"{pulse} ms")
    yield ("perf.reset_recovery_at_least_10ms", "PASS" if recovery >= 10 else "FAIL",
           f"{recovery} ms")
    # "setup <bmRequestType><bRequest>...": bRequest 05 is SET_ADDRESS
    set_address = next(((i, f) for i, f, w in setups if w.split()[1][2:4] == "05"), None)
    if set_address is not None:
        i = set_address[0]
        status = next((f for f, w in tl[i + 1:] if w.startswith("ep0 ")), None)
        nxt = next((f for f, w in tl[i + 1:] if w.startswith("setup ")), None)
        if status is not None and nxt is not None:
            gap = _frames(status, nxt)
            yield ("metric", "enum/set_address_recovery_ms_x100", int(gap * 100), "ms/100", 0)
            yield ("perf.set_address_recovery_at_least_2ms", "PASS" if gap >= 2 else "FAIL",
                   f"{gap} ms")
    if ctx.verbose:
        for f, w in tl[:40]:
            print(f"    timeline {f:5d} {w}")


MSD_BLOCKS = 8192  # msd/src/main.c expects this layout


def msd_image() -> bytes:
    """8192 blocks; byte i of block b is (b * 31 + i) & 0xFF. Block 0 is an MBR
    with type 0x0C at 2048 (4096 blocks) and type 0x83 at 6144 (2048 blocks)."""
    image = bytearray(MSD_BLOCKS * 512)
    for b in range(MSD_BLOCKS):
        image[b * 512:(b + 1) * 512] = bytes((b * 31 + i) & 0xFF for i in range(512))
    mbr = bytearray(512)
    for n, (kind, first, size) in enumerate(((0x0C, 2048, 4096), (0x83, 6144, 2048))):
        e = 446 + 16 * n
        mbr[e + 4] = kind
        mbr[e + 8:e + 12] = first.to_bytes(4, "little")
        mbr[e + 12:e + 16] = size.to_bytes(4, "little")
    mbr[510:512] = b"\x55\xaa"
    image[:512] = mbr
    return bytes(image)


def _msd_device():
    fd, path = tempfile.mkstemp(prefix="usbtest-msd-", suffix=".img")
    with os.fdopen(fd, "wb") as f:
        f.write(msd_image())
    return MsdDevice(path)


def _msd_post_check(ctx):
    model = ctx.model
    if not isinstance(model, MsdDevice):
        return
    if model.image.closed:  # the peer was destroyed (an unplug) before the check
        yield "msd.peer_has_written_blocks", "FAIL", "the disk image was already closed"
        return
    model.image.flush()
    model.image.seek(100 * 512)
    written = model.image.read(1024)
    expected = bytes((0xA5 ^ i ^ (i >> 8)) & 0xFF for i in range(1024))
    ok = written == expected
    yield ("msd.peer_has_written_blocks", "PASS" if ok else "FAIL",
           "" if ok else "blocks 100-101 in the image differ from what was written")
    model.image.seek(0)
    untouched = model.image.read()
    reference = bytearray(msd_image())
    reference[100 * 512:102 * 512] = expected
    ok = untouched == bytes(reference)
    yield ("msd.peer_rest_untouched", "PASS" if ok else "FAIL",
           "" if ok else "blocks other than 100-101 changed")
    os.unlink(model.image.name)


ALL: List[Scenario] = [
    Scenario(
        name="stale",
        program="stale",
        # B9: the stale RX FIFO status came from a CEmu bug (IN requests from
        # the OS link raised OUT FIFO status), fixed in CEmu 47eb0a88. The
        # test stays as a guard; real hardware is checked separately.
        expected=["stale.no_fifo_events_unplugged", "stale.survived"],
        hw_steps=('B9. Send the program with TI Connect CE (that transfer is the point; usbipd must not hold the calculator), unplug the cable, then run the program at once. Save UTLOG as output/stale-UTLOG.8xv.'),
    ),
    Scenario(
        # B9 for real: a bulk OUT packet nobody takes stays in FIFO 1 while
        # the host goes away and the library restarts (device role).
        name="stale-fifo",
        program="stale",
        params={"mode": 1},
        factory=lambda: Host(_stale_fifo_script),
        factories={"fresh": lambda: Host(_stale_fresh_script)},
        post_check=_dev_post_check,
        # B9 (fixed on this branch): usb_Init resets the FIFOs and clears
        # their status, and _ExecuteDma ignores status with no root device.
        expected=["stale.dev_init", "stale.dev_configured", "stale.dev_packet_left",
                  "stale.dev_init_clears_status", "stale.dev_events_after_reinit",
                  "stale.dev_first_transfer_gets_new_data", "stale.dev_unplug_race",
                  "stale.survived",
                  "host.enumerated", "host.fresh_enumerated"],
    ),
    Scenario(
        name="init",
        program="init",
        expected=["init.returns_success", "init.role_changed_during_init", "init.ms_to_cycles",
                  "init.cycle_counter_advances", "init.counter_rate", "init.handle_events_idle",
                  "init.system_after_cleanup", "init.reinit", "init.null_callback",
                  "init.timer3_interrupt_is_system_error", "init.handle_events_after_cleanup_is_system",
                  "init.timer3_handle_events_is_system_error", "init.masked_idle_not_dispatched"],
        xfail={
            "init.handle_events_after_cleanup_is_system": "D29",
            "init.timer3_handle_events_is_system_error": "D29",
        },
        hw_steps=('Plug the calculator into the PC with its cable before you start the program (usbipd must not be attaching it to WSL): the init.masked_idle_not_dispatched check needs the cable, which raises the device Idle and Wakeup interrupts.'),
    ),
    Scenario(
        name="enum",
        program="enum",
        factory=lambda: LoopbackDevice(),
        factories={"loopback": lambda: LoopbackDevice(),
                   "stall_set_address": _stall_set_address},
        timeout_ms=120000,
        expected=["enum.enabled", "enum.address_assigned", "enum.speed_full",
                  "enum.root_hub_parent", "enum.reset_is_async", "enum.rereset_enabled",
                  "enum.descriptor_after_rereset", "enum.disable_root_child",
                  "enum.disabled_event", "enum.address_zero_after_disable",
                  "enum.replug_140_times", "enum.set_address_stall_not_enabled",
                  "enum.address_released_after_failed_set_address"],
        xfail={
            "enum.reset_is_async": "D10: documented only, F14 not in this effort (decision 2026-12-19)",
        },
    ),
    Scenario(
        # A replug while the application does not call usb_HandleEvents.
        name="replug",
        program="replug",
        factory=lambda: LoopbackDevice(),
        expected=["replug.host_role", "replug.enabled", "replug.busy_enabled", "replug.busy_enabled_answers",
                  "replug.busy_disabled", "replug.busy_disabled_answers",
                  "replug.busy_adapter", "replug.busy_adapter_answers", "replug.no_masked_events"],
        hw_steps=("Needs a USB device that enumerates (flash drive, keyboard, mouse) and a "
                  "USB OTG adapter for it (the kind that makes the calculator the host, "
                  "with the ID pin grounded; not a computer, not a plain cable). Start with "
                  "nothing plugged into the "
                  "calculator. At \"REQ plug\", plug the adapter with the device in. "
                  "At \"REQ replug device\", unplug only the device from the adapter and "
                  "plug it back, then press [enter]. At \"REQ replug adapter\", pull the "
                  "adapter (with the device) out of the calculator and plug it back, then "
                  "press [enter]. The program handles no USB events while a replug "
                  "prompt waits: that is the case under test (B19)."),
        timeout_ms=20000,
    ),
    Scenario(
        name="ctrl",
        program="ctrl",
        factory=lambda: VendorTestDevice(),
        expected=["ctrl.no_errors_retries_1", "ctrl.one_error_retries_2",
                  "ctrl.retries_1_is_one_attempt", "ctrl.retries_is_total_attempts",
                  "ctrl.last_attempt_succeeds", "ctrl.retries_0_is_forever", "ctrl.retry_forever",
                  "ctrl.retry_after_partial_progress", "ctrl.peer_fault_fired",
                  "ctrl.stall_is_failed", "ctrl.pipe_usable_after_stall", "ctrl.in_short_transferred",
                  "ctrl.schedule", "ctrl.nak_pending", "ctrl.unplug_no_device", "ctrl.disconnected",
                  "ctrl.replugged"],
        post_check=_ctrl_post_check,
    ),
    Scenario(
        name="event",
        program="event",
        factory=lambda: LoopbackDevice(),
        expected=["event.connected_seen", "event.ignore_is_not_an_error",
                  "event.ignored_event_not_repeated", "event.debug_events_delivered"],
    ),
    Scenario(
        name="timer",
        program="timer",
        expected=["timer.not_early", "timer.one_shot_fires", "timer.one_shot_on_time",
                  "timer.one_shot_once", "timer.wait_for_events_wakes", "timer.repeat_in_handler",
                  "timer.repeat_no_drift", "timer.restart_in_handler", "timer.stop_self_in_handler",
                  "timer.stop_cancels", "timer.expiry_order", "timer.handler_error_returned",
                  "timer.cleanup_disarms"],
        timeout_ms=30000,
    ),
    Scenario(
        name="bulk",
        program="bulk",
        factory=lambda: LoopbackDevice(nak_when_empty=True),
        expected=["bulk.configured", "bulk.endpoints", "bulk.ep_device", "bulk.ep_address",
                  "bulk.ep_type", "bulk.ep_mps", "bulk.ep_flags_default", "bulk.len_1", "bulk.len_63", "bulk.len_64",
                  "bulk.len_65", "bulk.len_512", "bulk.page_crossing", "bulk.len_4096_unaligned",
                  "bulk.len_20k_one_qtd", "bulk.len_over_one_qtd", "bulk.zlp_out",
                  "bulk.flags_roundtrip", "bulk.auto_terminate_128",
                  "bulk.host_halt_idle", "bulk.host_clear_halt_idle",
                  "bulk.echo_after_halt_clear", "bulk.host_halt_pending_refused",
                  "bulk.pending_in_completes",
                  "bulk.retry_after_partial_progress", "bulk.peer_saw_two_zlps",
                  "bulk.peer_got_each_byte_once"],
        post_check=_bulk_post_check,
        xfail={
        },
        timeout_ms=30000,
    ),
    Scenario(
        name="timing",
        program="timing",
        expected=["timing.empty_window_is_zero", "timing.spin_1ms", "timing.pump_10ms_matches",
                  "timing.param_roundtrip", "timing.usb_counter_is_cpu_clock"],
    ),
    Scenario(
        # Phase 7 H-core / F9: the OS jump-table entries for VBUS power.
        name="hwcheck",
        program="hwcheck",
        expected=["hwcheck.enable_vbus_supply", "hwcheck.disable_vbus_supply",
                  "hwcheck.boot_entries_are_jumps"],
        timeout_ms=10000,
    ),
    Scenario(
        # D3: the shipped timer example finishes by itself.
        name="example-timer",
        program="example-timer",
        expected=["example.timer_terminates"],
        timeout_ms=30000,
    ),
    Scenario(
        # The shipped device example, which the documentation quotes.
        name="example-device-echo",
        program="example-device-echo",
        factory=lambda: Host(_example_device_script),
        expected=["example.device_echo_no_error", "host.enumerated", "host.string_descriptor",
                  "host.example_echo", "host.example_echo_after_reconfigure",
                  "host.no_unexpected_dma"],
        post_check=_dev_post_check,
    ),
    Scenario(
        # The shipped host example, which the documentation quotes.
        name="example-host-echo",
        program="example-host-echo",
        factories={"echo": _example_device("echo", 0xDE0C),
                   "other": _example_device("other", 0x5678)},
        expected=["example.host_echo", "example.host_other_device_refused",
                  "example.host_echo_after_replug", "example.host_no_error",
                  "example.host_messages_received", "example.host_sends_nothing_to_others"],
        post_check=_example_host_post_check,
        timeout_ms=30000,
    ),
    Scenario(
        name="intr",
        program="intr",
        factories={
            "intr": lambda: InterruptDevice(),
            "isoc": lambda: LoopbackDevice(isoc=True),
        },
        expected=["intr.configured", "intr.interval_rounding", "intr.transfers_complete",
                  "intr.poll_skips_empty_periodic_list", "frame.advances_once_per_ms", "frame.low_bits_zero_at_full_speed",
                  "intr.flsz0_init", "intr.flsz0_set_configuration_is_schedule_full",
                  "intr.flsz0_device_usable_after_failure",
                  "isoc.set_configuration_with_isoc_in_alt0",
                  "intr.ep1_polled_every_1_frames", "intr.ep2_polled_every_8_frames",
                  "intr.ep3_polled_every_32_frames", "intr.ep4_polled_every_128_frames"],
        post_check=_intr_post_check,
        xfail={
            "isoc.set_configuration_with_isoc_in_alt0": "D4",
        },
        timeout_ms=30000,
    ),
    Scenario(
        # P-os control: the same OS link send when the library never ran.
        name="os-none",
        program="os",
        params={"mode": 3},
        runs=2,
        between_runs=_send_link_file,
        expected=["os.link_after_cleanup"],
    ),
    Scenario(
        # R5: the OS link works after usb_Init/usb_Cleanup with nothing attached.
        name="os-idle",
        program="os",
        params={"mode": 0},
        runs=2,
        between_runs=_send_link_file,
        expected=["os.init", "os.link_after_cleanup"],
        hw_steps=('No PC script. Run the program once with no cable plugged in; save UTLOG as output/os-idle-run0-UTLOG.8xv. Send UOSLINK.8xv and run1/UTPARAM.8xv with TI Connect CE (usbipd must not hold the calculator), unplug, run the program again and save UTLOG as output/os-idle-run1-UTLOG.8xv.'),
    ),
    Scenario(
        # R5: ... and after a host-role session with a device enumerated.
        name="os-host",
        program="os",
        factory=lambda: LoopbackDevice(),
        params={"mode": 1},
        runs=2,
        between_runs=_send_link_file,
        expected=["os.init", "os.device_enabled", "os.host_echo", "os.link_after_cleanup"],
    ),
    Scenario(
        # R5: ... and after a device-role session (the OS link is device role too).
        name="os-device",
        program="os",
        factory=lambda: Host(_os_device_script),
        params={"mode": 2},
        runs=2,
        between_runs=_send_link_file,
        expected=["os.init", "os.device_configured", "host.enumerated",
                  "host.set_configuration", "os.link_after_cleanup"],
        post_check=_dev_post_check,
        hw_steps=('Run 1: as for dev, with `pc_host.py os-device`; the program exits after usb_Cleanup. Save its UTLOG as output/os-device-run0-UTLOG.8xv. Then `usbipd detach --busid <id>` in Windows so TI Connect CE gets the calculator back, send UOSLINK.8xv and run1/UTPARAM.8xv with TI Connect CE, and run the program again (nothing to plug): it checks UOSLINK arrived. Save UTLOG as output/os-device-run1-UTLOG.8xv.'),
    ),
    Scenario(
        name="perf",
        program="perf",
        factory=lambda: LoopbackDevice(nak_when_empty=True),
        expected=["perf.init", "perf.enabled", "perf.configured", "perf.bulk_in_64",
                  "perf.bulk_in_512", "perf.bulk_in_4096", "perf.bulk_in_20480",
                  "perf.bulk_in_21504", "perf.heap_in_64_done", "perf.heap_in_21504_done",
                  "perf.bus_bulk_bytes_per_frame_at_most_1216",
                  "perf.bus_bulk_20480_takes_16ms_or_more",
                  "perf.reset_pulse_at_least_50ms",
                  "perf.reset_recovery_at_least_10ms", "perf.set_address_recovery_at_least_2ms"],
        post_check=_perf_post_check,
        timeout_ms=60000,
    ),
    Scenario(
        # Phase 3c BW-bulk: host-role bulk throughput against the full-speed
        # ceiling (needs the bus-limited CEmu, usb-bandwidth).
        name="bw-bulk",
        program="bw",
        factory=lambda: LoopbackDevice(nak_when_empty=True),
        expected=["bw.init", "bw.enabled", "bw.configured", "bw.data_64", "bw.data_1216",
                  "bw.data_1217", "bw.data_4096", "bw.data_4097_odd", "bw.data_4096_cross",
                  "bw.data_20480", "bw.data_20481_odd", "bw.data_32768",
                  "bw.out_20480_at_least_90pct", "bw.in_20480_at_least_90pct",
                  "bw.out_20481_odd_at_least_90pct", "bw.in_20481_odd_at_least_90pct",
                  "bw.out_32768_at_least_90pct", "bw.in_32768_at_least_90pct"],
        timeout_ms=60000,
    ),
    Scenario(
        # Phase 3c BW-queue: queued small transfers against blocking ones.
        name="bw-queue",
        program="bw",
        factory=lambda: LoopbackDevice(nak_when_empty=True),
        params={"mode": 1},
        expected=["bw.init", "bw.enabled", "bw.configured", "bwq.data_64_depth0",
                  "bwq.data_64_depth1", "bwq.data_64_depth2", "bwq.data_64_depth4",
                  "bwq.queued_64_depth2_not_slower", "bwq.queued_64_depth4_not_slower",
                  "bwq.data_512_depth0", "bwq.data_512_depth1", "bwq.data_512_depth2",
                  "bwq.data_512_depth4", "bwq.queued_512_depth2_not_slower",
                  "bwq.queued_512_depth4_not_slower"],
        timeout_ms=120000,
    ),
    Scenario(
        # Phase 3c BW-ctrl: control transfers against USB 2.0 Table 5-2.
        name="bw-ctrl",
        program="bw",
        factory=lambda: VendorTestDevice(nak_when_empty=True),
        params={"mode": 2},
        expected=["bw.init", "bw.enabled", "bw.configured", "bwc.data_64_depth0",
                  "bwc.data_64_depth1", "bwc.data_64_depth4", "bwc.data_64_depth13",
                  "bwc.depth0_at_most_13_per_frame", "bwc.depth1_at_most_13_per_frame",
                  "bwc.depth4_at_most_13_per_frame", "bwc.depth13_at_most_13_per_frame",
                  "bwc.queued_depth4_not_slower", "bwc.queued_depth13_not_slower",
                  "bwc.data_1024", "bwc.data_4096"],
        timeout_ms=60000,
    ),
    Scenario(
        # Throughput investigation step 3: bw-dev with the lean wait loop
        # (param tight), the rate the library allows when the app only pumps
        # events.  Run with a USBDRVCE_TRACE library for the per-packet trace.
        name="bw-dev-tight",
        program="bwdev",
        factory=lambda: Host(lambda host: _bwdev_script(host, 16)),
        params={"kib": 16, "tight": 1},
        hw_params={"kib": 256, "sync": 1, "tight": 1},
        hw_factory=lambda: Host(lambda host: _bwdev_script(host, 256, sync=True)),
        hw_steps=("As bw-dev (pc_host.py bw-dev), with the lean wait loop."),
        post_check=_dev_post_check,
        expected=["bwdev.init", "bwdev.configured", "bwdev.out_intact", "bwdev.in_sent",
                  "bwdev.host_finished", "host.enumerated", "host.set_configuration",
                  "host.bwdev_out", "host.bwdev_in", "host.bwdev_ready_vendor", "host.bwdev_vendor_in", "host.bwdev_done",
                  "bwdev.pool_intact"],
        timeout_ms=120000,
    ),
    Scenario(
        # Throughput investigation step 0 (R6): the speed the port negotiates.
        name="hsprobe",
        program="hsprobe",
        factory=lambda: Host(_hsprobe_script),
        params={"hs": 0},
        hw_params={"hs": 0, "hold_ms": 15000},
        hw_steps=("Investigation step 0 (R6), control run at full speed. Start the program unplugged; at 'REQ plug', plug the calculator into the PC and press [enter]. It holds the link for 15 s while the PC reads the speed; then press [enter] at the summary, unplug, and receive LHSPROBE."),
        expected=["hsprobe.init", "hsprobe.configured"],
    ),
    Scenario(
        name="hsprobe-hs",
        program="hsprobe",
        factory=lambda: Host(_hsprobe_script),
        params={"hs": 1},
        hw_params={"hs": 1, "hold_ms": 15000},
        hw_steps=("Investigation step 0 (R6): force full speed cleared before the plug. As hsprobe. If the calculator hangs, reset it (the pin at the back)."),
        expected=["hsprobe.init", "hsprobe.configured"],
    ),
    Scenario(
        # Phase 3c BW-dev: the calculator as the device. In CEmu the device
        # role is not bus-limited and the host sends a packet a millisecond:
        # this checks the protocol and the data; the speed is the hardware's
        # (pc_host.py bw-dev, which streams 256 KiB).
        name="bw-dev",
        program="bwdev",
        factory=lambda: Host(lambda host: _bwdev_script(host, 16)),
        params={"kib": 16},
        # On the calculator with the ready handshake (sync): a PC sends
        # SET_CONFIGURATION twice, and a stream started between the two was
        # cancelled (D30).  In CEmu (one SET_CONFIGURATION) without it, so
        # the unsynchronised path stays covered.
        hw_params={"kib": 256, "sync": 1},
        hw_factory=lambda: Host(lambda host: _bwdev_script(host, 256, sync=True)),
        hw_steps=("Device role, 256 KiB each way: the throughput is the point. In WSL, first run `sudo python3 pc/hw/pc_host.py bw-dev --out output` and leave it waiting. Start the program; at 'REQ plug', plug the calculator into the PC, attach it to WSL (`usbipd attach --wsl --busid <busid>`), wait until pc_host prints the 'device ...' line, then press [enter] on the calculator (the streams wait for the PC's ready request, so a quick press is fine). The streams take a few seconds; pc_host prints its results with the rates and writes output/bw-dev-host.json. Press [enter] at the program's summary, unplug, and receive its log LBWDEV as output/bw-dev-UTLOG.8xv."),
        post_check=_dev_post_check,
        expected=["bwdev.init", "bwdev.configured", "bwdev.out_intact", "bwdev.in_sent",
                  "bwdev.host_finished", "host.enumerated", "host.set_configuration",
                  "host.bwdev_out", "host.bwdev_in", "host.bwdev_ready_vendor", "host.bwdev_vendor_in", "host.bwdev_done",
                  "bwdev.pool_intact"],
        timeout_ms=120000,
    ),
    Scenario(
        # BW-dev with the PC sending and reading the stream in one transfer
        # each way (after a first chunk): the calculator's own limit.
        name="bw-dev-burst",
        program="bwdev",
        factory=lambda: Host(lambda host: _bwdev_script(host, 16, burst=True)),
        params={"kib": 16},
        hw_params={"kib": 256},
        hw_factory=lambda: Host(lambda host: _bwdev_script(host, 256, burst=True)),
        hw_steps=("As bw-dev, with `sudo python3 pc/hw/pc_host.py bw-dev-burst --out output`: the PC queues the stream back to back. No ready handshake here (bw-dev-sync is this run with it): wait 2 s after pc_host's 'device ...' line before pressing [enter], or the stream can start before the PC's second SET_CONFIGURATION cancels it (D30). Receive the log LBWDEV as output/bw-dev-burst-UTLOG.8xv."),
        post_check=_dev_post_check,
        expected=["bwdev.init", "bwdev.configured", "bwdev.out_intact", "bwdev.in_sent",
                  "bwdev.host_finished", "host.enumerated", "host.set_configuration",
                  "host.bwdev_out", "host.bwdev_in", "host.bwdev_ready_vendor", "host.bwdev_vendor_in", "host.bwdev_done",
                  "bwdev.pool_intact"],
        timeout_ms=120000,
    ),
    Scenario(
        # 4 MiB each way on the calculator (64 KiB in CEmu), the PC queueing
        # the whole stream, after the ready handshake: sustained rate, data
        # checked as it arrives, pools intact afterwards.
        name="bw-dev-4m",
        program="bwdev",
        factory=lambda: Host(lambda host: _bwdev_script(host, 64, burst=True, sync=True)),
        params={"kib": 64, "sync": 1},
        hw_params={"kib": 4096},
        hw_factory=lambda: Host(lambda host: _bwdev_script(host, 4096, burst=True, sync=True)),
        hw_steps=("As bw-dev, with `sudo python3 pc/hw/pc_host.py bw-dev-4m --out output` (4 MiB each way, about 10-30 s). Receive the log LBWDEV as output/bw-dev-4m-UTLOG.8xv."),
        post_check=_dev_post_check,
        expected=BWDEV_4M_EXPECTED,
        timeout_ms=300000,
    ),
    Scenario(
        # The ready handshake with bw-dev-burst's 256 KiB (on hardware it
        # found the second-SET_CONFIGURATION race, see bwdev/src/main.c).
        name="bw-dev-sync",
        program="bwdev",
        factory=lambda: Host(lambda host: _bwdev_script(host, 16, burst=True, sync=True)),
        params={"kib": 16, "sync": 1},
        hw_params={"kib": 256},
        hw_factory=lambda: Host(lambda host: _bwdev_script(host, 256, burst=True, sync=True)),
        hw_steps=("As bw-dev-4m, with `sudo python3 pc/hw/pc_host.py bw-dev-sync --out output`."),
        post_check=_dev_post_check,
        expected=BWDEV_4M_EXPECTED,
        timeout_ms=300000,
    ),
    Scenario(
        # bw-dev-4m with a unit of app work between usb_HandleEvents calls:
        # the CPU an app keeps while streaming, and what the work costs the
        # stream.
        name="bw-dev-4m-work",
        program="bwdev",
        factory=lambda: Host(lambda host: _bwdev_script(host, 64, burst=True, sync=True)),
        params={"kib": 64, "sync": 1, "work": 1},
        hw_params={"kib": 4096},
        hw_factory=lambda: Host(lambda host: _bwdev_script(host, 4096, burst=True, sync=True)),
        hw_steps=("As bw-dev-4m, with `sudo python3 pc/hw/pc_host.py bw-dev-4m-work --out output`. Receive the log LBWDEV as output/bw-dev-4m-work-UTLOG.8xv."),
        post_check=_dev_post_check,
        expected=BWDEV_4M_EXPECTED,
        timeout_ms=300000,
    ),
    Scenario(
        # Picture stream: 320x240 8 bpp frames (76800 bytes) PC -> calculator
        # (shown on the screen) and calculator -> PC (sent from screen
        # memory).  3 frames each way in CEmu, 60 on the calculator.
        name="frames",
        program="frames",
        factory=lambda: Host(lambda host: _frames_script(host, 3)),
        params={"frames": 3},
        hw_params={"frames": 60},
        hw_factory=lambda: Host(lambda host: _frames_script(host, 60)),
        hw_steps=("Device role, as bw-dev, with `sudo python3 pc/hw/pc_host.py frames --out output`. After [enter] the screen switches to grey test pictures for a few seconds (60 frames each way), then back. Receive the log LFRAMES as output/frames-UTLOG.8xv."),
        post_check=_dev_post_check,
        expected=FRAMES_EXPECTED,
        timeout_ms=300000,
    ),
    Scenario(
        # The picture stream with app work between usb_HandleEvents calls.
        name="frames-work",
        program="frames",
        factory=lambda: Host(lambda host: _frames_script(host, 3)),
        params={"frames": 3, "work": 1},
        hw_params={"frames": 60},
        hw_factory=lambda: Host(lambda host: _frames_script(host, 60)),
        hw_steps=("As frames, with `sudo python3 pc/hw/pc_host.py frames-work --out output`. Receive the log LFRAMES as output/frames-work-UTLOG.8xv."),
        post_check=_dev_post_check,
        expected=FRAMES_EXPECTED,
        timeout_ms=300000,
    ),
    Scenario(
        # Phase 3c BW-mix: bulk beside interrupt polling, two bulk streams.
        name="bw-mix",
        program="bw",
        factory=lambda: MixDevice(),
        params={"mode": 3},
        post_check=_mix_post_check,
        # B13 (master: interrupt transfers never complete) is fixed here.
        expected=["bw.init", "bw.enabled", "bw.configured"]
                 + [f"bwm.{t}" for k in (0, 1, 4, 8) for t in
                    (f"data_intr{k}", f"intr{k}_bulk_keeps_idle_poll_rate",
                     f"intr{k}_bulk_within_what_polls_leave",
                     f"intr{k}_bulk_at_least_90pct_of_left")]
                 + ["bwm.two_streams_complete", "bwm.two_streams_at_least_90pct",
                    "bwm.stream_data_intact", "bwm.peer_sink_intact"],
        timeout_ms=120000,
    ),
    Scenario(
        # Phase 3c BW-class: msddrvce sequential reads and writes.
        name="msd-bw",
        program="msd",
        factory=_msd_device,
        params={"bw": 1},
        expected=["msd.open", "msdbw.read_by_1_intact", "msdbw.read_by_8_intact",
                  "msdbw.write_by_8_intact", "msdbw.write_by_1_intact"],
        timeout_ms=300000,
    ),
    Scenario(
        # Phase 3c BW-class: srldrvce echo through the CDC-ACM model.
        name="srl-bw",
        program="srl",
        factory=CdcAcmDevice,
        params={"mode": 2},
        expected=["srl.init", "srlbw.open", "srlbw.echo_16384_intact"],
        timeout_ms=120000,
    ),
    Scenario(
        # Phase 3c BW-sched: the periodic bandwidth bookkeeping, full speed.
        name="sched-fs",
        program="sched",
        timeout_ms=300000,
        factories={"full": lambda: Device()},
        params={"low": 0},
        post_check=_sched_post_check,
        # B13, B15 and B23 (failures on master) are fixed on this branch.
        expected=["sched.enabled", "sched.unscheduled_endpoint_not_left",
                  "sched.budget_intact_after_failures", "sched.replaced_endpoints_freed"]
                 + [f"sched.fs_{n}_matches_model" for n in
                    ("per_slot_in", "per_slot_out", "edge_in", "edge_out", "interval2", "interval4")],
    ),
    Scenario(
        # BW-sched, low speed on the root port.
        name="sched-ls",
        program="sched",
        timeout_ms=300000,
        factories={"low": lambda: Device(device_desc=device_descriptor(mps0=8), speed=Speed.LOW)},
        params={"low": 1},
        post_check=_sched_post_check,
        expected=["sched.enabled", "sched.unscheduled_endpoint_not_left",
                  "sched.budget_intact_after_failures", "sched.replaced_endpoints_freed"]
                 + [f"sched.ls_{n}_matches_model" for n in
                    ("per_slot_in", "per_slot_out", "edge_in", "edge_out", "interval2", "interval4")],
    ),
    Scenario(
        # B5/R8: the reset delays are OS busy-waits, which run from flash.
        name="perf-6mhz",
        program="perf",
        factory=lambda: LoopbackDevice(nak_when_empty=True),
        params={"enum_only": 1, "cpu6": 1},
        expected=["perf.init", "perf.enabled", "perf.reset_pulse_at_least_50ms",
                  "perf.reset_recovery_at_least_10ms", "perf.set_address_recovery_at_least_2ms"],
        post_check=_perf_post_check,
        timeout_ms=60000,
    ),
    Scenario(
        name="perf-flash10",
        program="perf",
        factory=lambda: LoopbackDevice(nak_when_empty=True),
        params={"enum_only": 1},
        headless_setup=["flash-cycles 10"],
        expected=["perf.init", "perf.enabled", "perf.reset_pulse_at_least_50ms",
                  "perf.reset_recovery_at_least_10ms", "perf.set_address_recovery_at_least_2ms"],
        post_check=_perf_post_check,
        timeout_ms=60000,
    ),
    Scenario(
        name="srl-host",
        program="srl",
        factory=CdcAcmDevice,
        params={"mode": 0},
        expected=["srl.init", "srl.host_open", "srl.host_type_cdc", "srl.host_echo_short",
                  "srl.host_echo_300", "srl.host_disconnected_event",
                  "srl.host_handle_events_after_unplug", "srl.host_read_after_unplug",
                  "srl.host_write_after_unplug", "srl.peer_baud"],
        post_check=_srl_host_post_check,
        xfail={
            # Documented only: srldrvce is not changed in this effort
            # (decision 2026-12-18).
            "srl.host_handle_events_after_unplug": "S2",
            "srl.host_read_after_unplug": "S1",
            "srl.host_write_after_unplug": "S1",
        },
        timeout_ms=30000,
    ),
    Scenario(
        name="srl-device",
        program="srl",
        factory=lambda: Host(_srl_device_script),
        params={"mode": 1},
        expected=["srl.init", "srl.device_configured", "srl.device_open", "srl.device_read",
                  "srl.device_write", "host.enumerated", "host.set_configuration",
                  "host.set_line_coding", "host.get_line_coding",
                  "host.set_control_line_state_stalls", "host.serial_echo"],
        post_check=_dev_post_check,
        timeout_ms=30000,
        hw_steps=("In WSL, first run `sudo python3 pc/hw/pc_host.py srl-device --out output` and leave it waiting. Start the program; at 'REQ plug', plug the calculator into the PC, attach it to WSL (`usbipd attach --wsl --busid <busid>`, see pc/README.md), wait until pc_host prints the 'device ...' line (WSL has then configured it), and only then press [enter] on the calculator. pc_host takes the serial interface from the cdc_acm driver and echoes 'ping serial'. Save srl-device-host.json and srl-device-UTLOG.8xv."),
    ),
    Scenario(
        name="msd",
        program="msd",
        factory=_msd_device,
        expected=["msd.open", "msd.no_stray_timeout", "msd.info_block_size",
                  "msd.info_block_count", "msd.read_one",
                  "msd.read_four", "msd.read_last_block", "msd.write_read_back",
                  "msd.read_async", "msd.partition_count", "msd.partition_first_lba",
                  "msd.partition_last_lba", "msd.peer_has_written_blocks",
                  "msd.peer_rest_untouched"],
        post_check=_msd_post_check,
        xfail={
            # Documented only in this effort (decision 2026-12-18).
            "msd.info_block_count": "M2: documented only, not in this effort (decision 2026-12-19)",
            "msd.partition_last_lba": "M1",
        },
        timeout_ms=30000,
    ),
    Scenario(
        name="dev",
        program="dev",
        factory=lambda: Host(_dev_script),
        expected=["dev.init", "dev.configured", "dev.role_is_device", "dev.endpoints",
                  "dev.fifo_layout", "dev.endpoint_max_packet_size", "dev.max_packet_size_null_is_zero",
                  "dev.vendor_out_data", "dev.bulk_echo",
                  "host.enumerated", "host.string_descriptor", "host.set_configuration",
                  "host.get_configuration", "host.get_status", "host.get_interface",
                  "host.set_interface_alt0", "host.vendor_in", "host.vendor_out",
                  "host.unknown_vendor_request_stalls", "host.unknown_vendor_nodata_stalls", "host.bulk_echo",
                  "host.no_unexpected_dma"],
        post_check=_dev_post_check,
        params={"halt": 0},
        xfail={
            "host.get_interface": "D23: documented only, F13 not in this effort (decision 2026-12-19)",
            "host.set_interface_alt0": "D23: documented only, F13 not in this effort (decision 2026-12-19)",
        },
        timeout_ms=30000,
        hw_steps=("In WSL, first run `sudo python3 pc/hw/pc_host.py dev --out output` and leave it waiting. Start the program; at 'REQ plug', plug the calculator into the PC, attach it to WSL (`usbipd attach --wsl --busid <busid>`, see pc/README.md), wait until pc_host prints the 'device ...' line (WSL has then configured it), and only then press [enter] on the calculator. pc_host prints the PC's results and writes output/dev-host.json. Press [enter] when the program shows its summary, unplug, and receive UTLOG as output/dev-UTLOG.8xv."),
    ),
    Scenario(
        # B6: device-role DMA that the host never drains, or that fails.
        name="dev-dma",
        program="dev-dma",
        factory=lambda: Host(_dev_dma_script),
        expected=["dev.init", "dev.configured", "dev.bulk_dma_timeout", "dev.bulk_dma_error",
                  "dev.bulk_after_dma_faults", "dev.bulk_dma_reset_ends_wait",
                  "dev.configured_after_reset",
                  "host.enumerated", "host.set_configuration", "host.cx_dma_error_stalls",
                  "host.cx_after_dma_error", "host.cx_dma_timeout_stalls",
                  "host.cx_after_dma_timeout", "host.cx_second_dma_error_stalls",
                  "host.cx_second_dma_timeout_stalls", "host.cx_after_second_dma_faults",
                  "host.bulk_after_dma_faults",
                  "host.commands_acked", "host.enumerated_after_reset_during_dma",
                  "host.no_unexpected_dma", "host.faults_applied"],
        post_check=_dev_post_check,
        timeout_ms=30000,
    ),
    Scenario(
        # Its own scenario because before the B17 fix the halt never returned.
        name="dev-halt",
        program="dev",
        factory=lambda: Host(lambda host: _dev_script(host, halt=True)),
        expected=["dev.init", "dev.configured", "dev.role_is_device", "dev.endpoints",
                  "dev.fifo_layout", "dev.halt_cancels_pending", "dev.bulk_after_clear_halt",
                  "host.enumerated", "host.set_configuration", "host.halted_out_stalls",
                  "host.clear_halt", "host.bulk_after_clear_halt",
                  "host.toggle_after_clear_halt"],
        post_check=_dev_post_check,
        params={"halt": 1},
        timeout_ms=15000,
        hw_steps=("In WSL, first run `sudo python3 pc/hw/pc_host.py dev-halt --out output` and leave it waiting. Start the program; at 'REQ plug', plug the calculator into the PC, attach it to WSL (`usbipd attach --wsl --busid <busid>`, see pc/README.md), wait until pc_host prints the 'device ...' line (WSL has then configured it), and only then press [enter] on the calculator. The program halts its OUT endpoint; pc_host sees it with GET_STATUS and clears it. Then as for dev: dev-halt-host.json, dev-halt-UTLOG.8xv."),
    ),
    Scenario(
        # Decision 3: with a third (unused) endpoint the library keeps one block
        # per FIFO, endpoint n <-> FIFO n-1; the base scenario covers the
        # two-block layout.
        name="dev-3ep",
        program="dev",
        factory=lambda: Host(_dev_script),
        expected=["dev.init", "dev.configured", "dev.role_is_device", "dev.endpoints",
                  "dev.fifo_layout", "dev.endpoint_max_packet_size", "dev.max_packet_size_null_is_zero",
                  "dev.vendor_out_data", "dev.bulk_echo",
                  "host.enumerated", "host.string_descriptor", "host.set_configuration",
                  "host.get_configuration", "host.get_status", "host.get_interface",
                  "host.set_interface_alt0", "host.vendor_in", "host.vendor_out",
                  "host.unknown_vendor_request_stalls", "host.unknown_vendor_nodata_stalls", "host.bulk_echo",
                  "host.no_unexpected_dma"],
        post_check=_dev_post_check,
        params={"halt": 0, "eps": 3},
        xfail={
            "host.get_interface": "D23: documented only, F13 not in this effort (decision 2026-12-19)",
            "host.set_interface_alt0": "D23: documented only, F13 not in this effort (decision 2026-12-19)",
        },
        timeout_ms=30000,
        hw_steps=("As for dev, with `sudo python3 pc/hw/pc_host.py dev-3ep --out output`: dev-3ep-host.json, dev-3ep-UTLOG.8xv."),
    ),
    Scenario(
        # Decision 3: with a third (unused) endpoint the library keeps one block
        # per FIFO, endpoint n <-> FIFO n-1; the base scenario covers the
        # two-block layout.
        name="dev-halt-3ep",
        program="dev",
        factory=lambda: Host(lambda host: _dev_script(host, halt=True)),
        expected=["dev.init", "dev.configured", "dev.role_is_device", "dev.endpoints",
                  "dev.fifo_layout", "dev.halt_cancels_pending", "dev.bulk_after_clear_halt",
                  "host.enumerated", "host.set_configuration", "host.halted_out_stalls",
                  "host.clear_halt", "host.bulk_after_clear_halt",
                  "host.toggle_after_clear_halt"],
        post_check=_dev_post_check,
        params={"halt": 1, "eps": 3},
        timeout_ms=15000,
        hw_steps=("As for dev-halt, with `sudo python3 pc/hw/pc_host.py dev-halt-3ep --out output`: dev-halt-3ep-host.json, dev-halt-3ep-UTLOG.8xv."),
    ),
    Scenario(
        # B30: control replies longer than one packet arrive whole.
        name="dev-desc",
        program="dev-desc",
        factory=lambda: Host(_dev_desc_script),
        expected=["desc.init", "desc.host_finished", "desc.app_reply_completed", "host.enumerated"] +
                 [f"host.config_asked_{n}" for n in (9, 64, 65, DESC_CONFIG, 255)] +
                 [f"host.string_{n}" for n in DESC_STRINGS.values()] +
                 ["host.config_50_times", "host.app_reply_200", "host.control_still_works",
                  "host.no_unexpected_dma"],
        post_check=_dev_post_check,
        timeout_ms=30000,
        hw_steps=("As for dev, with `pc_host.py dev-desc --out output`: dev-desc-host.json, dev-desc-UTLOG.8xv. Plug in once; the PC does the rest."),
    ),
    Scenario(
        # B29: every configuration of a device can be selected, not only the first.
        name="dev-configs",
        program="dev-configs",
        factory=lambda: Host(_dev_configs_script),
        expected=["configs.init", "configs.host_finished", "configs.events_in_order",
                  "configs.endpoints_usable", "host.enumerated"] +
                 [f"host.step{i}_configuration_{v}" for i, v in enumerate(CONFIG_ORDER, 1)] +
                 [f"host.unknown_configuration_{v}_stalls" for v in CONFIG_UNKNOWN] +
                 ["host.refusal_changes_nothing", "host.no_unexpected_dma"],
        post_check=_dev_post_check,
        timeout_ms=30000,
        hw_steps=("As for dev, with `pc_host.py dev-configs --out output`: dev-configs-host.json, dev-configs-UTLOG.8xv. Plug in once; the PC does the rest."),
    ),
    Scenario(
        # B27: endpoint numbers 5-8 in the calculator's descriptors behave as
        # documented (a PASS does not mean that they work).
        name="epnum",
        program="epnum",
        factory=lambda: Host(lambda host: _epnum_script(host, EPNUM_LOW)),
        expected=_epnum_expected(EPNUM_LOW),
        post_check=_dev_post_check,
        params={"high": 0},
        cemu_xfail={
            "host.ep7_ep8": "B27: the packet sent to endpoint 6 waited in FIFO 3 (CEmu's reset value of "
                            "the endpoint map) and endpoint 4 gets its status in the next configuration",
            "epnum.ep7_ep8_own_packets": "B27: CEmu's host sees a read by endpoint 4 and has no data for it",
            "host.in4_in7": "B27: CEmu's host is handed endpoint 4's packets as endpoint 4's",
        },
        timeout_ms=60000,
        hw_steps=("As for dev, with `pc_host.py epnum --out output`: epnum-host.json, epnum-UTLOG.8xv. Plug in once; the PC does the rest in about a minute."),
    ),
    Scenario(
        # B27: numbers 9-15, which overwrite FIFO registers. Last in a batch.
        name="epnum-high",
        program="epnum",
        factory=lambda: Host(lambda host: _epnum_script(host, EPNUM_HIGH)),
        expected=_epnum_expected(EPNUM_HIGH),
        post_check=_dev_post_check,
        params={"high": 1},
        cemu_xfail={
            f"host.base_after_{name}": "B27: in CEmu the damage outlives SET_CONFIGURATION"
            for name in ("out11", "two_in9", "out9_to_12", "out13_to_15")
        } | {
            "epnum.two_in9_transfers": "B27: CEmu fails a DMA to an endpoint above 8",
        },
        timeout_ms=60000,
        hw_steps=("As for epnum, with `pc_host.py epnum-high --out output`: epnum-high-host.json, epnum-high-UTLOG.8xv. It makes the library write to the wrong USB registers on purpose: run it last, and archive or back up what is in RAM first. If the calculator hangs, the screen shows the case; reset it."),
    ),
    Scenario(
        name="hub",
        program="hub",
        factories={
            "hub4": _hub(4, (1, 3)),
            "hub7": _hub(7, (7,)),
            "hub8": _hub(8, (8,)),
            "hub15": _hub(15, (15,)),
        },
        expected=["hub.enumerated", "hub.is_hub_flag", "hub.children_found",
                  "hub.children_parent", "hub.addresses_distinct", "hub.child_bulk",
                  "hub.reset_child_is_async", "hub.reset_child_reenabled",
                  "hub.child_bulk_after_reset", "hub.disable_child_not_supported",
                  "hub.hotplug_connect", "hub.hotplug_bulk", "hub.hotplug_disconnect",
                  "hub.bounce_not_lost", "hub.swap_not_lost", "hub.seven_ports_last_leaves",
                  "hub.unplug_disconnects_children",
                  "hub.seven_ports", "hub.eight_ports", "hub.fifteen_ports"],
        post_check=_hub_post_check,
        xfail={
            "hub.eight_ports": "D27: documented only (decision 2026-12-18)",
            "hub.fifteen_ports": "D27: documented only (decision 2026-12-18)",
        },
        timeout_ms=60000,
    ),
]
