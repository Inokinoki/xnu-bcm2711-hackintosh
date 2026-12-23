/*
 * Runs random encodings of every emulated instruction natively (QEMU -cpu max) and through
 * a72_emulate(), and compares all registers, flags and memory. With "ROUNDS FILE" it writes
 * encodings and the emulator's verdict for check_decode.py instead.
 */
#define _GNU_SOURCE
#include "shim.h"
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>

struct cpu { uint64_t x[16], q[32][2], nzcv; };
extern void run_native(struct cpu *, void *code);
__asm__(
"	.text\n	.globl run_native\nrun_native:\n"
"	stp x29, x30, [sp, #-112]!\n stp x19, x20, [sp, #16]\n"
"	stp d8, d9, [sp, #48]\n stp d10, d11, [sp, #64]\n stp d12, d13, [sp, #80]\n stp d14, d15, [sp, #96]\n"
"	mov x19, x0\n mov x20, x1\n add x17, x19, #128\n"
"	.irp n,0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31\n"
"	ldr q\\n, [x17], #16\n .endr\n"
"	ldr x16, [x17]\n msr nzcv, x16\n"
"	ldp x0, x1, [x19]\n ldp x2, x3, [x19, #16]\n ldp x4, x5, [x19, #32]\n ldp x6, x7, [x19, #48]\n"
"	ldp x8, x9, [x19, #64]\n ldp x10, x11, [x19, #80]\n ldp x12, x13, [x19, #96]\n ldp x14, x15, [x19, #112]\n"
"	blr x20\n"
"	stp x0, x1, [x19]\n stp x2, x3, [x19, #16]\n stp x4, x5, [x19, #32]\n stp x6, x7, [x19, #48]\n"
"	stp x8, x9, [x19, #64]\n stp x10, x11, [x19, #80]\n stp x12, x13, [x19, #96]\n stp x14, x15, [x19, #112]\n"
"	add x17, x19, #128\n"
"	.irp n,0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31\n"
"	str q\\n, [x17], #16\n .endr\n"
"	mrs x16, nzcv\n str x16, [x17]\n"
"	ldp d8, d9, [sp, #48]\n ldp d10, d11, [sp, #64]\n ldp d12, d13, [sp, #80]\n ldp d14, d15, [sp, #96]\n"
"	ldp x19, x20, [sp, #16]\n ldp x29, x30, [sp], #112\n ret\n");

enum { ALU, MEM, DECODE_ONLY };
/* match, and the bits that vary. When run, registers are limited to x0-x15 and xzr. */
static const struct { const char *name; uint32_t match, vary; int kind; } groups[] = {
	{"LSE",     0x38200000, 0xc0dff3ff, MEM}, {"CAS",   0x08a07c00, 0xc05f83ff, MEM},
	{"CASP",    0x08207c00, 0x405f83ff, MEM}, {"LDAPR", 0x38bfc000, 0xc00003ff, MEM},
	{"LDAPUR",  0x19000000, 0xc0dff3ff, MEM},
	{"RMIF",    0xba000400, 0x001f83ef, ALU}, {"SETF",  0x3a00080d, 0x000043e0, ALU},
	{"CFINV",   0xd500401f, 0, ALU}, {"XAFLAG", 0xd500403f, 0, ALU}, {"AXFLAG", 0xd500405f, 0, ALU},
	{"AES",     0x4e284800, 0x000033ff, ALU}, {"PMULL", 0x0ee0e000, 0x401f03ff, ALU},
	{"SHA3reg", 0x5e000000, 0x001f73ff, ALU}, {"SHA2reg", 0x5e280800, 0x000033ff, ALU},
	{"SHA512",  0xce608000, 0x001f0fff, ALU}, {"SHA512SU0", 0xcec08000, 0x3ff, ALU},
	{"EOR3",    0xce000000, 0x003f7fff, ALU}, {"XAR",   0xce800000, 0x001fffff, ALU},
	{"PAC",     0xdac10000, 0x0000ffff, DECODE_ONLY}, {"PACGA", 0x9ac03000, 0x001f03ff, DECODE_ONLY},
	{"BRAA",    0xd61f0800, 0x01e007ff, DECODE_ONLY}, {"RETAA", 0xd65f0bff, 0x400, DECODE_ONLY},
	{"LDRAA",   0xf8200400, 0x00dffbff, DECODE_ONLY}, {"SYS",   0xd5000000, 0x003fffff, DECODE_ONLY},
	{"FLAGS",   0xd500401f, 0x000000e0, DECODE_ONLY}, {"PSTATE", 0xd503401f, 0x00000fe0, DECODE_ONLY},
	{"SYSREG",  0xd51b4200, 0x002000ff, DECODE_ONLY}, {"TIMER", 0xd53be000, 0x000000ff, DECODE_ONLY},
};
#define NGROUPS (sizeof groups / sizeof *groups)

