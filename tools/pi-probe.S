/* PID 1: setaudit_addr/getaudit_addr (patch 0058) and raw SD I/O (patch 0057) */
.macro SYSCALL nr
	mov	x16, #\nr
	svc	#0x80
.endm
/* print label, then result x0 (or errno, carry set) as hex */
.macro SHOW name
	cset	w26, cs
	mov	x27, x0
	adr	x1, \name
	bl	puts
	bl	result
.endm
	.text
	.globl _start
	.p2align 2
_start:	mov	x9, sp
	and	x9, x9, #~15
	mov	sp, x9
	sub	sp, sp, #64
	adr	x0, cons
	mov	x1, #2
	mov	x2, #0
	SYSCALL	5
	mov	x19, x0
	mov	x0, #0
	mov	x1, #0x40000
	mov	x2, #3
	mov	x3, #0x1002
	mov	x4, #-1
	mov	x5, #0
	SYSCALL	197
	mov	x20, x0
	/* auditinfo_addr_t: auid, mask(2), termid(port,type,addr[4]), asid, flags */
	mov	w1, #-1
	str	w1, [x20, #36]
	mov	w1, #4
	str	w1, [x20, #16]
	mov	x0, x20
	mov	x1, #48
	SYSCALL	358
	SHOW	l_set
	add	x0, x20, #64
	mov	x1, #48
	SYSCALL	357
	SHOW	l_get
	ldr	w0, [x20, #100]
	cmn	xzr, xzr
	SHOW	l_asid
	adr	x0, raw
	mov	x1, #2
	mov	x2, #0
	SYSCALL	5
	SHOW	l_open
	mov	x21, x27
	/* 128 KiB from offset 0 into an untouched buffer: longer than one driver chunk */
	mov	x0, x21
	add	x1, x20, #0x4000
	mov	x2, #0x20000
	mov	x3, #0
	SYSCALL	153
	SHOW	l_read
	add	x1, x20, #0x4000
	ldr	w0, [x1, #1024]
	cmn	xzr, xzr
	SHOW	l_sig
	mov	x0, x21
	add	x1, x20, #0x4000
	mov	x2, #512
	mov	x3, #100
	SYSCALL	153
	SHOW	l_unal
	/* pattern into the padding at 240 MiB, past the volume */
	mov	x4, #0
	add	x1, x20, #0x4000
1:	str	x4, [x1, x4]
	add	x4, x4, #8
	cmp	x4, #0x20000
	b.ne	1b
	mov	x0, x21
	mov	x2, #0x20000
	mov	x3, #0xf000000
	SYSCALL	154
	SHOW	l_write
	mov	x0, x21
	add	x1, x20, #0x4000
	mov	x2, #512
	mov	x3, #0x10000000
	SYSCALL	153
	SHOW	l_eof
	adr	x1, done
	bl	puts
2:	wfe
	b	2b
result:	mov	x25, x30
	sub	sp, sp, #32
	adr	x1, l_ok
	adr	x2, l_err
	cmp	w26, #0
	csel	x1, x1, x2, eq
	bl	puts
	mov	x4, #60
	mov	x5, sp
3:	lsr	x6, x27, x4
	and	x6, x6, #15
	add	x7, x6, #'0'
	cmp	x6, #10
	add	x8, x6, #('a' - 10)
	csel	x7, x7, x8, lo
	strb	w7, [x5], #1
	subs	x4, x4, #4
	b.pl	3b
	mov	w7, #10
	strh	w7, [x5]
	mov	x1, sp
	bl	puts
	add	sp, sp, #32
	ret	x25
puts:	mov	x2, #0
1:	ldrb	w3, [x1, x2]
	cbz	w3, 2f
	add	x2, x2, #1
	b	1b
2:	mov	x0, x19
	SYSCALL	4
	ret
cons:	.asciz "/dev/console"
raw:	.asciz "/dev/rsdroot0"
l_ok:	.asciz " ok 0x"
l_err:	.asciz " ERRNO 0x"
l_set:	.asciz "probe: setaudit_addr"
l_get:	.asciz "probe: getaudit_addr"
l_asid:	.asciz "probe: asid"
l_open:	.asciz "probe: open rsdroot0 rw"
l_read:	.asciz "probe: raw read 128K"
l_sig:	.asciz "probe: word at 1024"
l_unal:	.asciz "probe: raw read unaligned"
l_write: .asciz "probe: raw write 128K"
l_eof:	.asciz "probe: raw read at end"
done:	.asciz "PROBE DONE\n"
