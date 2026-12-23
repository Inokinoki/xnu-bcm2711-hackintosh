/*
 * PID 1 for patch 0055 (boot-arg a72_arm64e=1): uses instructions the Cortex-A72 does not have and checks
 * the results, mostly for what tools/a72-compat cannot see: page faults inside the kernel's exclusive
 * pairs, copy-on-write, two CPUs, a bad address and the saved vector registers. Raw XNU syscalls like
 * pi-pagesize.S. Prints one line per check, then "ARM64E PASS" or "ARM64E FAIL".
 */
#define SYS_exit	1
#define SYS_fork	2
#define SYS_write	4
#define SYS_open	5
#define SYS_wait4	7
#define SYS_mmap	197
#define SYS_select	93
#define ROUNDS		20000

	.arch	armv8.5-a+sha3
	.text
	.globl	_start
	.p2align 2

/* CHECK label: the last comparison must have been equal */
.macro CHECK name
	cset	w0, eq
	adr	x1, \name
	bl	report
.endm
.macro SYSCALL nr
	mov	x16, #\nr
	svc	#0x80
.endm

_start:
	mov	x9, sp
	and	x9, x9, #~15
	mov	sp, x9
	sub	sp, sp, #64
	adr	x0, path
	mov	x1, #2
	mov	x2, #0
	SYSCALL	SYS_open
	b.cs	hang
	mov	x19, x0
	mov	w28, #0				/* failures */
	adr	x1, banner
	bl	puts

	/* pointer authentication: call, authenticated return, authenticated load */
	mov	x0, #20
	adr	x8, fib
	paciza	x8
	blraaz	x8
	mov	x9, #6765
	cmp	x0, x9
	CHECK	t_pac
	adr	x8, magic
	pacdza	x8
	ldraa	x0, [x8]
	ldr	x9, magic
	cmp	x0, x9
	CHECK	t_ldraa

	/* private memory nobody has touched: the page fault happens inside the kernel's LDAXR/STLXR */
	mov	x3, #0x1002			/* MAP_ANON | MAP_PRIVATE */
	bl	map
	mov	x20, x0
	mov	x1, #7
	ldaddal	x1, x2, [x20]
	ldr	x3, [x20]
	cmp	x2, #0
	ccmp	x3, #7, #0, eq
	CHECK	t_fault
	add	x4, x20, #0x4000		/* the next page, with a pair */
	mov	x0, #0
	mov	x1, #0
	mov	x2, #5
	mov	x3, #6
	caspal	x0, x1, x2, x3, [x4]
	ldp	x5, x6, [x4]
	cmp	x5, #5
	ccmp	x6, #6, #0, eq
	CHECK	t_casp

	/* vector registers and flags in the saved state */
	movi	v1.16b, #0x0f
	movi	v2.16b, #0x33
	movi	v3.16b, #0x55
	eor3	v31.16b, v1.16b, v2.16b, v3.16b
	mov	x0, v31.d[0]
	mov	x1, v31.d[1]
	ldr	x2, eor3_result
	cmp	x0, x2
	ccmp	x1, x2, #0, eq
	CHECK	t_vector
	cmp	xzr, xzr			/* C set */
	cfinv
	cset	w0, cc
	cmp	w0, #1
	CHECK	t_flags

	/* shared memory, two processes on (hopefully) two CPUs */
	mov	x3, #0x1001			/* MAP_ANON | MAP_SHARED */
	bl	map
	mov	x21, x0
	SYSCALL	SYS_fork
	mov	x22, x1				/* 1 in the child */
	mov	x23, #ROUNDS
	mov	x1, #1
1:	ldaddal	x1, x2, [x21]
	add	x5, x21, #64
2:	ldapr	w3, [x5]
	add	w4, w3, #1
	mov	w6, w3
	casal	w6, w4, [x5]
	cmp	w6, w3
	b.ne	2b
	subs	x23, x23, #1
	b.ne	1b
	cbz	x22, 3f
	ldadd	x1, x2, [x20]			/* child: copy-on-write, the parent must not see it */
	ldr	x3, [x20]
	cmp	x3, #8
	cset	w0, ne
	SYSCALL	SYS_exit
