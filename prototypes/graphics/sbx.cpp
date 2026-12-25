#include "pi.h"
#include <sys/types.h>
#include <sys/kernel_types.h>
typedef uint64_t kqueue_id_t;
extern "C" {
#include <security/mac_policy.h>
#include <sys/systm.h>
}
/* the calls Apple's sandbox policy answers, for a system where nothing is sandboxed */
static int sbx_syscall(struct proc *p, int call, user_addr_t arg) {
	static uint64_t logged[5]; uint64_t a[7];
	switch (call) {
	case 0: case 1: case 2: case 22: return 0;
	case 3: case 7: case 8: return 0;      /* note, release/refresh a file permission */
	case 5: { static const char tok[] = "invalid"; /* the token libsystem_sandbox itself uses for "nothing to grant" */
		int e = copyin(arg, a, sizeof(a)); return e ? e : copyout(tok, a[4], sizeof(tok)); }
	case 6: { uint64_t z = 0; int e = copyin(arg, a, 24); return e ? e : copyout(&z, a[2], 8); }
	case 12: case 21: case 29: return 0;   /* may this client...? yes; drop a reference */
	case 28: { uint64_t one = 1; int e = copyin(arg, a, 24); return e ? e : copyout(&one, a[2], 8); } /* a reference to a client's sandbox */
	case 261: return 0;                    /* storage class of a protected folder: not enforced */
	}
	if (call >= 0 && call < 320 && !(logged[call / 64] >> (call % 64) & 1)) { logged[call / 64] |= 1ull << (call % 64); PILOG("sandbox call %d refused", call); }
	return ENOPOLICY;
}
/* responsibility: which program is accountable for a process (the rest of Quarantine is not provided) */
#define NRESP 256
static struct { int pid, resp; } resp[NRESP]; static uint32_t nresp;
static int qtn_syscall(struct proc *p, int call, user_addr_t arg) {
	static uint64_t logged; uint64_t a[5]; int e, self = proc_selfpid();
	switch (call) {
	case 180: { if ((e = copyin(arg, a, sizeof(a)))) return e;
		uint64_t r = (uint32_t)a[0], z = 0; for (int i = 0; i < NRESP; i++) if (resp[i].pid == (int)a[0] && resp[i].resp) r = (uint32_t)resp[i].resp;
		uint64_t len = 0; if (a[1] && (e = copyout(&r, a[1], 8))) return e; if (a[2] && (e = copyout(&r, a[2], 8))) return e;
		if (a[3] && (e = copyout(&len, a[3], 8))) return e; return 0; }
	case 181: { if ((e = copyin(arg, a, 16))) return e; int who = a[0] ? (int)a[0] : self, i;
		for (i = 0; i < NRESP; i++) if (resp[i].pid == who) break; if (i == NRESP) i = nresp++ % NRESP;
		resp[i].pid = who; resp[i].resp = (int)a[1]; return 0; }
	case 80: case 82: case 84: case 85: case 88: return ENOATTR; /* not quarantined */
	case 81: case 83: case 87: case 89: return 0; /* setting it has no effect */
	case 183: case 184: case 185: case 186: case 187: return 0;
	}
	int b = call - 80; if (b >= 0 && b < 64 && !(logged >> b & 1)) { logged |= 1ull << b; PILOG("quarantine call %d refused", call); }
	return ENOPOLICY;
}
static struct mac_policy_ops *qops; static struct mac_policy_conf qconf; static mac_policy_handle_t qhnd;
static struct mac_policy_ops *ops; static struct mac_policy_conf conf; static mac_policy_handle_t hnd;
void pi_sbx_init() {
	ops = (struct mac_policy_ops *)pi_zalloc(sizeof(*ops)); qops = (struct mac_policy_ops *)pi_zalloc(sizeof(*ops)); if (!ops || !qops) return;
	ops->mpo_policy_syscall = sbx_syscall; qops->mpo_policy_syscall = qtn_syscall;
	conf.mpc_name = "Sandbox"; conf.mpc_fullname = "No sandbox"; conf.mpc_ops = ops; conf.mpc_loadtime_flags = MPC_LOADTIME_FLAG_UNLOADOK;
	qconf.mpc_name = "Quarantine"; qconf.mpc_fullname = "Responsibility only"; qconf.mpc_ops = qops; qconf.mpc_loadtime_flags = MPC_LOADTIME_FLAG_UNLOADOK;
	IOLog("PIGFX quarantine policy: %d\n", mac_policy_register(&qconf, &qhnd, 0));
	IOLog("PIGFX sandbox policy: %d\n", mac_policy_register(&conf, &hnd, 0));
}
