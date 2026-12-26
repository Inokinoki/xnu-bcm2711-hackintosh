/*
 * What the Pi 4's firmware starts at address 0, in EL3, on all four cores (config.txt: armstub=armstub.bin). The stock
 * stub hands over in non-secure EL2 with all interrupts in the GIC's group 1; the kernel's timer is a FIQ, group 0,
 * which only the secure side can configure. This one prepares the cores in the same way (values as in raspberrypi/tools,
 * armstubs/armstub8.S) and jumps to the loader still in EL3; start.S goes on to secure EL1.
 *
 * The firmware reads and patches the words from 0xf0 on. Cores 1-3 wait for an address at 0xe0, 0xe8 and 0xf0, as with
 * the stock stub.
 */
	.text
	.globl _start
_start:
#ifndef QEMU_TEST				/* QEMU has no such registers, and no firmware that fills in the words below */
	ldr	x0, =0xff800000			/* local control: crystal clock for the timer, step 1 */
	str	wzr, [x0]
	mov	w1, #0x80000000
	str	w1, [x0, #8]			/* prescaler: 1 */
#endif
	mrs	x0, s3_1_c11_c0_2		/* L2CTLR_EL1: cache latency 3 */
	mov	x1, #0x22
	orr	x0, x0, x1
	msr	s3_1_c11_c0_2, x0
	ldr	x0, =54000000
	msr	cntfrq_el0, x0
	msr	cntvoff_el2, xzr
	msr	cptr_el3, xzr			/* no traps of floating point */
	mov	x0, #0x73
	msr	actlr_el3, x0
	mov	x0, #(1 << 6)			/* CPUECTLR_EL1.SMPEN: before any cache is used */
	msr	s3_1_c15_c2_1, x0
	isb

	mrs	x6, mpidr_el1
	and	x6, x6, #3
	cbz	x6, 2f
	adr	x5, spin
1:	wfe
	ldr	x4, [x5, x6, lsl #3]
	cbz	x4, 1b
	mov	x0, xzr
	br	x4
2:	ldr	w4, kernel
	ldr	w0, dtb
	br	x4
	.ltorg

	.org	0xd8
spin:	.quad	0, 0, 0
	.org	0xf0
#ifdef QEMU_TEST
	.word	0, 0
dtb:	.word	0
kernel:	.word	0x80000
#else
	.word	0x5afe570b			/* magic */
	.word	0				/* version */
dtb:	.word	0
kernel:	.word	0
#endif
