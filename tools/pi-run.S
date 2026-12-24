/*
 * PID 1 that runs a list of programs one after the other with the console as stdin/stdout/stderr, and prints
 * how each one ended (wait4 status: 0x0 = exit 0, 0x4 = SIGILL, 0xb = SIGSEGV ...). For trying Apple's own
 * binaries (docs/arm64e-on-a72.md). Built like tools/pi-pagesize.S: SRC=pi-run.S tools/mkpi-init.sh OUT.
 */
#define SYS_exit	1
#define SYS_fork	2
#define SYS_write	4
#define SYS_open	5
#define SYS_wait4	7
#define SYS_execve	59
#define SYS_dup2	90
#define SYS_select	93

.macro SYSCALL nr
	mov	x16, #\nr
	svc	#0x80
.endm

	.text
	.globl	_start
	.p2align 2
_start:
	mov	x9, sp
	and	x9, x9, #~15
	mov	sp, x9
	sub	sp, sp, #256
	adr	x0, console
	mov	x1, #2
	mov	x2, #0
	SYSCALL	SYS_open
	b.cs	idle
	mov	x19, x0
	mov	x20, #0
1:	mov	x0, x19
	mov	x1, x20
	SYSCALL	SYS_dup2
	add	x20, x20, #1
	cmp	x20, #3
	b.ne	1b

	adr	x20, commands
next:	ldrb	w0, [x20]
	cbz	w0, finished
	adr	x0, running
	bl	say
	mov	x0, x20
	bl	say
	adr	x0, newline
	bl	say

	/* argv at sp: the strings up to an empty one; x20 = the next command */
	mov	x21, x20
	mov	x1, sp
2:	str	x20, [x1], #8
3:	ldrb	w0, [x20], #1
	cbnz	w0, 3b
	ldrb	w0, [x20]
	cbnz	w0, 2b
	str	xzr, [x1]
	add	x20, x20, #1

	SYSCALL	SYS_fork
	cbz	x1, 4f				/* x1 = 1 in the child */
	mov	x0, x21
	mov	x1, sp
	adr	x3, path_env
	stp	x3, xzr, [sp, #240]
	add	x2, sp, #240
	SYSCALL	SYS_execve
	orr	x0, x0, #0x80			/* execve failed: exit status 0x80 | errno */
	SYSCALL	SYS_exit
4:	add	x1, sp, #240
	str	xzr, [x1]
	mov	x2, #0
	mov	x3, #0
	SYSCALL	SYS_wait4
	adr	x0, status
	bl	say
	ldr	w22, [sp, #240]
	mov	x23, #12
5:	lsr	w0, w22, w23
	and	w0, w0, #15
	cmp	w0, #10
	mov	w1, #('a' - 10)
	mov	w2, #'0'
	csel	w1, w1, w2, hs
	add	w0, w0, w1
	strb	w0, [sp, #240]
	strb	wzr, [sp, #241]
	add	x0, sp, #240
	bl	say
	subs	x23, x23, #4
	b.pl	5b
	adr	x0, newline
	bl	say
	b	next

finished:
	adr	x0, done
	bl	say
idle:	mov	x0, #0
	mov	x1, #0
	mov	x2, #0
	mov	x3, #0
	adr	x4, five_sec
	SYSCALL	SYS_select
	b	idle

/* write the string at x0 to the console */
say:	mov	x1, x0
	mov	x2, #0
1:	ldrb	w3, [x1, x2]
	cbz	w3, 2f
	add	x2, x2, #1
	b	1b
2:	mov	x0, x19
	SYSCALL	SYS_write
	ret

	.p2align 3
five_sec:	.quad	5, 0
console:	.asciz	"/dev/console"
path_env:	.asciz	"PATH=/bin:/usr/bin:/sbin:/usr/sbin"
running:	.asciz	"\nrun: "
status:		.asciz	"run: wait status 0x"
newline:	.asciz	"\n"
done:		.asciz	"\nrun: all done\n"
/* each command: its arguments, then an empty string; an empty command ends the list */
commands:
	.asciz	"/bin/echo", "hello from Apple's echo", ""
	.asciz	"/usr/bin/uname", "-a", ""
	.asciz	"/bin/ls", "-l", "/", ""
	.asciz	"/bin/zsh", "-f", "-c", "echo zsh $ZSH_VERSION on $MACHTYPE: $((6*7)); ls /usr/lib | while read f; do echo piped $f; done; printf '%.3f\\n' $((10/4.0))", ""
	.byte	0