static uint64_t seed = 0x9e3779b97f4a7c15;
static uint64_t rnd(void) { seed ^= seed << 13; seed ^= seed >> 7; seed ^= seed << 17; return seed * 0x2545f4914f6cdd1d; }
static uint64_t value(void) {          /* favour edge cases */
	static const uint64_t edge[] = {0, 1, ~0ull, 1ull << 63, 1ull << 31, 0x7fffffff, 0x80, 0x7f, 0x8000, ~0ull >> 1};
	uint64_t r = rnd() >> 8;
	return r % 4 ? rnd() : edge[(r >> 8) % 10];
}
static uint32_t reg16(uint32_t w, int lsb) {
	return (w >> lsb & 31) == 31 ? w : w & ~(16u << lsb);
}

static int write_words(const char *path, long rounds) {
	static uint64_t q[32][2];
	static _Alignas(16) uint64_t mem[1024];
	FILE *f = fopen(path, "w");
	if (!f) return 1;
	for (unsigned g = 0; g < NGROUPS; g++)
		for (long i = 0; i < rounds; i++) {
			uint32_t w = groups[g].match | ((uint32_t)rnd() & groups[g].vary);
			if (i % 3 == 0) w ^= 1u << (rnd() >> 32) % 32;      /* also just outside of the group */
			a72_state_t st = {.q = q, .sp = (uint64_t)&mem[512]};
			for (int r = 0; r < 31; r++) st.x[r] = (uint64_t)&mem[512];
			fprintf(f, "%08x %d\n", w, a72_emulate(&st, w) != A72_EMULATE_UNKNOWN);
		}
	return fclose(f);
}

