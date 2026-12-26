#!/usr/bin/env python3
"""Offline check of physical_host.PhysicalHost: the device-role scripts run
against a fake pyusb device that answers as the library does in CEmu
(including its STALLs for GET/SET_INTERFACE, D23). Each scenario must give
the same verdicts as its CEmu run. No hardware or pyusb needed.

    python3 hw/test_physical_host.py
"""
from __future__ import annotations

import errno
import os
import struct
import sys
import types

HERE = os.path.dirname(os.path.abspath(__file__))
TESTS = os.path.dirname(HERE)
sys.path[:0] = [HERE, TESTS, os.path.join(TESTS, "harness")]


# -- a fake usb.core -----------------------------------------------------------
class USBError(IOError):
    def __init__(self, strerror, error_code=None, errno_=None):
        super().__init__(errno_, strerror)
        self.errno = errno_


class USBTimeoutError(USBError):
    pass


def _stall():
    return USBError("Pipe error", errno_=errno.EPIPE)


class FakeCalculator:
    """The calculator in the device role, as the test programs set it up."""

    def __init__(self, cdc: bool = False):
        self.bus, self.address = 1, 7
        self.cdc = cdc
        self.idVendor, self.idProduct = (0x0451, 0xE008) if cdc else (0x1234, 0xDE0C)
        self.configured = 0
        self.halted = set()
        self.queue = []
        self.coding = b"\x00" * 7
        self.kernel_driver = {0: cdc, 1: cdc}
        self.calls = []

    def _device_descriptor(self):
        return struct.pack("<BBHBBBBHHHBBBB", 18, 1, 0x200, 2 if self.cdc else 0, 0, 0, 64,
                           self.idVendor, self.idProduct, 0x100, 1, 2, 3, 1)

    def _config_descriptor(self):
        body = bytes([9, 4, 0, 0, 2, 0xFF, 0, 0, 0,
                      7, 5, 0x81, 2, 64, 0, 0, 7, 5, 0x02, 2, 64, 0, 0])
        return struct.pack("<BBHBBBBB", 9, 2, 9 + len(body), 1, 1, 0, 0x80, 50) + body

    # pyusb API
    def get_active_configuration(self):
        return [types.SimpleNamespace(bInterfaceNumber=0), types.SimpleNamespace(bInterfaceNumber=1)]

    def is_kernel_driver_active(self, n):
        return self.kernel_driver.get(n, False)

    def detach_kernel_driver(self, n):
        self.kernel_driver[n] = False

    def set_configuration(self, value):
        self.configured = value

    def clear_halt(self, ep):
        self.halted.discard(ep & 0x7F)

    def ctrl_transfer(self, bm, req, value, index, data_or_length=None, timeout=None):
        self.calls.append((bm, req, value, index))
        if bm == 0x80 and req == 6:
            kind, n = value >> 8, value & 0xFF
            if kind == 1:
                return self._device_descriptor()[:data_or_length]
            if kind == 2:
                return self._config_descriptor()[:data_or_length]
            if kind == 3:
                if n == 0:
                    return b"\x04\x03\x09\x04"[:data_or_length]
                text = "usbdrvce test".encode("utf-16-le")
                return (bytes([2 + len(text), 3]) + text)[:data_or_length]
        if bm == 0x80 and req == 8:
            return bytes([self.configured])
        if bm == 0x80 and req == 0:
            return b"\x00\x00"
        if bm == 0x82 and req == 0:
            return bytes([1 if (index & 0x7F) in self.halted else 0, 0])
        if (bm, req) in ((0x81, 0x0A), (0x01, 0x0B)):
            raise _stall()  # D23: the library STALLs GET/SET_INTERFACE
        if bm == 0xC0 and req == 2:
            return b"PONG"
        if bm == 0x40 and req == 1:
            return len(data_or_length or b"")
        if bm == 0x40 and req == 3:  # dev: "halt your OUT endpoint" stands for the program
            return 0
        if bm == 0xC0 and req == 0x11:  # bw-dev: 64 bytes of the reference chunk
            import scenarios
            return scenarios._bwdev_reference()[:data_or_length]
        if bm == 0x40 and req == 0x12:  # bw-dev: done
            return 0
        if bm == 0x21 and req == 0x20:
            self.coding = bytes(data_or_length)
            return len(self.coding)
        if bm == 0xA1 and req == 0x21:
            return self.coding
        raise _stall()

    def write(self, ep, data, timeout=None):
        if (ep & 0x7F) in self.halted:
            raise _stall()
        self.queue.append(bytes(data))
        return len(data)

    def read(self, ep, size, timeout=None):
        if (ep & 0x7F) in self.halted:
            raise _stall()
        if not self.queue:
            raise USBTimeoutError("Operation timed out", errno_=errno.ETIMEDOUT)
        return self.queue.pop(0)