3:	bl	wait
	mov	w24, w0
	ldr	x0, [x21]
	ldr	w1, [x21, #64]
	mov	x2, #(2 * ROUNDS)
	cmp	x0, x2
	ccmp	x1, x2, #0, eq
	CHECK	t_smp
	ldr	x0, [x20]
	cmp	x0, #7
	ccmp	w24, #0, #0, eq
	CHECK	t_cow

	/* a bad address must be a memory error (SIGSEGV or SIGBUS), and a misaligned one SIGBUS */
	SYSCALL	SYS_fork
	cbz	x1, 4f
	mov	x3, #0x1000
	ldadd	x3, x2, [x3]
	mov	x0, #0
	SYSCALL	SYS_exit
4:	bl	wait
	and	w0, w0, #0x7f
	cmp	w0, #11
	ccmp	w0, #10, #4, ne
	CHECK	t_bad
	SYSCALL	SYS_fork
	cbz	x1, 5f
	add	x3, x20, #1
	ldadd	x3, x2, [x3]
	mov	x0, #0
	SYSCALL	SYS_exit
5:	bl	wait
	and	w0, w0, #0x7f
	cmp	w0, #10
	CHECK	t_align
	/* still an illegal instruction: one that nobody emulates */
	SYSCALL	SYS_fork
	cbz	x1, 6f
	udf	#0
	mov	x0, #0
	SYSCALL	SYS_exit
6:	bl	wait
	and	w0, w0, #0x7f
	cmp	w0, #4
	CHECK	t_udf

	adr	x1, pass
	adr	x2, fail
	cmp	w28, #0
	csel	x1, x1, x2, eq
	bl	puts
tick:
	mov	x0, #0
	mov	x1, #0
	mov	x2, #0
	mov	x3, #0
	adr	x4, five_sec
	SYSCALL	SYS_select
	b	tick
hang:	b	hang

/* x0 = fib(x0), every return authenticated */
fib:	cmp	x0, #2
	b.hs	1f
	ret
1:	paciasp
	stp	x29, x30, [sp, #-32]!
	stp	x10, x11, [sp, #16]
	mov	x10, x0
	sub	x0, x10, #1
	bl	fib
	mov	x11, x0
	sub	x0, x10, #2
	bl	fib
	add	x0, x0, x11
	ldp	x10, x11, [sp, #16]
	ldp	x29, x30, [sp], #32
	retaa

/* x0 = mmap(0, 32K, RW, x3, -1, 0) */
map:	mov	x0, #0
	mov	x1, #0x8000
	mov	x2, #3
	mov	x4, #-1
	mov	x5, #0
	SYSCALL	SYS_mmap
	b.cs	hang
	ret

/* w0 = wait status of the child x0 */
wait:	mov	x1, sp
	str	xzr, [x1]
	mov	x2, #0
	mov	x3, #0
	SYSCALL	SYS_wait4
	b.cs	hang
	ldr	w0, [sp]
	ret

/* x1 = name, w0 = passed */
report:	mov	x25, x30
	mov	w26, w0
	bl	puts
	adr	x1, ok
	cbnz	w26, 1f
	add	w28, w28, #1
	adr	x1, bad
1:	mov	x30, x25
	b	puts

puts:	mov	x2, #0
1:	ldrb	w3, [x1, x2]
	cbz	w3, 2f
	add	x2, x2, #1
	b	1b
2:	mov	x0, x19
	SYSCALL	SYS_write
	ret

	.p2align 3
five_sec:	.quad	5, 0
eor3_result:	.quad	0x6969696969696969
magic:		.quad	0x0123456789abcdef
path:		.asciz	"/dev/console"
banner:		.asciz	"\n*** arm64e instructions on the Cortex-A72 (PID 1) ***\n"
t_pac:		.asciz	"arm64e: PAC calls and returns"
t_ldraa:	.asciz	"arm64e: LDRAA"
t_fault:	.asciz	"arm64e: LDADD on an untouched page"
t_casp:		.asciz	"arm64e: CASP on an untouched page"
t_vector:	.asciz	"arm64e: EOR3 (vector registers)"
t_flags:	.asciz	"arm64e: CFINV (flags)"
t_smp:		.asciz	"arm64e: LDADD and CAS from two processes"
t_cow:		.asciz	"arm64e: LDADD on a copy-on-write page"
t_bad:		.asciz	"arm64e: LDADD on a bad address is a memory error"
t_align:	.asciz	"arm64e: misaligned LDADD is SIGBUS"
t_udf:		.asciz	"arm64e: UDF is still SIGILL"
ok:		.asciz	": ok\n"
bad:		.asciz	": FAILED\n"
pass:		.asciz	"ARM64E PASS\n"
fail:		.asciz	"ARM64E FAIL\n"
