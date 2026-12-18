"""A USB 2.0 full-speed hub (class 9) with downstream devices.

The calculator talks to the hub and to every device behind it through one
bridge peer, so this model routes each transfer by address. Port behaviour
follows USB 2.0 section 11.24:

* Ports start unpowered. SET_FEATURE(PORT_POWER) powers them; a device that is
  already plugged in then shows up as a connection change.
* SET_FEATURE(PORT_RESET) on a connected port lasts ``reset_ms`` of bus time
  (measured with the controller's FRINDEX), then enables the port and sets
  C_PORT_RESET. On a port with nothing connected it does nothing.
* The status change endpoint (interrupt IN 0x81) NAKs until a change bit is
  set: bit 0 is the hub, bit n is port n.

Fault hooks for race tests: ``after_port_status[port]`` is called once, right
after a GET_STATUS(port) data stage has been answered. That lets a test
change the port between the host reading wPortStatus and clearing a change
bit (audit item B4).
"""
from __future__ import annotations

from typing import Callable, Dict, List, Optional, Tuple

from .device import (Device, Peer, configuration_descriptor, device_descriptor,
                     endpoint_descriptor, interface_descriptor)
from .protocol import Event, EventType, Speed, TransferStatus

# wPortStatus / wPortChange bits and port feature selectors
PORT_CONNECTION, PORT_ENABLE, PORT_SUSPEND, PORT_OVER_CURRENT, PORT_RESET = 0, 1, 2, 3, 4
PORT_POWER, PORT_LOW_SPEED, PORT_HIGH_SPEED = 8, 9, 10
C_PORT_CONNECTION, C_PORT_ENABLE, C_PORT_SUSPEND, C_PORT_OVER_CURRENT, C_PORT_RESET = (
    16, 17, 18, 19, 20)

GET_STATUS, CLEAR_FEATURE, SET_FEATURE, GET_DESCRIPTOR = 0x00, 0x01, 0x03, 0x06
HUB_DESCRIPTOR = 0x29
FRAMES = 2048  # FRINDEX >> 3 wraps here


class Port:
    def __init__(self, number: int):
        self.number = number
        self.device: Optional[Device] = None
        self.powered = False
        self.enabled = False
        self.suspended = False
        self.over_current = False
        self.reset_until: Optional[int] = None  # bus ms at which the reset ends
        self.change = 0

    @property
    def connected(self) -> bool:
        return self.powered and self.device is not None

    @property
    def status(self) -> int:
        bits = 0
        if self.connected:
            bits |= 1 << PORT_CONNECTION
            if self.device.speed == Speed.LOW:
                bits |= 1 << PORT_LOW_SPEED
            elif self.device.speed == Speed.HIGH:
                bits |= 1 << PORT_HIGH_SPEED
        if self.enabled:
            bits |= 1 << PORT_ENABLE
        if self.suspended:
            bits |= 1 << PORT_SUSPEND
        if self.over_current:
            bits |= 1 << PORT_OVER_CURRENT
        if self.reset_until is not None:
            bits |= 1 << PORT_RESET
        if self.powered:
            bits |= 1 << PORT_POWER
        return bits


class HubFunction(Device):
    """The hub's own USB function: control pipe plus the status change pipe."""

    def __init__(self, hub: "Hub", ports: int, interval: int):
        self.hub = hub
        self.bitmap_bytes = (ports + 1 + 7) // 8
        cfg = configuration_descriptor(
            1, interface_descriptor(0, endpoints=1, cls=9) +
            endpoint_descriptor(0x81, 3, self.bitmap_bytes, interval),
            attributes=0xE0, power=0)
        super().__init__(device_desc=device_descriptor(vid=0x1234, pid=0x4800 | ports, cls=9),
                         configs=[cfg])
        self.endpoints[(1, 1)] = self._status_change

    def _status_change(self, ev: Event):
        bitmap = self.hub.change_bitmap()
        if not bitmap:
            return "nak", None
        self.hub.log.append(f"change-poll {bitmap:#x}")
        return TransferStatus.COMPLETED, bitmap.to_bytes(self.bitmap_bytes, "little")

    def request(self, bm, req, value, index, length, data, stage):
        if bm & 0x60 == 0x20:  # class request
            return self.hub.class_request(bm, req, value, index, length, stage)
        return super().request(bm, req, value, index, length, data, stage)