class FakeEpnum(FakeCalculator):
    """The epnum program: every configuration behaves as documented (B27).
    Like Linux, refuses SET_CONFIGURATION while an interface is claimed."""

    def __init__(self):
        super().__init__()
        import scenarios
        self.cases, self.claimed, self.announced = scenarios.EPNUM_LOW, False, 0

    def _device_descriptor(self):
        return super()._device_descriptor()[:17] + bytes([len(self.cases)])

    def set_configuration(self, value):
        if self.claimed:
            raise USBError("Resource busy", errno_=errno.EBUSY)
        self.configured = value if value == self.announced else 0  # B29

    def ctrl_transfer(self, bm, req, value, index, data_or_length=None, timeout=None):
        if (bm, req) == (0xC0, 0x03):
            self.announced = value or self.announced
            return bytes([self.configured, 1])
        return super().ctrl_transfer(bm, req, value, index, data_or_length, timeout)

    def _transfer(self, address):
        import scenarios
        self.claimed = True
        for a, mps, works in self.cases[self.configured - 1][1]:
            if a == address and works is not False:
                return bytes([works if works not in (True, None, scenarios.LOST) else address]) * mps
        raise USBTimeoutError("Operation timed out", errno_=errno.ETIMEDOUT)

    def write(self, ep, data, timeout=None):
        return len(self._transfer(ep))

    def read(self, ep, size, timeout=None):
        return self._transfer(ep)


class FakeConfigs(FakeCalculator):
    """The dev-configs program (B29).  Like Linux, the kernel's own call
    refuses unknown configurations, and any while an interface is claimed."""

    def __init__(self):
        super().__init__()
        self.claimed = False

    def _device_descriptor(self):
        import scenarios
        return super()._device_descriptor()[:17] + bytes([len(scenarios.CONFIG_ENDPOINTS)])

    def set_configuration(self, value):
        import scenarios
        if self.claimed:
            raise USBError("Resource busy", errno_=errno.EBUSY)
        if value not in scenarios.CONFIG_ENDPOINTS:
            raise USBError("Invalid argument", errno_=errno.EINVAL)
        self.configured = value

    def ctrl_transfer(self, bm, req, value, index, data_or_length=None, timeout=None):
        if (bm, req) == (0xC0, 0x05):
            return b"OK"
        return super().ctrl_transfer(bm, req, value, index, data_or_length, timeout)

    def _check(self, ep, which):
        import scenarios
        self.claimed = True
        if ep & 0x7F != scenarios.CONFIG_ENDPOINTS[self.configured][which]:
            raise USBTimeoutError("Operation timed out", errno_=errno.ETIMEDOUT)

    def write(self, ep, data, timeout=None):
        self._check(ep, 0)
        return super().write(ep, bytes([self.configured]) + data[1:], timeout)

    def read(self, ep, size, timeout=None):
        self._check(ep, 1)
        return super().read(ep, size, timeout)


def _dispose(calc):
    calc.claimed = False


def install_fake(calc):
    core = types.ModuleType("usb.core")
    core.USBError, core.USBTimeoutError = USBError, USBTimeoutError
    present = []
    core.find = lambda find_all=False: list(present)
    pkg = types.ModuleType("usb")
    pkg.core, pkg.util = core, types.ModuleType("usb.util")
    pkg.util.dispose_resources = _dispose
    sys.modules.update({"usb": pkg, "usb.core": core, "usb.util": pkg.util})
    return present


