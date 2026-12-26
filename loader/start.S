/*
 * BCM2711 loader entry. QEMU's raspi4b (and the Pi firmware) start the image
 * at 0x80000 with x0 = DTB; the kernel wants EL1 with the MMU and caches off.
 * Every core drops EL3 or EL2 -> EL1 here. Core 0 then runs loader_main(); cores 1-3
 * wait in a holding pen until the kernel writes an entry address for them into
 * cpu_release[n] (the ADT's "cpu-release-addr") and sends an event.
 *
 * How the secondary cores get here: QEMU starts all four cores at the ELF entry;
 * the armstub (armstub.S on the card) keeps cores 1-3 in its spin table (0xd8 + 8 * n)
 * until loader_main() writes _start there.
 */
	.section .text.start, "ax"
	.globl _start
_start:
	b	.Lboot

	/*
	 * Holding pen mailbox at a fixed physical address, 0x80040: one 64-bit entry
	 * per core, the physical address to jump to in EL1, MMU off (xnu's reset vector).
	 */
	.balign	64
	.globl	cpu_release
cpu_release:
	.quad	0, 0, 0, 0

.Lboot:
	/*
	 * Pi 4 generic timer: 54 MHz (also written into the ADT timebase-frequency).
	 * CNTFRQ is only writable from the highest exception level; the Pi firmware
	 * already sets it, so write it only when it differs.
	 */
	ldr	x1, =54000000
	mrs	x2, cntfrq_el0
	cmp	x1, x2
	b.eq	1f
	msr	cntfrq_el0, x1
1:
	mrs	x1, CurrentEL
	lsr	x1, x1, #2
	cmp	x1, #3
	b.ne	.Lel2

	/*
	 * EL3 -> secure EL1. The kernel takes its timer as a FIQ and sets up the groups of the GIC, which only the
	 * secure side may do on hardware. (There is no secure EL2 on this CPU.)
	 */
	mov	x1, #((1 << 10) | (3 << 4))	/* SCR_EL3: RW, RES1; not NS */
	msr	scr_el3, x1
	msr	cptr_el3, xzr
	ldr	x1, =0x30d00800			/* SCTLR_EL1 RES1 bits, M=C=I=0 */
	msr	sctlr_el1, x1
	mov	x1, #0x3c5			/* EL1h, DAIF masked */
	msr	spsr_el3, x1
	adr	x1, .Lel1
	msr	elr_el3, x1
	isb
	eret

.Lel2:
	mrs	x1, CurrentEL
	lsr	x1, x1, #2
	cmp	x1, #2
	b.ne	.Lel1

	/* EL2 -> EL1: AArch64 EL1, no traps, timer and counter reachable from EL1 */
	mov	x1, #(1 << 31)			/* HCR_EL2.RW */
	msr	hcr_el2, x1
	mov	x1, #0x33ff
	msr	cptr_el2, x1
	mrs	x1, cnthctl_el2
	orr	x1, x1, #3
	msr	cnthctl_el2, x1
	msr	cntvoff_el2, xzr
	ldr	x1, =0x30d00800			/* SCTLR_EL1 RES1 bits, M=C=I=0 */
	msr	sctlr_el1, x1
	mov	x1, #0x3c5			/* EL1h, DAIF masked */
	msr	spsr_el2, x1
	adr	x1, .Lel1
	msr	elr_el2, x1
	eret

.Lel1:
	ldr	x1, =0x30d00800
	msr	sctlr_el1, x1
	isb
	mrs	x1, mpidr_el1
	and	x1, x1, #3
	cbnz	x1, .Lsecondary

	ldr	x1, =__stack_top
	mov	sp, x1

	/* zero .bss */
	ldr	x1, =__bss_start
	ldr	x2, =__bss_end
1:	cmp	x1, x2
	b.hs	2f
	str	xzr, [x1], #8
	b	1b
2:
	bl	loader_main			/* x0 = DTB, unused for now */

.Lpark:
	wfe
	b	.Lpark

	/* Cores 1-3: no stack, no memory but the mailbox; wait for the kernel. */
.Lsecondary:
	adr	x2, cpu_release
	add	x2, x2, x1, lsl #3
1:	wfe
	ldr	x3, [x2]
	cbz	x3, 1b
	mov	x0, xzr
	br	x3
