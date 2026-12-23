/* User memory for a72_emulate.c on Linux, through the kernel patch's own assembly (user_asm.S). */
#pragma once
#include <arm64/a72_emulate.h>
#include <errno.h>
#include <string.h>

#define DECL(b) \
	extern int _a72_user_load##b(const char *, uint64_t *); \
	extern int _a72_user_store##b(const char *, uint64_t); \
	extern int _a72_user_cas##b(const char *, uint64_t, uint64_t, uint64_t *);
DECL(8) DECL(16) DECL(32) DECL(64)
extern int _a72_user_cas128(const char *, const uint64_t *, const uint64_t *, uint64_t *);

/* addresses below 64 KiB stand for unmapped user memory */
#define UNMAPPED(a) ((a) < 0x10000)

int a72_user_load(uint64_t a, unsigned size, uint64_t *v) {
	*v = 0;
	if (UNMAPPED(a)) return EFAULT;
	if (a & (size - 1)) { memcpy(v, (void *)a, size); return 0; }
	return size == 1 ? _a72_user_load8((char *)a, v) : size == 2 ? _a72_user_load16((char *)a, v) :
	    size == 4 ? _a72_user_load32((char *)a, v) : _a72_user_load64((char *)a, v);
}
int a72_user_store(uint64_t a, unsigned size, uint64_t v) {
	if (UNMAPPED(a)) return EFAULT;
	if (a & (size - 1)) { memcpy((void *)a, &v, size); return 0; }
	return size == 1 ? _a72_user_store8((char *)a, v) : size == 2 ? _a72_user_store16((char *)a, v) :
	    size == 4 ? _a72_user_store32((char *)a, v) : _a72_user_store64((char *)a, v);
}
int a72_user_cas(uint64_t a, unsigned size, const uint64_t e[2], const uint64_t d[2], uint64_t o[2]) {
	if (UNMAPPED(a)) return EFAULT;
	o[1] = 0;
	return size == 1 ? _a72_user_cas8((char *)a, e[0], d[0], o) : size == 2 ? _a72_user_cas16((char *)a, e[0], d[0], o) :
	    size == 4 ? _a72_user_cas32((char *)a, e[0], d[0], o) : size == 8 ? _a72_user_cas64((char *)a, e[0], d[0], o) :
	    _a72_user_cas128((char *)a, e, d, o);
}
