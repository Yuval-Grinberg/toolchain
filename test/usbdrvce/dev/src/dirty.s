	.assume	adl = 1
	.section	.text
	.global	_max_packet_size_null_dirty_hl
	.extern	_usb_GetEndpointMaxPacketSize

; size_t max_packet_size_null_dirty_hl(void);
; Calls usb_GetEndpointMaxPacketSize(NULL) with HL holding garbage, as it
; would after any computation, instead of the 0 a compiler leaves when it
; builds the NULL argument in HL (D22).
_max_packet_size_null_dirty_hl:
	ld	hl, 0
	push	hl
	ld	hl, 0x5A5A5A
	call	_usb_GetEndpointMaxPacketSize
	pop	de
	ret
