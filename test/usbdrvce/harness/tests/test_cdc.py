"""Unit tests for the CDC-ACM peer model (no emulator needed)."""
import os
import sys
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))

from cemu_usb_peer.cdc import CdcAcmDevice  # noqa: E402
from cemu_usb_peer.protocol import Event, EventType, TransferStatus, TransferType  # noqa: E402


def bulk(endpoint, direction, data=b"", length=None):
    return Event(type=EventType.TRANSFER_REQUEST, endpoint=endpoint, xfer_type=TransferType.BULK,
                 direction=direction, length=len(data) if length is None else length,
                 buffer=data or None, max_pkt_size=64)


class CdcModelTest(unittest.TestCase):
    def setUp(self):
        self.dev = CdcAcmDevice()

    def test_descriptors(self):
        self.assertEqual(self.dev.get_descriptor(1, 0, 0)[4], 2)  # class: communications
        config = self.dev.get_descriptor(2, 0, 0)
        self.assertEqual(int.from_bytes(config[2:4], "little"), len(config))

    def test_line_coding(self):
        coding = (115200).to_bytes(4, "little") + bytes([0, 0, 8])
        self.dev.request(0x21, 0x20, 0, 0, 7, coding, "status")
        self.assertEqual(self.dev.baud, 115200)
        self.assertEqual(self.dev.request(0xA1, 0x21, 0, 0, 7, None, "data"),
                         (TransferStatus.COMPLETED, coding))
        self.assertEqual(self.dev.request(0x21, 0x22, 3, 0, 0, None, "status")[0],
                         TransferStatus.COMPLETED)
        self.assertEqual(self.dev.control_line_state, 3)
        self.assertEqual(self.dev.request(0x21, 0x7F, 0, 0, 0, None, "status")[0],
                         TransferStatus.STALLED)

    def test_loopback_naks_when_empty(self):
        self.assertEqual(self.dev._bulk_in(bulk(3, 1, length=64)), ("nak", None))
        self.dev._bulk_out(bulk(4, 0, b"abc"))
        self.assertEqual(self.dev._bulk_in(bulk(3, 1, length=64)),
                         (TransferStatus.COMPLETED, b"abc"))
        self.assertEqual(self.dev._bulk_in(bulk(3, 1, length=64)), ("nak", None))


if __name__ == "__main__":
    unittest.main()