class Hub(Peer):
    """A hub peer. ``children`` maps port number (1-based) to a device factory."""

    def __init__(self, ports: int = 4, children: Optional[Dict[int, Callable[[], Device]]] = None,
                 reset_ms: int = 10, power_on_ms: int = 20, interval: int = 12):
        super().__init__()
        if not 1 <= ports <= 15:
            raise ValueError("a hub has 1 to 15 ports")
        self.nports = ports
        self.reset_ms = reset_ms
        self.power_on_ms = power_on_ms
        self.function = HubFunction(self, ports, interval)
        self.ports = [Port(n) for n in range(1, ports + 1)]
        for number, factory in (children or {}).items():
            self.ports[number - 1].device = factory()
        self.after_port_status: Dict[int, Callable[["Hub", Port], None]] = {}
        self.log: List[str] = []
        self.now_ms = 0
        self._last_frame: Optional[int] = None
        self.hub_change = 0

    # -- time ---------------------------------------------------------------
    def _tick(self, frindex: int) -> None:
        frame = (frindex >> 3) % FRAMES
        if self._last_frame is not None:
            self.now_ms += (frame - self._last_frame) % FRAMES
        self._last_frame = frame
        for port in self.ports:
            if port.reset_until is not None and self.now_ms >= port.reset_until:
                port.reset_until = None
                if port.connected:
                    port.enabled = True
                    port.device.on_reset()
                port.change |= 1 << (C_PORT_RESET - 16)
                self.log.append(f"reset-done {port.number}")

    def handle(self, ev: Event) -> Event:
        self._tick(ev.frindex)
        return super().handle(ev)

    # -- topology changes (called from scenario requests) ----------------------
    def port(self, number: int) -> Port:
        return self.ports[number - 1]

    def connect(self, number: int, device: Device) -> None:
        port = self.port(number)
        port.device = device
        if port.powered:
            port.change |= 1 << (C_PORT_CONNECTION - 16)
        self.log.append(f"connect {number}")

    def disconnect(self, number: int) -> None:
        port = self.port(number)
        was = port.connected
        port.device = None
        port.enabled = False
        port.reset_until = None
        if was:
            port.change |= 1 << (C_PORT_CONNECTION - 16)
        self.log.append(f"disconnect {number}")

    def change_bitmap(self) -> int:
        bitmap = 1 if self.hub_change else 0
        for port in self.ports:
            if port.change:
                bitmap |= 1 << port.number
        return bitmap

    def hub_descriptor(self) -> bytes:
        nbytes = (self.nports + 1 + 7) // 8
        removable = bytes(nbytes)
        power_mask = b"\xFF" * nbytes
        # wHubCharacteristics 0x0009: individual power switching and over-current.
        body = bytes([HUB_DESCRIPTOR, self.nports, 0x09, 0x00,
                      (self.power_on_ms + 1) // 2, 0]) + removable + power_mask
        return bytes([len(body) + 1]) + body

    # -- class requests ----------------------------------------------------------
    def class_request(self, bm, req, value, index, length, stage):
        recipient = bm & 0x1F
        if req == GET_DESCRIPTOR and bm == 0xA0 and value >> 8 == HUB_DESCRIPTOR:
            return TransferStatus.COMPLETED, self.hub_descriptor()[:length]
        if recipient == 0:  # the hub itself
            if req == GET_STATUS and bm == 0xA0:
                return TransferStatus.COMPLETED, bytes([0, 0, self.hub_change, 0])
            if req == CLEAR_FEATURE and bm == 0x20 and value in (0, 1):
                self.hub_change &= ~(1 << value)
                return TransferStatus.COMPLETED, None
            return TransferStatus.STALLED, None
        if recipient != 3 or not 1 <= index <= self.nports:
            return TransferStatus.STALLED, None
        port = self.port(index)
        if req == GET_STATUS and bm == 0xA3:
            data = port.status.to_bytes(2, "little") + port.change.to_bytes(2, "little")
            self.log.append(f"get-status {index} {port.status:#06x} {port.change:#06x}")
            hook = self.after_port_status.pop(index, None)
            if hook:
                hook(self, port)
            return TransferStatus.COMPLETED, data
        if stage != "status":
            return TransferStatus.COMPLETED, None
        if req == SET_FEATURE and bm == 0x23:
            self.log.append(f"set-feature {index} {value}")
            if value == PORT_POWER:
                if not port.powered:
                    port.powered = True
                    if port.device is not None:
                        port.change |= 1 << (C_PORT_CONNECTION - 16)
            elif value == PORT_RESET:
                if port.connected:
                    port.enabled = False
                    port.reset_until = self.now_ms + self.reset_ms
            elif value == PORT_SUSPEND:
                port.suspended = port.enabled
            else:
                return TransferStatus.STALLED, None
            return TransferStatus.COMPLETED, None
        if req == CLEAR_FEATURE and bm == 0x23:
            self.log.append(f"clear-feature {index} {value}")
            if value == PORT_ENABLE:
                port.enabled = False
            elif value == PORT_POWER:
                port.powered = port.enabled = False
            elif value == PORT_SUSPEND:
                port.suspended = False
            elif C_PORT_CONNECTION <= value <= C_PORT_RESET:
                port.change &= ~(1 << (value - 16))
            else:
                return TransferStatus.STALLED, None
            return TransferStatus.COMPLETED, None
        return TransferStatus.STALLED, None

    # -- routing -------------------------------------------------------------------
    def _target(self, address: int) -> Optional[Device]:
        if self.function.address == address:
            return self.function
        for port in self.ports:
            if port.enabled and port.device is not None and port.device.address == address:
                return port.device
        return None

    def on_reset(self) -> None:
        self.function.on_reset()
        for port in self.ports:
            port.powered = port.enabled = port.suspended = False
            port.reset_until = None
            port.change = 0
            if port.device is not None:
                port.device.on_reset()
        self.hub_change = 0
        self.log.append("root-reset")

    def on_transfer(self, ev: Event, reply: Event) -> None:
        if ev.type != EventType.TRANSFER_REQUEST:
            return
        target = self._target(ev.address)
        if target is None:
            Device._respond(ev, reply, TransferStatus.ERRORED, None)
            return
        target.on_transfer(ev, reply)

    def devices(self) -> List[Tuple[int, Device]]:
        return [(p.number, p.device) for p in self.ports if p.device is not None]
