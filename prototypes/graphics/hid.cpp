#include "pi.h"
#define INTEL 1
typedef int OSSpinLock_;
#include <IOKit/graphics/IOGraphicsTypes.h>
#include <IOKit/hidsystem/IOHIDShared.h>
class IOHIDSystem : public IOService { OSDeclareDefaultStructors(IOHIDSystem)
public:
	IOBufferMemoryDescriptor *shm;
	bool start(IOService *p) APPLE_KEXT_OVERRIDE;
	IOReturn newUserClient(task_t t, void *sec, UInt32 type, IOUserClient **h) APPLE_KEXT_OVERRIDE;
	void initShmem();
};
class IOHIDUserClient : public IOUserClient { OSDeclareDefaultStructors(IOHIDUserClient)
public:
	IOHIDSystem *owner; UInt32 ctype;
	bool initWithTask(task_t t, void *s, UInt32 ty) APPLE_KEXT_OVERRIDE { ctype = ty; return IOUserClient::initWithTask(t, s, ty); }
	bool start(IOService *p) APPLE_KEXT_OVERRIDE { owner = OSDynamicCast(IOHIDSystem, p); return owner && IOUserClient::start(p); }
	IOReturn clientClose(void) APPLE_KEXT_OVERRIDE { terminate(); return kIOReturnSuccess; }
	IOService *getService(void) APPLE_KEXT_OVERRIDE { return owner; }
	IOReturn registerNotificationPort(mach_port_t port, UInt32 ty, UInt32 rc) APPLE_KEXT_OVERRIDE { releaseNotificationPort(port); return kIOReturnSuccess; }
	IOReturn clientMemoryForType(UInt32 type, IOOptionBits *o, IOMemoryDescriptor **m) APPLE_KEXT_OVERRIDE {
		if (type != 0) return kIOReturnBadArgument;
		owner->shm->retain(); *o = 0; *m = owner->shm; return kIOReturnSuccess; }
	IOReturn setProperties(OSObject *) APPLE_KEXT_OVERRIDE { return kIOReturnSuccess; }
	IOReturn externalMethod(uint32_t sel, IOExternalMethodArguments *a, IOExternalMethodDispatch *, OSObject *, void *) APPLE_KEXT_OVERRIDE;
};
OSDefineMetaClassAndStructors(IOHIDSystem, IOService)
OSDefineMetaClassAndStructors(IOHIDUserClient, IOUserClient)

void IOHIDSystem::initShmem() {
	char *p = (char *)shm->getBytesNoCopy(); bzero(p, shm->getLength());
	EvOffsets *eop = (EvOffsets *)p; eop->evGlobalsOffset = sizeof(EvOffsets);
	EvGlobals *evg = (EvGlobals *)(p + sizeof(EvOffsets));
	evg->version = kIOHIDCurrentShmemVersion; evg->structSize = sizeof(EvGlobals);
	evg->waitCursorEnabled = TRUE; evg->globalWaitCursorEnabled = TRUE; evg->eNum = 0;
	for (int i = 0; i < LLEQSIZE; i++) evg->lleq[i].next = i + 1;
	evg->lleq[LLEQSIZE - 1].next = 0; evg->LLELast = 0; evg->LLEHead = 1; evg->LLETail = 1;
}
bool IOHIDSystem::start(IOService *p) {
	if (!IOService::start(p)) return false;
	shm = IOBufferMemoryDescriptor::withOptions(kIODirectionInOut | kIOMemoryKernelUserShared, 0x8000, 0x4000);
	if (!shm) return false;
	initShmem();
	OSDictionary *d = OSDictionary::withCapacity(16);
	uint64_t click = 500000000ULL, frame = 33333333ULL, dim = 1800000000000ULL, rep = 83333333ULL, irep = 416666666ULL, zero8 = 0; SInt16 space[2] = { 5, 5 }; uint32_t z = 0;
#define DATA(k, v) do { OSData *x = OSData::withBytes(&v, sizeof(v)); d->setObject(k, x); x->release(); } while (0)
#define NUM(k, v, b) do { OSNumber *x = OSNumber::withNumber((unsigned long long)(v), b); d->setObject(k, x); x->release(); } while (0)
	DATA("HIDClickTime", click); DATA("HIDClickSpace", space);
	NUM("HIDWaitCursorFrameInterval", frame, 64); NUM("HIDAutoDimThreshold", dim, 64); NUM("HIDAutoDimState", 1, 32); NUM("HIDAutoDimTime", 0, 64);
	NUM("HIDIdleTime", 0, 64); NUM("HIDBrightness", 64, 32); NUM("HIDAutoDimBrightness", 16, 32); NUM("HIDKeyRepeat", rep, 64); NUM("HIDInitialKeyRepeat", irep, 64);
	NUM("HIDStickyKeysDisabled", 0, 32); NUM("HIDStickyKeysOn", 0, 32); NUM("HIDStickyKeysShiftToggles", 0, 32); NUM("HIDMouseKeysOptionToggles", 0, 32);
	NUM("HIDSlowKeysDelay", 0, 32); NUM("HIDF12EjectDelay", 250, 32); NUM("HIDMouseKeysOn", 0, 32); NUM("HIDFKeyMode", 0, 32); NUM("HIDPointerAcceleration", 0xb000, 32);
	NUM("HIDMouseAcceleration", 0xb000, 32); NUM("HIDScrollAcceleration", 0x5000, 32);
	setProperty("HIDParameters", d); d->release();
	setProperty("HIDServiceSupport", kOSBooleanTrue); setProperty("HIDServiceGlobalModifiersUsage", 1ULL, 32);
	return true;
}
IOReturn IOHIDSystem::newUserClient(task_t t, void *sec, UInt32 type, IOUserClient **h) {
	PILOG("IOHIDSystem open type %u", type);
	return piNewClient<IOHIDSystem, IOHIDUserClient>(this, t, sec, type, h);
}
IOReturn IOHIDUserClient::externalMethod(uint32_t sel, IOExternalMethodArguments *a, IOExternalMethodDispatch *, OSObject *, void *) {
	pilogcall("IOHIDSystem", sel, a);
	for (uint32_t i = 0; i < a->scalarOutputCount; i++) a->scalarOutput[i] = 0;
	if (a->structureOutput && a->structureOutputSize) bzero(a->structureOutput, a->structureOutputSize);
	if (ctype == 0 && sel == 0) owner->initShmem();
	if (ctype == 0 && sel == 10 && a->scalarOutputCount) a->scalarOutput[0] = 1;
	return kIOReturnSuccess;
}
void pi_hid_init() { piPublish<IOHIDSystem>("IOHIDSystem"); }
