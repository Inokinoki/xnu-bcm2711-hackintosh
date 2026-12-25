#pragma once
#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
extern "C" { void *pi_zalloc(vm_size_t) __asm("_IOMallocZero_external"); void pi_free(void *, vm_size_t) __asm("_IOFree"); int proc_selfpid(void); void proc_selfname(char *, int); }
#define PILOG(f, ...) do { char pn_[24]; proc_selfname(pn_, sizeof(pn_)); IOLog("PIGFX %s[%d] " f "\n", pn_, proc_selfpid(), ##__VA_ARGS__); } while (0)
/* log an external method call: selector and argument shape */
static inline void pilogcall(const char *who, uint32_t sel, IOExternalMethodArguments *a) {
	PILOG("%s sel %u in:%u scalars %u bytes(+%s) out:%u scalars %u bytes(+%s) [%llx %llx %llx]", who, sel, a->scalarInputCount, a->structureInputSize,
	    a->structureInputDescriptor ? "ool" : "-", a->scalarOutputCount, a->structureOutputSize, a->structureOutputDescriptor ? "ool" : "-",
	    a->scalarInputCount > 0 ? a->scalarInput[0] : 0, a->scalarInputCount > 1 ? a->scalarInput[1] : 0, a->scalarInputCount > 2 ? a->scalarInput[2] : 0);
}
template<class S, class C> static IOReturn piNewClient(S *self, task_t t, void *sec, UInt32 type, IOUserClient **h) {
	C *c = new C;
	if (!c) return kIOReturnNoMemory;
	if (!c->initWithTask(t, sec, type)) { c->release(); return kIOReturnBadArgument; }
	if (!c->attach(self)) { c->release(); return kIOReturnUnsupported; }
	if (!c->start(self)) { c->detach(self); c->release(); return kIOReturnUnsupported; }
	*h = c; return kIOReturnSuccess;
}
template<class S> static S *piPublish(const char *name) {
	S *s = new S;
	if (!s || !s->init((OSDictionary *)0)) { IOLog("PIGFX %s: init failed\n", name); return 0; }
	IOService *res = IOService::getResourceService();
	if (!s->attach(res) || !s->start(res)) { IOLog("PIGFX %s: start failed\n", name); return 0; }
	s->setName(name); s->registerService(kIOServiceSynchronous);
	IOLog("PIGFX %s published\n", name); return s;
}