int main(int argc, char **argv) {
	const long rounds = argc > 1 ? atol(argv[1]) : 20000;
	if (argc > 2) return write_words(argv[2], rounds);
	uint32_t *code = mmap(0, 4096, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	int bad = 0;
	for (unsigned g = 0; g < NGROUPS; g++) {
		if (groups[g].kind == DECODE_ONLY) continue;
		const char *name = groups[g].name;
		const int mem = groups[g].kind == MEM, casp = !strcmp(name, "CASP"), cas = !strncmp(name, "CAS", 3);
		long ran = 0, errors = 0, stored = 0;
		for (long i = 0; i < rounds; i++) {
			static _Alignas(16) uint64_t start[128], buf[128], emulated[128];
			struct cpu a, b;
			uint32_t w = groups[g].match | ((uint32_t)rnd() & groups[g].vary);
			if (mem) {
				w = reg16(reg16(reg16(w, 0), 5), 16);
				if ((w >> 5 & 31) == 31) w &= ~(16u << 5);           /* no SP base here */
			} else if (!strcmp(name, "RMIF") || !strcmp(name, "SETF")) {
				w = reg16(w, 5);
			}
			for (int r = 0; r < 16; r++) a.x[r] = value();
			for (int r = 0; r < 32; r++) a.q[r][0] = value(), a.q[r][1] = value();
			a.nzcv = (rnd() >> 60) << 28;
			for (int k = 0; k < 128; k++) start[k] = value();
			if (mem) {
				const unsigned size = casp ? (w >> 30 & 1 ? 16 : 8) : 1u << (w >> 30), rs = w >> 16 & 31;
				const unsigned at = 512 + (strcmp(name, "LDAPUR") ? (unsigned)(rnd() >> 61) * size : 0);
				if (cas && rs < 15 && rnd() >> 63) {                 /* let half of the compares succeed */
					memcpy(&a.x[rs], (char *)start + at, 8);
					if (casp && size == 16) memcpy(&a.x[rs + 1], (char *)start + at + 8, 8);
					if (casp && size == 8) a.x[rs + 1] = a.x[rs] >> 32;
				}
				a.x[w >> 5 & 15] = (uint64_t)buf + at;
			}
			if (!strcmp(name, "LDAPUR")) {
				/* FEAT_LSE2: an access across a 16-byte boundary faults natively */
				const uint64_t ea = a.x[w >> 5 & 15] + ((w >> 12 & 511) ^ 256) - 256;
				if ((ea & 15) + (1u << (w >> 30)) > 16) continue;
			}
			a72_state_t st = {.nzcv = (uint32_t)a.nzcv, .pc = 0x1000};
			b = a;
			memcpy(st.x, b.x, sizeof b.x);
			st.q = b.q;
			memcpy(buf, start, sizeof buf);
			const a72_result_t res = a72_emulate(&st, w);
			if (res == A72_EMULATE_UNKNOWN) continue;       /* reserved encoding, see check_decode.py */
			memcpy(emulated, buf, sizeof buf);
			memcpy(buf, start, sizeof buf);
			code[0] = w;
			code[1] = 0xd65f03c0;
			__builtin___clear_cache((char *)code, (char *)(code + 2));
			run_native(&a, code);
			ran++;
			stored += memcmp(buf, start, sizeof buf) != 0;
			if (res != A72_EMULATE_DONE || st.pc != 0x1004 || memcmp(a.x, st.x, sizeof a.x) || memcmp(a.q, b.q, sizeof a.q) ||
			    (a.nzcv >> 28 & 15) != st.nzcv >> 28 || memcmp(buf, emulated, sizeof buf)) {
				if (errors++ < 3) printf("  MISMATCH %s %08x result %d\n", name, w, res);
			}
		}
		printf("%-10s %7ld compared, %ld mismatches", name, ran, errors);
		if (mem) printf(", %ld changed memory", stored);
		puts("");
		bad |= errors != 0 || ran == 0;
	}
	/* native execution cannot check these: signed pointers differ, and faults */
	{
		static uint64_t q[32][2], m[4] = {11, 22, 33, 44};
		a72_state_t s;
#define CHECK(c) do { if (!(c)) { printf("FAILED line %d: %s\n", __LINE__, #c); bad = 1; } } while (0)
#define FRESH() do { memset(&s, 0, sizeof s); s.q = q; s.pc = 0x1000; for (int r = 0; r < 31; r++) s.x[r] = 0x100 + r; s.sp = (uint64_t)&m[1]; } while (0)
#define DONE(w) (a72_emulate(&s, w) == A72_EMULATE_DONE)
		FRESH(); CHECK(DONE(0xd65f0bff) && s.pc == 0x11e);                            /* retaa */
		FRESH(); CHECK(DONE(0xd63f0abf) && s.pc == 0x115 && s.x[30] == 0x1004);        /* blraaz x21 */
		FRESH(); CHECK(DONE(0xd63f0bdf) && s.pc == 0x11e && s.x[30] == 0x1004);        /* blraaz x30 */
		FRESH(); CHECK(DONE(0xd71f0c62) && s.pc == 0x103 && s.x[30] == 0x11e);         /* brab x3, x2 */
		FRESH(); CHECK(DONE(0xdac10020) && s.x[0] == 0x100 && s.pc == 0x1004);         /* pacia x0, x1 */
		FRESH(); CHECK(DONE(0xf8201fe0) && s.x[0] == 33 && s.sp == (uint64_t)&m[2]);   /* ldraa x0, [sp, #8]! */
		FRESH(); CHECK(DONE(0xf87ff7e0) && s.x[0] == 11 && s.sp == (uint64_t)&m[1]);   /* ldraa x0, [sp, #-8] */
		FRESH(); s.sp |= 0xabull << 56; CHECK(DONE(0xf82007e0) && s.x[0] == 22);       /* tagged address */
		FRESH(); CHECK(a72_emulate(&s, 0xf8210000) == A72_EMULATE_FAULT && s.fault_addr == 0x100 &&
		    s.pc == 0x1000 && s.x[0] == 0x100);                                        /* ldadd x1, x0, [x0] */
		FRESH(); s.x[0] = (uint64_t)m + 4;
		CHECK(a72_emulate(&s, 0xf8210000) == A72_EMULATE_MISALIGNED && s.pc == 0x1000);
		FRESH(); CHECK(a72_emulate(&s, 0) == A72_EMULATE_UNKNOWN && a72_emulate(&s, 0xe7ffdefe) == A72_EMULATE_UNKNOWN);
	}
	puts(bad ? "DIFFTEST FAIL" : "DIFFTEST PASS");
	return bad;
}
