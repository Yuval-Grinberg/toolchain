"""Adds a control-endpoint (CX) trace to a usbdrvce.s, for test builds.

    python3 add_cxtrace.py IN.s OUT.s

Record (6 bytes): code, CX ISR (E20144), CX FIFO register (E20120), extra,
Timer 2 bits 8-23.  Codes: C (0x43) CX group entry, extra = group status;
S (0x53) setup answered, extra = bRequest; I (0x49) CX in/out, extra = CX
FIFO byte count; E (0x45) command end, extra = cxSetupResult; D (0x44) DMA
done, extra = DMA FIFO select (0x10: CX); X error; A abort.  The trace
pointers are at the top of the USB area (ti.usbInited-6, -3); the dev
program built with -DUSBTEST_CXTRACE sets them after usb_Init and prints
the records (NOTE T...).  The hooks add cycles to the CX path, so they can
change timing races (B28: both builds failed once traced).  Found B28
(2026-12-23)."""
import sys
src, dst = sys.argv[1], sys.argv[2]
s = open(src).read()
def sub(old, new):
    global s
    assert s.count(old) == 1, old
    s = s.replace(old, new)

macro = '''
.equ tracePos, ti.usbInited - 6
.equ traceEnd, ti.usbInited - 3
.macro CXTRACE code, extra
	push	af
	push	bc
	ld	b, \\code
	ld	a, \\extra
	call	_CxTrace
	pop	bc
	pop	af
.endm
'''
sub('.equ DEBUG, 0\n', '.equ DEBUG, 0\n' + macro)
sub('\tassert (. <= ti.usbInited)\n', '\tassert (. <= ti.usbInited - 6)\n')
sub('_HandleDevCxInt:\n', '_HandleDevCxInt:\n\tCXTRACE 0x43, (ti.mpUsbGisr)\n')
sub('\tld\t(cxSetupResult), a\n\tld\tl, ti.usbCxIsr-0x100\n\tld\t(hl), ti.bmUsbIntCxSetup\n',
    '\tld\t(cxSetupResult), a\n\tCXTRACE 0x53, (setupPacket + 1)\n\tld\tl, ti.usbCxIsr-0x100\n\tld\t(hl), ti.bmUsbIntCxSetup\n')
sub('_HandleCxInInt:\n_HandleCxOutInt:\n', '_HandleCxInInt:\n_HandleCxOutInt:\n\tCXTRACE 0x49, (ti.mpUsbCxFifoBytes)\n')
sub('_HandleCxEndInt:\n', '_HandleCxEndInt:\n\tCXTRACE 0x45, (cxSetupResult)\n')
sub('_HandleCxErrInt:\n', '_HandleCxErrInt:\n\tCXTRACE 0x58, 0\n')
sub('_HandleCxAbortInt:\n', '_HandleCxAbortInt:\n\tCXTRACE 0x41, 0\n')
sub('_ExecuteDma.continue:\n', '_ExecuteDma.continue:\n\tCXTRACE 0x44, (ti.mpUsbDmaFifo)\n')
sub('\tand\ta, ti.usbDmaMem2Fifo\n\tjr\tz, _ExecuteDma.finishZlp\n', '\tand\ta, ti.usbDmaMem2Fifo\n\tjp\tz, _ExecuteDma.finishZlp\n')
s += '''
_CxTrace:
	push	de
	push	hl
	ld	c, a
	ld	hl, (tracePos)
	ld	de, (traceEnd)
	or	a, a
	sbc	hl, de
	jr	nc, _CxTrace.full
	add	hl, de
	ld	(hl), b
	inc	hl
	ld	a, (ti.mpUsbCxIsr)
	ld	(hl), a
	inc	hl
	ld	a, (ti.mpUsbCxFifo)
	ld	(hl), a
	inc	hl
	ld	(hl), c
	inc	hl
	ld	de, (ti.mpTmr2Counter + 1)
	ld	(hl), e
	inc	hl
	ld	(hl), d
	inc	hl
	ld	(tracePos), hl
_CxTrace.full:
	pop	hl
	pop	de
	ret
'''
open(dst, 'w').write(s)
print("ok", dst)
