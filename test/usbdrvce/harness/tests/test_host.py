"""Unit tests for the scripted host peer (no emulator needed).

Each test plays the emulator: it feeds Host.handle the events CEmu's
device-role model would send and checks the replies.
"""
import os
import sys
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))

from cemu_usb_peer.host import Host  # noqa: E402
from cemu_usb_peer.protocol import (Event, EventType, TimerMode, TransferStatus,  # noqa: E402
                                    TransferType)


def timer():
    return Event(type=EventType.TIMER)


def dma(endpoint, direction, data=b"", length=None, xfer_type=TransferType.CONTROL):
    """The calculator starting a DMA: IN data it sends, or room for OUT data."""
    return Event(type=EventType.TRANSFER_REQUEST, endpoint=endpoint, xfer_type=xfer_type,
                 direction=direction, length=len(data) if length is None else length,
                 buffer=data if direction else bytes(length or 0), max_pkt_size=64)


def ep0_response(status=TransferStatus.COMPLETED, direction=1):
    """CXFIN (status COMPLETED) or CXSTALL (status STALLED)."""
    return Event(type=EventType.TRANSFER_RESPONSE, endpoint=0, xfer_type=TransferType.CONTROL,
                 direction=direction, length=0, status=status, max_pkt_size=64)


class HostTest(unittest.TestCase):
    def start(self, script):
        self.host = Host(script)
        reply = self.host.handle(Event(type=EventType.INIT))
        return reply

    def test_session_and_timer(self):
        def script(host):
            yield from host.sleep(3)
            host.results["slept"] = host.ms
        reply = self.start(script)
        self.assertEqual(self.host.handle(Event(type=EventType.SESSION_REQUEST)).type,
                         EventType.SESSION_START)
        self.assertEqual(reply.type, EventType.TIMER)
        self.assertEqual(reply.timer_mode, TimerMode.ABSOLUTE)
        for _ in range(3):
            reply = self.host.handle(timer())
        self.assertTrue(self.host.done)
        self.assertEqual(self.host.results["slept"], 3)

    def test_setup_waits_for_a_tick(self):
        def script(host):
            host.results["r"] = yield from host.control(0x80, 6, 0x100, 0, 18)
        reply = self.start(script)
        self.assertEqual(reply.type, EventType.TIMER)  # not the SETUP yet
        reply = self.host.handle(timer())
        self.assertEqual(reply.type, EventType.TRANSFER_REQUEST)
        self.assertEqual(reply.xfer_type, TransferType.SETUP)
        self.assertEqual(reply.buffer, bytes([0x80, 6, 0, 1, 0, 0, 18, 0]))

    def test_control_in(self):
        def script(host):
            host.results["r"] = yield from host.control(0x80, 6, 0x100, 0, 18)
        self.start(script)
        self.host.handle(timer())
        descriptor = bytes(range(18))
        reply = self.host.handle(dma(0, 1, descriptor))
        self.assertEqual(reply.type, EventType.TRANSFER_RESPONSE)
        self.assertEqual(reply.length, 18)
        self.host.handle(ep0_response())
        self.assertEqual(self.host.results["r"], (TransferStatus.COMPLETED, descriptor))

    def test_control_out_sends_data_on_next_tick(self):
        def script(host):
            host.results["r"] = yield from host.control(0x40, 1, 0, 0, 4, b"\1\2\3\4")
        self.start(script)
        self.host.handle(timer())  # SETUP
        reply = self.host.handle(Event(type=EventType.NO_EVENT))
        self.assertEqual(reply.type, EventType.TIMER)
        reply = self.host.handle(timer())
        self.assertEqual((reply.type, reply.endpoint, reply.direction, reply.length),
                         (EventType.TRANSFER_REQUEST, 0, 0, 4))
        reply = self.host.handle(dma(0, 0, length=4))
        self.assertEqual(reply.buffer, b"\1\2\3\4")
        self.host.handle(ep0_response(direction=0))
        self.assertEqual(self.host.results["r"], (TransferStatus.COMPLETED, None))

    def test_control_stall(self):
        def script(host):
            host.results["r"] = yield from host.control(0xC0, 0x7F, 0, 0, 4)
        self.start(script)
        self.host.handle(timer())
        self.host.handle(ep0_response(TransferStatus.STALLED))
        self.assertEqual(self.host.results["r"], (TransferStatus.STALLED, None))

    def test_control_timeout(self):
        def script(host):
            host.results["r"] = yield from host.control(0x80, 0, 0, 0, 2, timeout_ms=5)
        self.start(script)
        self.host.handle(timer())
        for _ in range(10):
            self.host.handle(timer())
        self.assertEqual(self.host.results["r"], (None, None))

    def test_early_in_data_is_queued_for_bulk_in(self):
        def script(host):
            yield from host.sleep(2)
            host.results["r"] = yield from host.bulk_in(1, 5)
        self.start(script)
        reply = self.host.handle(dma(1, 1, b"hello", xfer_type=TransferType.BULK))
        self.assertEqual(reply.type, EventType.TRANSFER_RESPONSE)
        for _ in range(2):
            self.host.handle(timer())
        self.assertEqual(self.host.results["r"], (TransferStatus.COMPLETED, b"hello"))
        self.assertEqual(self.host.unexpected, [])

    def test_stray_out_dma_is_unexpected(self):
        def script(host):
            yield from host.sleep(1)
        self.start(script)
        reply = self.host.handle(dma(2, 0, length=8, xfer_type=TransferType.BULK))
        self.assertEqual((reply.type, reply.length), (EventType.TRANSFER_RESPONSE, 0))
        self.assertEqual(len(self.host.unexpected), 1)

    def test_dma_faults(self):
        def script(host):
            host.dma_faults[0] = ["drop", "error"]
            host.results["drop"] = yield from host.control(0x80, 6, 0x200, 0, 9)
            host.results["error"] = yield from host.control(0x80, 6, 0x200, 0, 9)
        self.start(script)
        self.host.handle(timer())  # SETUP
        reply = self.host.handle(dma(0, 1, bytes(9)))
        self.assertNotEqual(reply.type, EventType.TRANSFER_RESPONSE)  # dropped
        self.host.handle(timer())
        self.host.handle(ep0_response(TransferStatus.STALLED))
        self.assertEqual(self.host.results["drop"], (TransferStatus.STALLED, None))
        self.host.handle(timer())  # SETUP
        reply = self.host.handle(dma(0, 1, bytes(9)))
        self.assertEqual((reply.type, reply.status, reply.length),
                         (EventType.TRANSFER_RESPONSE, TransferStatus.ERRORED, 9))
        self.host.handle(ep0_response(TransferStatus.STALLED))
        self.assertEqual([f for f, _, _ in self.host.fault_log], ["drop", "error"])
        self.assertEqual(self.host.dma_faults[0], [])
        self.assertEqual(self.host.unexpected, [])

    def test_bulk_out_full_packet_zlp_only_when_asked(self):
        def script(host, zlp):
            host.results["r"] = yield from host.bulk_out(2, bytes(64), zlp=zlp)
        for zlp, packets in ((False, 1), (True, 2)):
            with self.subTest(zlp=zlp):
                self.start(lambda host: script(host, zlp))
                sent = []
                reply = self.host.handle(timer())
                while reply.type == EventType.TRANSFER_REQUEST:
                    sent.append(reply.length)
                    if reply.length:  # the device reads the packet by DMA
                        reply = self.host.handle(dma(2, 0, length=reply.length,
                                                     xfer_type=TransferType.BULK))
                        self.assertEqual(reply.type, EventType.TRANSFER_RESPONSE)
                        reply = self.host.handle(Event(type=EventType.NO_EVENT))
                    else:  # CEmu echoes a ZLP back as a request without a buffer
                        reply = self.host.handle(Event(
                            type=EventType.TRANSFER_REQUEST, endpoint=2,
                            xfer_type=TransferType.BULK, length=0, max_pkt_size=64))
                    if reply.type == EventType.TIMER:
                        reply = self.host.handle(timer())
                self.assertEqual(sent, [64, 0][:packets])
                self.assertEqual(self.host.results["r"], TransferStatus.COMPLETED)


if __name__ == "__main__":
    unittest.main()