def run(name, calc, before_run=None):
    present = install_fake(calc)
    import importlib
    import physical_host
    importlib.reload(physical_host)
    import scenarios
    (sc,) = [s for s in scenarios.ALL if s.name == name]
    host = physical_host.PhysicalHost((sc.hw_factory or sc.factory)().script, min_timeout_ms=0,
                                      log=lambda *a: None)
    before = host._present()
    present.append(calc)
    assert host.wait_for_device(before, 1), "device not found"
    if before_run:
        before_run(host, calc)
    host.run()
    return host


def main() -> int:
    failures = 0

    def expect(name, host, verdicts):
        nonlocal failures
        got = {k: ok for k, (ok, _) in host.results.items() if k.startswith("host.")}
        bad = {k: (got.get(k), want) for k, want in verdicts.items() if got.get(k) != want}
        if host.error or bad or host.unexpected:
            failures += 1
            print(f"FAIL {name}: error={host.error} wrong={bad} unexpected={host.unexpected}")
        else:
            print(f"ok   {name}: {len(got)} host checks as in CEmu")

    expect("dev", run("dev", FakeCalculator()), {
        "host.enumerated": True, "host.string_descriptor": True, "host.set_configuration": True,
        "host.get_configuration": True, "host.get_status": True,
        "host.get_interface": False, "host.set_interface_alt0": False,  # D23 xfails
        "host.vendor_in": True, "host.vendor_out": True,
        "host.unknown_vendor_request_stalls": True, "host.bulk_echo": True,
        "host.no_unexpected_dma": True})

    def halt_out(host, calc):
        calc.halted.add(2)  # the program halts its OUT endpoint after configuring
    halt = run("dev-halt", FakeCalculator(), halt_out)
    expect("dev-halt", halt, {"host.enumerated": True, "host.set_configuration": True,
                              "host.halted_out_stalls": True, "host.clear_halt": True,
                              "host.bulk_after_clear_halt": True})

    import scenarios
    expect("epnum", run("epnum", FakeEpnum()),
           {t: True for t in scenarios._epnum_expected(scenarios.EPNUM_LOW) if t.startswith("host.")})

    (configs,) = [s for s in scenarios.ALL if s.name == "dev-configs"]
    expect("dev-configs", run("dev-configs", FakeConfigs()),
           {t: True for t in configs.expected if t.startswith("host.")})

    srl_calc = FakeCalculator(cdc=True)
    srl = run("srl-device", srl_calc)
    expect("srl-device", srl, {"host.enumerated": True, "host.set_configuration": True,
                               "host.set_line_coding": True, "host.get_line_coding": True,
                               "host.set_control_line_state_stalls": True,
                               "host.serial_echo": True})
    if any(srl_calc.kernel_driver.values()):
        failures += 1
        print("FAIL srl-device: the kernel driver was not detached")
    if any(req == 6 and value >> 8 == 3 for _, req, value, _ in srl_calc.calls):
        failures += 1
        print("FAIL srl-device: a string descriptor was read (the serial number holds the calc ID)")

    expect("os-device", run("os-device", FakeCalculator()),
           {"host.enumerated": True, "host.set_configuration": True})
    # bw-dev: the fake echoes what it receives, which is what the calculator
    # sends back; the hardware script (256 KiB) runs, not CEmu's.
    bw_calc = FakeCalculator()
    bw = run("bw-dev", bw_calc)
    expect("bw-dev", bw, {"host.enumerated": True, "host.set_configuration": True,
                          "host.bwdev_out": True, "host.bwdev_in": True,
                          "host.bwdev_vendor_in": True, "host.bwdev_done": True})
    if "64 of 64 chunks" not in str(bw.results.get("host.bwdev_in")):
        failures += 1
        print(f"FAIL bw-dev: not the 256 KiB script: {bw.results.get('host.bwdev_in')}")
    print("summary:", "FAIL" if failures else "OK")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
