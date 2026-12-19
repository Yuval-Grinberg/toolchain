"""Bulk-only mass storage peer: a line-by-line port of CEmu core/usb/msd.c.

Kept deliberately faithful (including its quirks) so that running the same
calculator program against CEmu's built-in ``msd`` backend and against this
model through the bridge must give identical results. That is the bridge's
fidelity test.
"""
from __future__ import annotations

import struct

from .device import Device
from .protocol import Event, EventType, TransferStatus, TransferType

SCSI_TEST_UNIT_READY, SCSI_REQUEST_SENSE, SCSI_INQUIRY = 0x00, 0x03, 0x12
SCSI_READ_CAPACITY, SCSI_READ_10, SCSI_WRITE_10 = 0x25, 0x28, 0x2A
PASSED, FAILED, PHASE_ERROR = 0, 1, 2
COMMAND, IN, OUT, STATUS = range(4)

DEVICE_DESC = bytes([0x12, 0x01, 0x00, 0x02, 0x00, 0x00, 0x00, 0x40,
                     0x3C, 0xCE, 0x01, 0x08, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01])
CONFIG_DESC = bytes([0x09, 0x02, 0x20, 0x00, 0x01, 0x01, 0x00, 0x80, 0x64,
                     0x09, 0x04, 0x00, 0x00, 0x02, 0x08, 0x06, 0x50, 0x00,
                     0x07, 0x05, 0x81, 0x02, 0x40, 0x00, 0x00,
                     0x07, 0x05, 0x02, 0x02, 0x40, 0x00, 0x00])


class MsdDevice(Device):
    def __init__(self, image_path: str, shift: int = 9):
        super().__init__(device_desc=DEVICE_DESC, configs=[CONFIG_DESC])
        self.image = open(image_path, "r+b")
        self.image.seek(0, 2)
        self.shift = shift
        self.blocks = self.image.tell() >> shift
        self.state = COMMAND
        self.tag = self.length = 0
        self.command = self.status = 0
        self.raw_setup = bytes(8)

    def on_reset(self) -> None:
        self.address = 0
        self.configuration = 0

    def on_destroy(self) -> None:
        self.image.close()

    def _done(self, reply: Event, ev: Event, status=TransferStatus.COMPLETED, data=None):
        self._respond(ev, reply, status, data)

    def on_transfer(self, ev: Event, reply: Event) -> None:
        if ev.type != EventType.TRANSFER_REQUEST:
            return
        reply.type = EventType.TRANSFER_RESPONSE
        if ev.address != self.address or ev.status != TransferStatus.COMPLETED:
            return self._done(reply, ev, TransferStatus.ERRORED)
        buf = bytearray(ev.buffer or b"")
        if ev.xfer_type == TransferType.SETUP:
            self.raw_setup = bytes(buf[:8])
            return self._done(reply, ev)
        if ev.xfer_type == TransferType.CONTROL:
            return self._control(ev, reply)
        if ev.xfer_type == TransferType.BULK:
            return self._bulk(ev, reply, buf)
        reply.type = EventType.NO_EVENT

    def _control(self, ev: Event, reply: Event):
        bm, req, value, index, wlength = struct.unpack("<BBHHH", self.raw_setup)
        length = min(ev.length, wlength)
        if (length and not ev.direction) or ev.status != TransferStatus.COMPLETED:
            return self._done(reply, ev, TransferStatus.STALLED)
        if bm == 0x00 and req == 0x05 and value < 0x80 and index == 0:
            self.address = value
            return self._done(reply, ev)
        if bm == 0x80 and req == 0x06 and value == 0x0100 and index == 0:
            return self._done(reply, ev, data=DEVICE_DESC[:length])
        if bm == 0x80 and req == 0x06 and value == 0x0200 and index == 0:
            return self._done(reply, ev, data=CONFIG_DESC[:length])
        if bm == 0x21 and req == 0xFF and value == 0 and index == 0:
            return self._done(reply, ev)
        if bm == 0xA1 and req == 0xFE and value == 0 and index == 0:
            return self._done(reply, ev, data=bytes([0])[:length])
        if self.address and bm == 0x00 and req == 0x09 and (value | 1) == 1 and index == 0:
            self.configuration = value
            return self._done(reply, ev)
        return self._done(reply, ev, TransferStatus.STALLED)

    def _bulk(self, ev: Event, reply: Event, buf: bytearray):
        n = ev.length
        if self.state == COMMAND:
            if (len(buf) < 31 or buf[:4] != b"USBC" or (buf[12] & 0x7F) != 0 or buf[13] != 0 or
                    buf[14] == 0 or buf[14] > 0x10):
                return self._done(reply, ev)
            self.tag, self.length = struct.unpack_from("<II", buf, 4)
            self.command = buf[15]
            if self.length:
                self.state = IN if buf[12] & 0x80 else OUT
                if self.command in (SCSI_READ_10, SCSI_WRITE_10):
                    lba = struct.unpack_from(">I", buf, 17)[0]
                    count = struct.unpack_from(">H", buf, 22)[0]
                    if lba > self.blocks:
                        count = 0
                    elif count > self.blocks - lba:
                        count = self.blocks - lba
                    self.image.seek(lba << self.shift)
                    count <<= self.shift
                    count &= 0xFFFF  # C stores this in a uint16_t
                    if self.length > count:
                        self.length = count
            else:
                self.status = PASSED if self.command == SCSI_TEST_UNIT_READY else PHASE_ERROR
                self.state = STATUS
            return self._done(reply, ev)
        if self.state in (IN, OUT):
            n = min(n, self.length)
            data = None
            status = TransferStatus.COMPLETED
            cmd = self.command
            if cmd == SCSI_TEST_UNIT_READY:
                n = 0
                self.status = PASSED if self.state == IN else FAILED
            elif cmd == SCSI_REQUEST_SENSE and self.state == IN:
                data = bytes([0x70]) + bytes(max(n - 1, 0))
                self.status = PASSED
            elif cmd == SCSI_INQUIRY and self.state == IN:
                data = bytes(5)[:n]
                self.status = PASSED
            elif cmd == SCSI_READ_CAPACITY and self.state == IN:
                lba = min(self.blocks - 1, 0xFFFFFFFF)
                data = struct.pack(">II", lba, 1 << self.shift)[:min(n, 8)]
                self.status = PASSED
            elif cmd == SCSI_READ_10 and self.state == IN:
                data = self.image.read(n)
                self.status = PASSED
            elif cmd == SCSI_WRITE_10 and self.state == OUT:
                written = self.image.write(bytes(buf[:n]))
                n = written
                self.status = PASSED
            else:
                n = 0
                self.status = FAILED
            if data is not None:
                n = len(data)
            self.length -= n
            # The host may move the data phase in several transfers (CEmu gives
            # each frame only what fits on the bus): it ends when all of it has
            # moved, or when this transfer came back short.
            if not self.length or n < ev.length:
                self.state = STATUS
            if ev.direction:
                self._done(reply, ev, status, data if data is not None else b"")
                if data is None:
                    reply.buffer, reply.length = None, 0
            else:
                self._done(reply, ev, status)
                reply.length = n
            return
        # STATUS
        if n < 13:
            return self._done(reply, ev, TransferStatus.STALLED)
        self.state = COMMAND
        csw = b"USBS" + struct.pack("<IIB", self.tag, self.length & 0xFFFFFFFF, self.status)
        return self._done(reply, ev, data=csw)
