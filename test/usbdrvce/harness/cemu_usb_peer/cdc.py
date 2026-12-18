"""CDC-ACM (USB serial) device: a peer for srldrvce in the host role.

The configuration has the layout of srldrvce's own CDC descriptors: a
communication interface (class 2, subclass 2) with an interrupt IN
endpoint 0x82, and a data interface (class 0x0A) with bulk OUT 0x04 and
bulk IN 0x83. Bytes written to the bulk OUT come back on the bulk IN
(loopback), and the bulk IN NAKs while there is nothing to send, as a real
serial adapter does.

Class requests: SET_LINE_CODING (0x20) and GET_LINE_CODING (0x21) keep the
7-byte line coding; SET_CONTROL_LINE_STATE (0x22) keeps wValue. All three
are logged in ``class_requests``.
"""
from __future__ import annotations

from typing import List, Optional, Tuple

from .device import Device, device_descriptor
from .protocol import Event, TransferStatus

SET_LINE_CODING, GET_LINE_CODING, SET_CONTROL_LINE_STATE = 0x20, 0x21, 0x22

CONFIG_DESC = bytes([
    0x09, 0x02, 0x3E, 0x00, 0x02, 0x01, 0x00, 0xC0, 0x32,
    0x09, 0x04, 0x00, 0x00, 0x01, 0x02, 0x02, 0x00, 0x00,   # comm interface
    0x05, 0x24, 0x00, 0x10, 0x01,                           # header
    0x04, 0x24, 0x02, 0x00,                                 # ACM
    0x05, 0x24, 0x06, 0x00, 0x01,                           # union
    0x07, 0x05, 0x82, 0x03, 0x08, 0x00, 0xFF,               # notification IN
    0x09, 0x04, 0x01, 0x00, 0x02, 0x0A, 0x00, 0x00, 0x00,   # data interface
    0x07, 0x05, 0x04, 0x02, 0x40, 0x00, 0x00,               # bulk OUT 4
    0x07, 0x05, 0x83, 0x02, 0x40, 0x00, 0x00,               # bulk IN 3
])


class CdcAcmDevice(Device):
    def __init__(self, **kw):
        super().__init__(device_desc=device_descriptor(vid=0x1234, pid=0xCDC0, cls=2),
                         configs=[CONFIG_DESC], **kw)
        self.line_coding = bytes([0x80, 0x25, 0, 0, 0, 0, 8])  # 9600 8N1
        self.control_line_state: Optional[int] = None
        self.class_requests: List[Tuple[int, int, int, bytes]] = []
        self.pending = bytearray()
        self.received: List[bytes] = []
        self.endpoints[(4, 0)] = self._bulk_out
        self.endpoints[(3, 1)] = self._bulk_in
        self.endpoints[(2, 1)] = lambda ev: ("nak", None)

    @property
    def baud(self) -> int:
        return int.from_bytes(self.line_coding[:4], "little")

    def request(self, bm, req, value, index, length, data, stage):
        if bm & 0x60 != 0x20:  # not a class request
            return super().request(bm, req, value, index, length, data, stage)
        if stage == "status":
            self.class_requests.append((bm, req, value, bytes(data or b"")))
        if bm == 0x21 and req == SET_LINE_CODING:
            if stage == "status" and data is not None and len(data) >= 7:
                self.line_coding = bytes(data[:7])
            return TransferStatus.COMPLETED, None
        if bm == 0xA1 and req == GET_LINE_CODING:
            return TransferStatus.COMPLETED, self.line_coding
        if bm == 0x21 and req == SET_CONTROL_LINE_STATE:
            self.control_line_state = value
            return TransferStatus.COMPLETED, None
        return TransferStatus.STALLED, None

    def _bulk_out(self, ev: Event):
        data = ev.buffer[:ev.length] if ev.buffer else b""
        self.received.append(bytes(data))
        self.pending += data
        return TransferStatus.COMPLETED, None

    def _bulk_in(self, ev: Event):
        if not self.pending:
            return "nak", None
        data = bytes(self.pending[:ev.length])
        del self.pending[:len(data)]
        return TransferStatus.COMPLETED, data
