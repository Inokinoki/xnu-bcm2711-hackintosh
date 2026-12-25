#include "pi.h"
#include <sys/types.h>
typedef uint64_t kqueue_id_t;
extern "C" {
#include <sys/sysctl.h>
extern struct sysctl_oid_list sysctl__security_mac_children;
}
/* security.mac.sandbox.sentinel: libsystem_sandbox appends it to temporary file names */
static char sentinel[] = ".sb-00002711";
static struct sysctl_oid_list sbox;
static struct sysctl_oid osb, ose;
static void oid(struct sysctl_oid *o, struct sysctl_oid_list *par, int kind, void *a1, int a2, const char *n, int (*h)SYSCTL_HANDLER_ARGS, const char *f) {
	o->oid_parent = par; o->oid_number = OID_AUTO; o->oid_kind = kind | CTLFLAG_OID2 | CTLFLAG_LOCKED; o->oid_arg1 = a1; o->oid_arg2 = a2; o->oid_name = n; o->oid_handler = h; o->oid_fmt = f; o->oid_descr = ""; o->oid_version = SYSCTL_OID_VERSION;
	sysctl_register_oid(o);
}
void pi_sent_init() {
	oid(&osb, &sysctl__security_mac_children, CTLTYPE_NODE | CTLFLAG_RD, &sbox, 0, "sandbox", 0, "N");
	oid(&ose, &sbox, CTLTYPE_STRING | CTLFLAG_RD, sentinel, sizeof(sentinel), "sentinel", sysctl_handle_string, "A");
	IOLog("PIGFX sandbox sentinel\n");
}
