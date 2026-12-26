"""PhysicalHost: the scripted USB host of the device-role scenarios, on a real
calculator through pyusb (H-dev, Phase 7).

The device-role scripts in scenarios.py (``_dev_script``, ``_srl_device_script``,
``_os_device_script``) are generators written against ``cemu_usb_peer.Host``:
they call ``yield from host.control(...)`` and the like. PhysicalHost offers
the same methods on top of pyusb, as generators that never yield, so the same
scripts run unchanged against the calculator plugged into a Linux PC (or WSL,
through usbipd-win).

Differences from the emulated host, all forced by a real bus and kernel:

* The kernel enumerates the calculator: it resets it, gives it an address and
  (with one configuration) configures it. ``attach`` and ``set_address`` do
  nothing; ``enumerate`` reads the descriptors the kernel already read.
* SET_CONFIGURATION and CLEAR_FEATURE(ENDPOINT_HALT) go through the kernel's
  own calls, so it keeps its state. SET_INTERFACE goes out raw: the kernel's
  call reports success when a one-setting interface STALLs it, which would
  hide the library's answer (D23).
* A person presses [enter] on the calculator between steps, so every transfer
  waits at least ``min_timeout_ms`` (30 s by default).
* Faults (``dma_faults``) and raw bus events cannot be injected: the
  ``dev-dma`` scenario stays CEmu-only.

Privacy: string descriptors are never read, and the pyusb device object is
never printed (that reads them): srldrvce puts the calculator's ID in its
serial number.
"""
from __future__ import annotations

import errno
import struct
import time
from typing import Callable, Optional

from cemu_usb_peer.protocol import TransferStatus

try:
    import usb.core
    import usb.util
except ImportError:  # only needed on the PC that runs the hardware test
    usb = None


def _status(error: Exception) -> Optional[TransferStatus]:
    """A pyusb error as the emulated host reports it: STALLED, or None for a
    timeout (the device never answered), else ERRORED."""
    if isinstance(error, usb.core.USBTimeoutError):
        return None
    if getattr(error, "errno", None) == errno.EPIPE:
        return TransferStatus.STALLED
    if getattr(error, "errno", None) == errno.EOVERFLOW:
        return TransferStatus.OVERFLOWED
    return TransferStatus.ERRORED


def _nothing():
    """Makes a method a generator that never yields."""
    return
    yield  # noqa: unreachable


