"""Unit tests for the hub peer model (no emulator needed)."""
import os
import sys
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))

from cemu_usb_peer.device import LoopbackDevice  # noqa: E402
from cemu_usb_peer.hub import (C_PORT_CONNECTION, C_PORT_RESET, PORT_POWER, PORT_RESET,  # noqa: E402
                               Hub)
from cemu_usb_peer.protocol import Event, EventType, TransferStatus  # noqa: E402


def frindex(ms):
    return (ms % 2048) << 3


class HubModelTest(unittest.TestCase):
    def setUp(self):
        self.hub = Hub(ports=4, children={2: LoopbackDevice})

    def req(self, bm, req, value, index, length=0, stage="status"):
        return self.hub.class_request(bm, req, value, index, length, stage)

    def port_status(self, n):
        status, data = self.req(0xA3, 0, 0, n, 4, stage="data")
        self.assertEqual(status, TransferStatus.COMPLETED)
        return int.from_bytes(data[:2], "little"), int.from_bytes(data[2:], "little")

    def test_descriptor(self):
        desc = self.hub.hub_descriptor()
        self.assertEqual(desc[:3], bytes([9, 0x29, 4]))
        self.assertEqual(len(Hub(ports=8).hub_descriptor()), 11)
        self.assertEqual(len(Hub(ports=15).hub_descriptor()), 11)
        self.assertEqual(Hub(ports=8).function.bitmap_bytes, 2)

    def test_power_reports_connection(self):
        self.assertEqual(self.hub.change_bitmap(), 0)
        for n in range(1, 5):
            self.req(0x23, 3, PORT_POWER, n)
        self.assertEqual(self.hub.change_bitmap(), 1 << 2)
        status, change = self.port_status(2)
        self.assertEqual(status & 0x101, 0x101)
        self.assertEqual(change, 1)
        self.req(0x23, 1, C_PORT_CONNECTION, 2)
        self.assertEqual(self.hub.change_bitmap(), 0)

    def test_reset_takes_bus_time(self):
        self.req(0x23, 3, PORT_POWER, 2)
        self.hub._tick(frindex(100))
        self.req(0x23, 3, PORT_RESET, 2)
        self.hub._tick(frindex(105))
        self.assertTrue(self.port_status(2)[0] & 1 << 4)
        self.hub._tick(frindex(111))
        status, change = self.port_status(2)
        self.assertEqual(status & 0x13, 0x03)  # connected, enabled, not resetting
        self.assertTrue(change & 1 << (C_PORT_RESET - 16))

    def test_reset_on_empty_port_does_nothing(self):
        self.req(0x23, 3, PORT_POWER, 1)
        self.req(0x23, 3, PORT_RESET, 1)
        self.hub._tick(frindex(50))
        self.assertEqual(self.port_status(1), (1 << PORT_POWER, 0))

    def test_routing_by_address(self):
        child = self.hub.port(2).device
        child.address = 5
        ev = Event(type=EventType.TRANSFER_REQUEST, address=5, endpoint=1, direction=1, length=8)
        reply = Event()
        self.hub.on_transfer(ev, reply)
        self.assertEqual(reply.status, TransferStatus.ERRORED)  # port not enabled yet
        self.hub.port(2).powered = self.hub.port(2).enabled = True
        reply = Event()
        self.hub.on_transfer(ev, reply)
        self.assertEqual(reply.status, TransferStatus.COMPLETED)

    def test_status_hook_runs_after_read(self):
        self.req(0x23, 3, PORT_POWER, 2)
        self.hub.after_port_status[2] = lambda hub, port: hub.disconnect(port.number)
        status, change = self.port_status(2)
        self.assertTrue(status & 1)  # the read still saw the device
        self.assertFalse(self.hub.port(2).connected)
        self.req(0x23, 1, C_PORT_CONNECTION, 2)  # B4: this clear loses the disconnect
        self.assertEqual(self.hub.change_bitmap(), 0)


if __name__ == "__main__":
    unittest.main()
