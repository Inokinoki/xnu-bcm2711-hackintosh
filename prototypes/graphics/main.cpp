#include "pi.h"
extern "C" { typedef void (*ctor_t)(void); extern ctor_t mod_ctors[]; extern unsigned mod_nctors;
/* module-local typed allocation: the kernel sets up kalloc types only at boot */
void *OSObject_typed_operator_new(struct kalloc_type_view *, vm_size_t n) { return pi_zalloc(n); }
void OSObject_typed_operator_delete(struct kalloc_type_view *, void *p, vm_size_t n) { pi_free(p, n); }
int mod_entry(struct proc *, void *, int *ret);
int __cxa_atexit(void (*)(void *), void *, void *) { return 0; } /* never unloaded */
char __dso_handle; }
void pi_hid_init();

void pi_surf_init(); void pi_fb_init(); void pi_sbx_init();

static int done;
int mod_entry(struct proc *, void *, int *ret) {
	*ret = 0; if (done++) { *ret = 1; return 0; }
	void *h = OSMetaClass::preModLoad("__kernel__");
	IOLog("PIGFX module: %u constructors, load %p\n", mod_nctors, h);
	for (unsigned i = 0; i < mod_nctors; i++) mod_ctors[i]();
	OSReturn r = OSMetaClass::checkModLoad(h) ? OSMetaClass::postModLoad(h) : -1;
	IOLog("PIGFX classes registered: %x\n", r);
	pi_hid_init();

	pi_surf_init(); pi_fb_init(); pi_sbx_init();

	return 0;
}