class PhysicalHost:
    host = True
    acks_into_fifo = True

    def __init__(self, script, min_timeout_ms: int = 30000, log=print):
        self.script = script
        self.min_timeout_ms = min_timeout_ms
        self.log = log
        self.dev = None
        self.results: dict = {}
        self.flags: dict = {}
        self.unexpected: list = []
        self.error: Optional[str] = None
        self.address = 0
        self.t0 = time.monotonic()

    # -- finding the calculator ---------------------------------------------------
    @staticmethod
    def _find_all():
        """Every USB device, seen through a new libusb context.

        libusb lists devices once per context and then follows kernel
        hotplug events, which never reach a container (a Proxmox LXC with
        /dev/bus/usb bound in): a long-lived context never sees the
        calculator appear.  pyusb frees the old context once nothing refers
        to it."""
        try:
            import usb.backend.libusb1 as libusb1
        except ImportError:  # the offline test's fake usb
            return list(usb.core.find(find_all=True))
        libusb1.get_backend()  # loads the library once
        libusb1._lib_object = None
        return list(usb.core.find(find_all=True, backend=libusb1.get_backend()))

    @classmethod
    def _present(cls):
        return {(d.bus, d.address) for d in cls._find_all()}

    def wait_for_device(self, before, timeout_s: float, ids=None):
        """Wait for a USB device that was not present in ``before`` and, if
        ``ids`` (a set of (vendor, product)) is given, has one of those IDs:
        another device plugged into the same machine is then never taken."""
        deadline = time.monotonic() + timeout_s
        while time.monotonic() < deadline:
            for d in self._find_all():
                if (d.bus, d.address) not in before and (
                        ids is None or (d.idVendor, d.idProduct) in ids):
                    time.sleep(0.5)  # let the kernel finish configuring it
                    self.dev = d
                    self.log(f"device {d.idVendor:04x}:{d.idProduct:04x} "
                             f"on bus {d.bus} address {d.address}")
                    self._detach_kernel_drivers()
                    return True
            time.sleep(0.2)
        return False

    def _detach_kernel_drivers(self):
        """Take the interfaces from kernel drivers (cdc_acm for srldrvce)."""
        try:
            config = self.dev.get_active_configuration()
        except usb.core.USBError:
            return
        for intf in config:
            n = intf.bInterfaceNumber
            try:
                if self.dev.is_kernel_driver_active(n):
                    self.dev.detach_kernel_driver(n)
                    self.log(f"detached the kernel driver of interface {n}")
            except (usb.core.USBError, NotImplementedError):
                pass

    def run(self):
        """Run the script to the end; it never needs a reply."""
        gen = self.script(self)
        try:
            while True:
                event = next(gen)
                if event is not None:
                    self.unexpected.append(f"raw bus event {event!r} (CEmu only)")
        except StopIteration:
            pass
        except Exception as e:  # report it like the emulated host does
            self.error = f"{type(e).__name__}: {e}"

    # -- the Host API ------------------------------------------------------------
    @property
    def ms(self) -> int:
        return int((time.monotonic() - self.t0) * 1000)

    def _timeout(self, timeout_ms: int) -> int:
        return max(timeout_ms, self.min_timeout_ms)

    def tick(self):
        yield from _nothing()

    def sleep(self, ms: int):
        time.sleep(ms / 1000)
        yield from _nothing()

    def until(self, condition: Callable[[], bool], timeout_ms: int):
        deadline = time.monotonic() + self._timeout(timeout_ms) / 1000
        while not condition():
            if time.monotonic() >= deadline:
                return False
            time.sleep(0.01)
        yield from _nothing()
        return True

    def wait_halted(self, endpoint: int, timeout_ms: int):
        """Wait until the device halts OUT endpoint ``endpoint``: GET_STATUS on
        it until its halt bit is set (in CEmu, the device's REQ says so)."""
        deadline = time.monotonic() + self._timeout(timeout_ms) / 1000
        while time.monotonic() < deadline:
            try:
                status = self.dev.ctrl_transfer(0x82, 0x00, 0, endpoint, 2, timeout=1000)
                if len(status) == 2 and status[0] & 1:
                    self.flags["halted"] = True
                    return True
            except usb.core.USBError:
                pass
            time.sleep(0.05)
        yield from _nothing()
        return False

    def attach(self, settle_ms: int = 20):
        yield from _nothing()  # the kernel already reset the device

    def control(self, bm: int, req: int, value: int, index: int, length: int,
                data: Optional[bytes] = None, timeout_ms: int = 500):
        yield from _nothing()  # a generator, like Host's methods
        timeout = self._timeout(timeout_ms)
        try:
            if bm == 0x00 and req == 0x09:  # SET_CONFIGURATION
                self.dev.set_configuration(value)
                self._detach_kernel_drivers()
                return TransferStatus.COMPLETED, None
            if bm == 0x02 and req == 0x01 and value == 0:  # CLEAR_FEATURE(ENDPOINT_HALT)
                self.dev.clear_halt(index)
                return TransferStatus.COMPLETED, None
            if bm & 0x80:
                got = self.dev.ctrl_transfer(bm, req, value, index, length, timeout=timeout)
                return TransferStatus.COMPLETED, bytes(got)
            payload = bytes(data or b"")[:length]
            self.dev.ctrl_transfer(bm, req, value, index, payload or None, timeout=timeout)
            return TransferStatus.COMPLETED, None
        except usb.core.USBError as e:
            return _status(e), None

    def bulk_out(self, endpoint: int, data: bytes, mps: int = 64, timeout_ms: int = 500,
                 zlp: bool = False):
        yield from _nothing()  # a generator, like Host's methods
        timeout = self._timeout(timeout_ms)
        try:
            self.dev.write(endpoint, data, timeout=timeout)
            if zlp and data and len(data) % mps == 0:
                self.dev.write(endpoint, b"", timeout=timeout)
            return TransferStatus.COMPLETED
        except usb.core.USBError as e:
            return _status(e)

    def bulk_in(self, endpoint: int, length: int, timeout_ms: int = 500, mps: int = 64):
        yield from _nothing()  # a generator, like Host's methods
        # Ask for whole packets: a packet longer than the request is an overflow.
        size = max(mps, (length + mps - 1) // mps * mps)
        try:
            got = self.dev.read(0x80 | endpoint, size, timeout=self._timeout(timeout_ms))
            return TransferStatus.COMPLETED, bytes(got)
        except usb.core.USBError as e:
            return _status(e), b""

    def probe_in(self, endpoint: int):
        yield from _nothing()  # a generator, like Host's methods
        try:
            self.dev.read(0x80 | endpoint, 64, timeout=50)
            return None
        except usb.core.USBError as e:
            status = _status(e)
            return status if status == TransferStatus.STALLED else None

    def get_descriptor(self, kind: int, index: int = 0, length: int = 255, langid: int = 0):
        return (yield from self.control(0x80, 0x06, kind << 8 | index, langid, length))

    def set_address(self, address: int):
        yield from _nothing()  # the kernel addressed the device
        return TransferStatus.COMPLETED

    def set_configuration(self, value: int):
        status, _ = yield from self.control(0x00, 0x09, value, 0, 0)
        return status

    def select_configuration(self, value: int):
        # The kernel refuses SET_CONFIGURATION while an interface is claimed,
        # which pyusb does at the first bulk transfer.
        usb.util.dispose_resources(self.dev)
        try:
            return (yield from self.set_configuration(value))
        except usb.core.USBError as e:
            return _status(e)

    def set_unknown_configuration(self, value: int):
        # The kernel's own call refuses a value it knows no descriptor for, and
        # the device would never see it: send it raw.
        yield from _nothing()  # a generator, like Host's methods
        try:
            self.dev.ctrl_transfer(0x00, 0x09, value, 0, None, timeout=self.min_timeout_ms)
            return TransferStatus.COMPLETED
        except usb.core.USBError as e:
            return _status(e)

    def enumerate(self, address: int = 1):
        """The descriptors the kernel read: (device, configuration)."""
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
