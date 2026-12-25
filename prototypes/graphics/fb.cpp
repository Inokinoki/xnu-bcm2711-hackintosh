#include "pi.h"
#include "surf.h"
#include <pexpert/pexpert.h>
#include <kern/thread_call.h>
#include <kern/clock.h>
extern "C" { extern int bcm2837_fb_console_mirror; }
extern IOLock *surfLock;
class IOMobileFramebuffer : public IOService { OSDeclareDefaultStructors(IOMobileFramebuffer)
public:
	uint32_t w, h, bpr, swapid; uint8_t *px; IOSurface *shown; IOLock *lk; IOMemoryMap *map; uint32_t swaps; uint8_t last[0x468];
	bool start(IOService *p) APPLE_KEXT_OVERRIDE;
	IOReturn newUserClient(task_t t, void *sec, UInt32 type, IOUserClient **h) APPLE_KEXT_OVERRIDE;
	OSObject *copyProperty(const OSSymbol *k) const APPLE_KEXT_OVERRIDE { return IOService::copyProperty(k); }
	OSObject *copyProperty(const OSString *k) const APPLE_KEXT_OVERRIDE { return IOService::copyProperty(k); }
	OSObject *copyProperty(const char *k) const APPLE_KEXT_OVERRIDE;
	IOReturn setProperties(OSObject *o) APPLE_KEXT_OVERRIDE { return kIOReturnSuccess; }
	IOReturn swap(const uint8_t *s, uint32_t n);
};
#define NTYPES 8
class IOMobileFramebufferUserClient : public IOUserClient { OSDeclareDefaultStructors(IOMobileFramebufferUserClient)
public:
	IOMobileFramebuffer *owner; UInt32 ctype; mach_port_t port[NTYPES]; OSAsyncReference64 ref[NTYPES]; bool on[NTYPES]; thread_call_t vs; bool dead;
	bool initWithTask(task_t t, void *s, UInt32 ty) APPLE_KEXT_OVERRIDE { ctype = ty; return IOUserClient::initWithTask(t, s, ty); }
	bool start(IOService *p) APPLE_KEXT_OVERRIDE { owner = OSDynamicCast(IOMobileFramebuffer, p); vs = thread_call_allocate(&vsync, this); return owner && IOUserClient::start(p); }
	IOReturn clientClose(void) APPLE_KEXT_OVERRIDE { dead = true; if (vs) thread_call_cancel_wait(vs); terminate(); return kIOReturnSuccess; }
	void free() APPLE_KEXT_OVERRIDE { if (vs) { dead = true; thread_call_cancel_wait(vs); thread_call_free(vs); } for (int i = 0; i < NTYPES; i++) if (port[i]) releaseNotificationPort(port[i]); IOUserClient::free(); }
	IOService *getService(void) APPLE_KEXT_OVERRIDE { return owner; }
	IOReturn registerNotificationPort(mach_port_t p, UInt32 ty, UInt32 rc) APPLE_KEXT_OVERRIDE {
		PILOG("IOMFB port type %u", ty); if (ty >= NTYPES) { releaseNotificationPort(p); return kIOReturnBadArgument; }
		if (port[ty]) releaseNotificationPort(port[ty]); port[ty] = p; return kIOReturnSuccess; }
	IOReturn externalMethod(uint32_t sel, IOExternalMethodArguments *a, IOExternalMethodDispatch *, OSObject *, void *) APPLE_KEXT_OVERRIDE;
	static void vsync(void *self, void *);
	void arm() { uint64_t d; clock_interval_to_deadline(33, 1000 * 1000, &d); thread_call_enter_delayed(vs, d); }
};
OSDefineMetaClassAndStructors(IOMobileFramebuffer, IOService)
OSDefineMetaClassAndStructors(IOMobileFramebufferUserClient, IOUserClient)
bool IOMobileFramebuffer::start(IOService *p) {
	PE_Video v; if (PE_current_console(&v) || !(v.v_baseAddr & ~3UL)) return false;
	if (!IOService::start(p)) return false;
	w = (uint32_t)v.v_width; h = (uint32_t)v.v_height; bpr = (uint32_t)v.v_rowBytes; lk = IOLockAlloc();
	IOMemoryDescriptor *m = IOMemoryDescriptor::withPhysicalAddress((IOPhysicalAddress)(v.v_baseAddr & ~3UL), (IOByteCount)h * bpr, kIODirectionInOut);
	map = m ? m->map(kIOMapWriteCombineCache) : 0; if (!map) return false;
	px = (uint8_t *)map->getVirtualAddress();
	IOLog("PIGFX IOMFB %ux%u bpr %u depth %lu\n", w, h, bpr, v.v_depth); return true;
}
OSObject *IOMobileFramebuffer::copyProperty(const char *k) const {
	const OSSymbol *y = OSSymbol::withCString(k); OSObject *o = IOService::copyProperty(y); y->release();
	char pn[24]; proc_selfname(pn, sizeof(pn)); IOLog("PIGFX %s IOMFB prop%s %s\n", pn, o ? "" : "?", k); return o;
}
IOReturn IOMobileFramebuffer::swap(const uint8_t *s, uint32_t n) {
	const uint32_t *u = (const uint32_t *)s; uint32_t id = 0; int nl = 0;
	for (int i = 0; i < 4; i++) if (u[21 + i]) { if (!id) id = u[21 + i]; nl++; }
	if (swaps < 6 || (swaps & 63) == 0 || nl > 1) {
		PILOG("IOMFB swap %u: surfaces %u %u %u %u enabled %x done %x", u[20], u[21], u[22], u[23], u[24], u[65], u[66]);
		if (swaps < 3) for (uint32_t i = 0; i < n / 4; i += 8) { uint32_t any = 0; for (int j = 0; j < 8; j++) any |= u[i + j]; if (any) IOLog("PIGFX  %03x: %08x %08x %08x %08x %08x %08x %08x %08x\n", i * 4, u[i], u[i+1], u[i+2], u[i+3], u[i+4], u[i+5], u[i+6], u[i+7]); }
	}
	swaps++;
	IOSurface *f = id ? IOSurface::find(id) : 0; if (!f) return kIOReturnSuccess;
	bcm2837_fb_console_mirror = 0;
	IOLockLock(lk);
	IOBufferMemoryDescriptor *b = OSDynamicCast(IOBufferMemoryDescriptor, f->mem);
	if (b && f->info.bpe == 4) {
		const uint8_t *q = (const uint8_t *)b->getBytesNoCopy() + f->info.offset; uint32_t rows = min(h, f->info.height), cols = min(w, f->info.width) * 4;
		for (uint32_t y = 0; y < rows; y++) memcpy(px + (size_t)y * bpr, q + (size_t)y * f->info.bpr, cols);
	} else PILOG("IOMFB: cannot show surface %u (bpe %u)", id, f->info.bpe);
	OSIncrementAtomic((SInt32 *)&f->sh->use[0]);
	IOSurface *old = shown; shown = f;
	/* Partial redraws assume that the next buffer holds the previous frame; bring the retired one up to date. */
	if (old && old != f && b && f->info.bpe == 4 && old->info.bpe == 4 && old->info.bpr == f->info.bpr && old->info.height == f->info.height && old->info.width == f->info.width) {
		IOBufferMemoryDescriptor *ob = OSDynamicCast(IOBufferMemoryDescriptor, old->mem);
		const uint64_t len = (uint64_t)f->info.bpr * f->info.height;
		if (ob && f->info.offset + len <= b->getLength() && old->info.offset + len <= ob->getLength())
			memcpy((uint8_t *)ob->getBytesNoCopy() + old->info.offset, (const uint8_t *)b->getBytesNoCopy() + f->info.offset, len);
	}
	IOLockUnlock(lk);
	if (old) { OSDecrementAtomic((SInt32 *)&old->sh->use[0]); old->release(); }
	return kIOReturnSuccess;
}
void IOMobileFramebufferUserClient::vsync(void *self, void *) {
	IOMobileFramebufferUserClient *c = (IOMobileFramebufferUserClient *)self; if (c->dead || !c->on[5]) return;
	uint64_t now = mach_absolute_time(), per; clock_interval_to_absolutetime_interval(33, 1000 * 1000, &per);
	uint64_t next = now + per; io_user_reference_t a[6] = { now & 0xffffffff, now >> 32, next & 0xffffffff, next >> 32, per & 0xffffffff, per >> 32 };
	sendAsyncResult64(c->ref[5], kIOReturnSuccess, a, 6);
	c->arm();
}
IOReturn IOMobileFramebufferUserClient::externalMethod(uint32_t sel, IOExternalMethodArguments *a, IOExternalMethodDispatch *, OSObject *, void *) {
	const uint8_t *in = (const uint8_t *)a->structureInput; uint64_t *o = a->scalarOutput; uint32_t no = a->scalarOutputCount;
	const uint64_t *s = a->scalarInput;
	switch (sel) {
	case 4: if (!no) return kIOReturnBadArgument; o[0] = OSIncrementAtomic((SInt32 *)&owner->swapid) + 1; return 0;
	case 5: if (!in || a->structureInputSize != 0x468) { PILOG("IOMFB swap size %u", a->structureInputSize); return kIOReturnBadArgument; } return owner->swap(in, a->structureInputSize);
	case 6: return 0;
	case 7: pilogcall("IOMFB", sel, a); if (no) o[0] = 0; return 0;
	case 8: if (no < 2) return kIOReturnBadArgument; o[0] = owner->w; o[1] = owner->h; return 0;
	case 0x1c: if (no) o[0] = 96; return 0;
	case 0x1d: if (a->structureOutputSize >= 8) { uint32_t f[2] = { 0x43878000, 0x434b0000 }; memcpy(a->structureOutput, f, 8); a->structureOutputSize = 8; } return 0; /* 271 x 203 mm */
	case 0x12: if (no) o[0] = 1; return 0;
	case 0x39: case 0x52: case 0x31: if (no) o[0] = 0; return 0;
	case 0x4d: if (no) o[0] = mach_absolute_time(); return 0;
	case 0x48: { uint32_t t = (uint32_t)s[2]; PILOG("IOMFB notify type %u: %llx %llx %llx", t, s[0], s[1], s[3]); if (t >= NTYPES) return kIOReturnBadArgument;
		bool en = s[0] != 0; bool was = on[t];
		if (en && port[t]) { setAsyncReference64(ref[t], port[t], s[0], s[1]); on[t] = true; if (t == 5 && !was) arm(); } else on[t] = false;
		return 0; }
	case 0xc: pilogcall("IOMFB power", sel, a); return 0;
	case 0x34: case 0x51: case 0x14: case 0x45: case 0x37: case 0x33: case 0x32: case 0xe: case 0xf: case 0x16: case 0x17: case 0x35: case 0x54: case 0x21: case 0x13: case 0x44: case 0x4e:
		pilogcall("IOMFB ok", sel, a); for (uint32_t i = 0; i < no; i++) o[i] = 0; return 0;
	}
	pilogcall("IOMFB unsupported", sel, a);
	return kIOReturnUnsupported;
}
IOReturn IOMobileFramebuffer::newUserClient(task_t t, void *sec, UInt32 type, IOUserClient **h) {
	PILOG("IOMFB open type %u", type); if (type == 3) return kIOReturnUnsupported;
	return piNewClient<IOMobileFramebuffer, IOMobileFramebufferUserClient>(this, t, sec, type, h);
}
#include <IOKit/IODeviceTreeSupport.h>
/* what tools/pi_adt.py will provide: IOMobileFramebuffer.framework counts displays in the device tree */
static void dtnode() {
	IORegistryEntry *io = IORegistryEntry::fromPath("/arm-io", gIODTPlane), *e = new IORegistryEntry;
	if (!io || !e || !e->init((OSDictionary *)0)) { IOLog("PIGFX no arm-io\n"); return; }
	static const char ty[] = "display-subsystem", na[] = "disp0"; e->setName("disp0");
	OSData *d = OSData::withBytes(ty, sizeof(ty)); e->setProperty("device_type", d); d->release(); d = OSData::withBytes(na, sizeof(na)); e->setProperty("name", d); d->release();
	IOLog("PIGFX disp0 node: %d\n", e->attachToParent(io, gIODTPlane));
}
void pi_fb_init() { dtnode(); piPublish<IOMobileFramebuffer>("IOMobileFramebuffer"); }
