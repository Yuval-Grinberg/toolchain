	.assume	adl = 1
	.section	.text
	.global	_calib_loop
	.global	_calib_loop_end
_calib_loop:
	ld	de, 10000
loop_top:
	dec	de
	ld	a, d
	or	a, e
	jr	nz, loop_top
	ret
_calib_loop_end:
