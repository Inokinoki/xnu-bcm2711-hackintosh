/* The kernel's macros, reduced to what the a72_user_* routines need outside of it */
#define EXT(x) x
#define LEXT(x) x:
.macro ARM64_STACK_PROLOG
.endm
.macro ARM64_STACK_EPILOG
	ret
.endm
.macro PUSH_FRAME
	stp x29, x30, [sp, #-16]!
.endm
.macro POP_FRAME
	ldp x29, x30, [sp], #16
.endm
.macro COPYIO_RECOVER_RANGE end
	.align 3
.endm
