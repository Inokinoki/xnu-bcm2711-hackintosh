/*
 * An ARMv8.3+ program (pointer authentication, LSE atomics, RCpc) on a Cortex-A72: without an
 * argument it dies of SIGILL, with "emulate" a SIGILL handler does what the kernel patch does.
 */
#define _GNU_SOURCE
#include "shim.h"
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <ucontext.h>

static unsigned long traps;

static void on_sigill(int sig, siginfo_t *info, void *context) {
	mcontext_t *m = &((ucontext_t *)context)->uc_mcontext;
	struct fpsimd_context *fp = (void *)m->__reserved;   /* the first record */
	a72_state_t st = {.sp = m->sp, .pc = m->pc, .nzcv = (uint32_t)m->pstate & 0xf0000000u, .q = (void *)fp->vregs};
	(void)info;
	memcpy(st.x, m->regs, sizeof st.x);
	if (a72_emulate(&st, *(uint32_t *)m->pc) != A72_EMULATE_DONE) {
		signal(sig, SIG_DFL);
		return;
	}
	__atomic_fetch_add(&traps, 1, __ATOMIC_RELAXED);
	memcpy(m->regs, st.x, sizeof st.x);
	m->sp = st.sp;
	m->pc = st.pc;
	m->pstate = (m->pstate & ~0xf0000000ull) | st.nzcv;
}

#define NEW __attribute__((noinline, target("arch=armv8.4-a,branch-protection=pac-ret+leaf+b-key")))
enum { THREADS = 4, ROUNDS = 5000 };
static uint64_t counter, casp_pair[2] __attribute__((aligned(16)));
static uint32_t cas_counter;

NEW static uint64_t fib(uint64_t n) { return n < 2 ? n : fib(n - 1) + fib(n - 2); }

NEW static void *worker(void *arg) {
	for (int i = 0; i < ROUNDS; i++) {
		uint64_t old, one = 1;
		__asm__ volatile("ldaddal %1, %0, [%2]" : "=r"(old) : "r"(one), "r"(&counter) : "memory");
		uint32_t seen, want;
		do {
			__asm__ volatile("ldapr %w0, [%1]" : "=r"(want) : "r"(&cas_counter) : "memory");
			seen = want;
			__asm__ volatile("casal %w0, %w1, [%2]" : "+r"(seen) : "r"(want + 1), "r"(&cas_counter) : "memory");
		} while (seen != want);
		uint64_t elo = 0, ehi = 0;
		for (;;) {
			register uint64_t lo __asm__("x4") = elo, hi __asm__("x5") = ehi;
			register uint64_t nlo __asm__("x6") = elo + 1, nhi __asm__("x7") = ehi + 2;
			__asm__ volatile("caspal x4, x5, x6, x7, [%4]" : "+r"(lo), "+r"(hi) : "r"(nlo), "r"(nhi), "r"(casp_pair) : "memory");
			if (lo == elo && hi == ehi) break;
			elo = lo; ehi = hi;
		}
	}
	return arg;
}

int main(int argc, char **argv) {
	(void)argv;
	if (argc > 1) {
		struct sigaction sa = {.sa_sigaction = on_sigill, .sa_flags = SA_SIGINFO};
		sigaction(SIGILL, &sa, 0);
	}
	const uint64_t f = fib(15);
	pthread_t t[THREADS];
	for (int i = 0; i < THREADS; i++) pthread_create(&t[i], 0, worker, 0);
	for (int i = 0; i < THREADS; i++) pthread_join(t[i], 0);
	const uint64_t n = THREADS * ROUNDS;
	const int ok = f == 610 && counter == n && cas_counter == n && casp_pair[0] == n && casp_pair[1] == 2 * n;
	printf("fib %lu, ldadd %lu, cas %u, casp %lu/%lu, %lu instructions emulated\n%s\n", f, counter, cas_counter,
	    casp_pair[0], casp_pair[1], traps, ok ? "E2E PASS" : "E2E FAIL");
	return !ok;
}
