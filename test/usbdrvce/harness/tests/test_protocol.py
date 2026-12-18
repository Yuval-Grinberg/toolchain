"""Unit tests for the bridge wire format (run: python3 -m unittest discover harness/tests)."""
import os
import sys
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))

from cemu_usb_peer.protocol import (Event, EventType, Speed, TimerMode, TransferStatus,  # noqa: E402
                                    TransferType, decode, encode)
from cemu_usb_peer.device import LoopbackDevice  # noqa: E402


class ProtocolTest(unittest.TestCase):
    def roundtrip(self, ev):
        return decode(encode(ev))

    def test_transfer_roundtrip(self):
        ev = Event(type=EventType.TRANSFER_RESPONSE, host=True, pending=True, speed=Speed.LOW,
                   length=3, max_pkt_size=64, status=TransferStatus.STALLED, address=5,
                   endpoint=2, xfer_type=TransferType.BULK, direction=1, buffer=b"abc")
        self.assertEqual(self.roundtrip(ev), ev)

    def test_null_buffer(self):
        ev = Event(type=EventType.TRANSFER_REQUEST, length=0, buffer=None)
        self.assertIsNone(self.roundtrip(ev).buffer)

    def test_timer(self):
        ev = Event(type=EventType.TIMER, timer_mode=TimerMode.RELATIVE, timer_us=123456)
        out = self.roundtrip(ev)
        self.assertEqual((out.timer_mode, out.timer_us), (TimerMode.RELATIVE, 123456))

    def test_init_args(self):
        ev = Event(type=EventType.INIT, args=["a", "bc"])
        self.assertEqual(self.roundtrip(ev).args, ["a", "bc"])

    def test_header_size(self):
        self.assertEqual(len(encode(Event())), 20)

    def test_bad_version(self):
        raw = bytearray(encode(Event()))
        raw[3] = 99
        with self.assertRaises(ValueError):
            decode(bytes(raw))


class DeviceModelTest(unittest.TestCase):
    def xfer(self, dev, xtype, direction, length, buffer=None, address=0, endpoint=0):
        ev = Event(type=EventType.TRANSFER_REQUEST, xfer_type=xtype, direction=direction,
                   length=length, buffer=buffer, address=address, endpoint=endpoint,
                   max_pkt_size=64)
        return dev.handle(ev)

    def test_enumeration_requests(self):
        dev = LoopbackDevice()
        setup = bytes([0x80, 6, 0, 1, 0, 0, 18, 0])
        self.xfer(dev, TransferType.SETUP, 0, 8, setup)
        reply = self.xfer(dev, TransferType.CONTROL, 1, 18, bytes(18))
        self.assertEqual(reply.buffer[:2], bytes([18, 1]))
        self.xfer(dev, TransferType.SETUP, 0, 8, bytes([0, 5, 7, 0, 0, 0, 0, 0]))
        self.xfer(dev, TransferType.CONTROL, 1, 0, b"")  # status stage
        self.assertEqual(dev.address, 7)

    def test_wrong_address_errors(self):
        dev = LoopbackDevice()
        reply = self.xfer(dev, TransferType.SETUP, 0, 8, bytes(8), address=3)
        self.assertEqual(reply.status, TransferStatus.ERRORED)

    def test_bulk_echo(self):
        dev = LoopbackDevice()
        out = self.xfer(dev, TransferType.BULK, 0, 4, b"ping", endpoint=2)
        self.assertEqual(out.length, 4)
        back = self.xfer(dev, TransferType.BULK, 1, 64, bytes(64), endpoint=1)
        self.assertEqual(back.buffer, b"ping")


if __name__ == "__main__":
    unittest.main()
