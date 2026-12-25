#include "pi.h"
#include "surf.h"
#include <libkern/c++/OSSerialize.h>
#include <libkern/c++/OSUnserialize.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOKitKeysPrivate.h>
class IOSurfaceRoot : public IOService { OSDeclareDefaultStructors(IOSurfaceRoot)
public:
	bool start(IOService *p) APPLE_KEXT_OVERRIDE { return IOService::start(p); }
	IOReturn newUserClient(task_t t, void *sec, UInt32 type, IOUserClient **h) APPLE_KEXT_OVERRIDE;
};
OSDefineMetaClassAndStructors(IOSurface, OSObject)
OSDefineMetaClassAndStructors(IOSurfaceRoot, IOService)

IOLock *surfLock; static IOSurface *surfList; static uint32_t surfNext = 1;
static IOBufferMemoryDescriptor *alloc(vm_size_t n) {
	return IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task, kIODirectionInOut | kIOMemoryPageable | kIOMemoryKernelUserShared, n, PAGE_SIZE);
}
static uint32_t num(OSDictionary *d, const char *k, uint32_t def) { OSNumber *n = OSDynamicCast(OSNumber, d->getObject(k)); return n ? n->unsigned32BitValue() : def; }
static uint64_t num64(OSDictionary *d, const char *k) { OSNumber *n = OSDynamicCast(OSNumber, d->getObject(k)); return n ? n->unsigned64BitValue() : 0; }
static void comps(PiPlane *p, uint32_t fmt) {
	/* component order for the packed RGB formats software drawing uses; names: 1 alpha 2 red 3 green 4 blue */
	static const uint8_t bgra[4] = { 4, 3, 2, 1 }, argb[4] = { 1, 2, 3, 4 }, rgba[4] = { 2, 3, 4, 1 };
	const uint8_t *n = fmt == 'BGRA' ? bgra : fmt == 'ARGB' || fmt == 32 ? argb : fmt == 'RGBA' ? rgba : fmt == 'RGhA' ? rgba : 0;
	if (!n) return;
	int d = fmt == 'RGhA' ? 16 : 8; p->ncomp = 4;
	for (int i = 0; i < 4; i++) { p->depth[i] = d; p->bitoff[i] = i * d; p->name[i] = n[i]; p->type[i] = d == 16 ? 3 : 1; p->range[i] = 1; }
}
IOSurface *IOSurface::create(OSDictionary *d, task_t task) {
	IOSurface *s = new IOSurface; if (!s || !s->init()) return 0;
	PiInfo *r = &s->info; bzero(r, sizeof(*r));
	uint32_t w = num(d, "IOSurfaceWidth", 0), h = num(d, "IOSurfaceHeight", 0), fmt = num(d, "IOSurfacePixelFormat", 0);
	uint32_t bpe = num(d, "IOSurfaceBytesPerElement", fmt == 'BGRA' || fmt == 'ARGB' || fmt == 32 ? 4 : fmt == 'RGhA' ? 8 : 1);
	uint32_t ew = num(d, "IOSurfaceElementWidth", 1), eh = num(d, "IOSurfaceElementHeight", 1), off = num(d, "IOSurfaceOffset", 0);
	if (!ew) ew = 1; if (!eh) eh = 1;
	uint32_t bpr = num(d, "IOSurfaceBytesPerRow", (uint32_t)(((uint64_t)(w + ew - 1) / ew * bpe + 63) & ~63ULL));
	uint64_t need = (uint64_t)bpr * ((h + eh - 1) / eh) + off, size = num64(d, "IOSurfaceAllocSize"), end = 0;
	r->width = w; r->height = h; r->bpr = bpr; r->offset = off; r->fmt = fmt; r->bpe = bpe; r->ew = ew; r->eh = eh;
	r->cache = num(d, "IOSurfaceCacheMode", 0); r->subsampling = num(d, "IOSurfaceSubsampling", 0); r->prot = num64(d, "IOSurfaceProtectionOptions");
	OSBoolean *pu = OSDynamicCast(OSBoolean, d->getObject("IOSurfaceProhibitUseCount")); r->nouse = pu && pu->isTrue();
	OSArray *pi = OSDynamicCast(OSArray, d->getObject("IOSurfacePlaneInfo"));
	for (uint32_t i = 0; pi && i < pi->getCount() && i < 4; i++) {
		OSDictionary *q = OSDynamicCast(OSDictionary, pi->getObject(i)); if (!q) break;
		PiPlane *p = &r->plane[i]; r->planes = i + 1;
		p->width = num(q, "IOSurfacePlaneWidth", w); p->height = num(q, "IOSurfacePlaneHeight", h); p->bpe = num(q, "IOSurfacePlaneBytesPerElement", bpe);
		p->ew = num(q, "IOSurfacePlaneElementWidth", 1); p->eh = num(q, "IOSurfacePlaneElementHeight", 1);
		p->bpr = num(q, "IOSurfacePlaneBytesPerRow", (p->width * p->bpe + 63) & ~63); p->offset = num(q, "IOSurfacePlaneOffset", (uint32_t)((end + 63) & ~63ULL));
		p->size = num(q, "IOSurfacePlaneSize", p->bpr * p->height); end = (uint64_t)p->offset + p->size;
	}
	if (r->planes) need = end; else { r->plane[0].width = w; r->plane[0].height = h; r->plane[0].bpr = bpr; r->plane[0].offset = off; comps(&r->plane[0], fmt); }
	s->uaddr = num64(d, "IOSurfaceAddress"); if (size < need) size = need;
	if (!size || size > (512ULL << 20)) { PILOG("IOSurface: bad size %llu (%ux%u)", size, w, h); s->release(); return 0; }
	if (s->uaddr) {
		s->mem = IOMemoryDescriptor::withAddressRange(s->uaddr, size, kIODirectionInOut, task);
		if (s->mem && s->mem->prepare() != kIOReturnSuccess) { s->mem->release(); s->mem = 0; }
		s->owner = task;
	} else { size = round_page(size); s->mem = alloc(size); }
	s->shmem = alloc(PAGE_SIZE);
	if (!s->mem || !s->shmem) { PILOG("IOSurface: no memory for %llu", size); s->release(); return 0; }
	r->size = (uint32_t)size; s->sh = (PiShared *)s->shmem->getBytesNoCopy(); bzero(s->sh, PAGE_SIZE);
	s->values = OSDictionary::withCapacity(4); s->values->setCapacityIncrement(8);
	OSObject *cp = d; s->values->setObject("CreationProperties", cp);
	IOLockLock(surfLock);
	r->id = surfNext++; s->sh->rid = r->id; s->sh->gen = 1; s->sh->vsize = 4096; r->trace = r->id;
	s->next = surfList; surfList = s;
	IOLockUnlock(surfLock);
	return s;
}
IOSurface *IOSurface::find(uint32_t id) {
	IOLockLock(surfLock);
	IOSurface *s = surfList; while (s && s->info.id != id) s = s->next;
	if (s && s->getRetainCount() < 1) s = 0;
	if (s) s->retain();
	IOLockUnlock(surfLock); return s;
}
void IOSurface::free() {
	if (surfLock) { IOLockLock(surfLock); for (IOSurface **p = &surfList; *p; p = &(*p)->next) if (*p == this) { *p = next; break; } IOLockUnlock(surfLock); }
	if (mem) { if (uaddr) mem->complete(); mem->release(); }
	if (shmem) shmem->release(); if (values) values->release();
	OSObject::free();
}
struct Hold { Hold *next; IOSurface *s; IOMemoryMap *m, *sm; uint32_t count, use[2]; };
class IOSurfaceRootUserClient : public IOUserClient { OSDeclareDefaultStructors(IOSurfaceRootUserClient)
public:
	IOService *owner; task_t task; IOLock *lk; Hold *holds; IOExternalTrap traps[6];
	bool initWithTask(task_t t, void *s, UInt32 ty) APPLE_KEXT_OVERRIDE { task = t; lk = IOLockAlloc(); return IOUserClient::initWithTask(t, s, ty); }
	bool start(IOService *p) APPLE_KEXT_OVERRIDE;
	void free() APPLE_KEXT_OVERRIDE { while (holds) drop(holds); if (lk) IOLockFree(lk); IOUserClient::free(); }
	IOReturn clientClose(void) APPLE_KEXT_OVERRIDE { terminate(); return kIOReturnSuccess; }
	IOService *getService(void) APPLE_KEXT_OVERRIDE { return owner; }
	IOExternalTrap *getTargetAndTrapForIndex(IOService **t, UInt32 i) APPLE_KEXT_OVERRIDE { if (i >= 6) return 0; *t = this; return &traps[i]; }
	IOReturn externalMethod(uint32_t sel, IOExternalMethodArguments *a, IOExternalMethodDispatch *, OSObject *, void *) APPLE_KEXT_OVERRIDE;
	Hold *held(uint32_t id) { for (Hold *h = holds; h; h = h->next) if (h->s->info.id == id) return h; return 0; }
	void drop(Hold *h);
	IOReturn give(IOSurface *s, IOExternalMethodArguments *a, bool port);
	IOSurface *mine(uint32_t id) { IOLockLock(lk); Hold *h = held(id); IOSurface *s = h ? h->s : 0; if (s) s->retain(); IOLockUnlock(lk); return s; }
	IOReturn tUse(void *id, void *cat, void *, void *, void *, void *); IOReturn tUnuse(void *id, void *cat, void *, void *, void *, void *);
	IOReturn tLock(void *id, void *opt, void *seed, void *, void *, void *); IOReturn tUnlock(void *id, void *opt, void *seed, void *, void *, void *);
	IOReturn tInval(void *id, void *, void *, void *, void *, void *) { return kIOReturnSuccess; }
	IOReturn tRelease(void *id, void *, void *, void *, void *, void *);
};
OSDefineMetaClassAndStructors(IOSurfaceRootUserClient, IOUserClient)
#define U32(p) ((uint32_t)(uintptr_t)(p))
bool IOSurfaceRootUserClient::start(IOService *p) {
	owner = p;
	IOTrap f[6] = { (IOTrap)&IOSurfaceRootUserClient::tUse, (IOTrap)&IOSurfaceRootUserClient::tUnuse, (IOTrap)&IOSurfaceRootUserClient::tLock,
	    (IOTrap)&IOSurfaceRootUserClient::tUnlock, (IOTrap)&IOSurfaceRootUserClient::tInval, (IOTrap)&IOSurfaceRootUserClient::tRelease };
	for (int i = 0; i < 6; i++) { traps[i].object = this; traps[i].func = f[i]; }
	return IOUserClient::start(p);
}
void IOSurfaceRootUserClient::drop(Hold *h) {
	for (Hold **p = &holds; *p; p = &(*p)->next) if (*p == h) { *p = h->next; break; }
	for (int c = 0; c < 2; c++) if (h->use[c]) OSAddAtomic(-(SInt32)h->use[c], (SInt32 *)&h->s->sh->use[c]);
	if (h->m) h->m->release(); if (h->sm) h->sm->release(); h->s->release(); IOFree(h, sizeof(*h));
}
IOReturn IOSurfaceRootUserClient::tUse(void *id, void *cat, void *, void *, void *, void *) {
	IOReturn r = kIOReturnBadArgument; uint32_t c = U32(cat) & 1; IOLockLock(lk); Hold *h = held(U32(id));
	if (h) { h->use[c]++; OSAddAtomic(1, (SInt32 *)&h->s->sh->use[c]); r = 0; } IOLockUnlock(lk); return r;
}
IOReturn IOSurfaceRootUserClient::tUnuse(void *id, void *cat, void *, void *, void *, void *) {
	IOReturn r = kIOReturnBadArgument; uint32_t c = U32(cat) & 1; IOLockLock(lk); Hold *h = held(U32(id));
	if (h && h->use[c]) { h->use[c]--; OSAddAtomic(-1, (SInt32 *)&h->s->sh->use[c]); r = 0; } IOLockUnlock(lk); return r;
}
IOReturn IOSurfaceRootUserClient::tLock(void *id, void *opt, void *seed, void *, void *, void *) {
	IOSurface *s = mine(U32(id)); if (!s) return kIOReturnBadArgument;
	uint32_t v = s->sh->seed; copyout(&v, (user_addr_t)seed, 4); s->release(); return kIOReturnSuccess;
}
IOReturn IOSurfaceRootUserClient::tUnlock(void *id, void *opt, void *seed, void *, void *, void *) {
	IOSurface *s = mine(U32(id)); if (!s) return kIOReturnBadArgument;
	if (!(U32(opt) & 1)) OSIncrementAtomic((SInt32 *)&s->sh->seed); /* 1 = read only */
	uint32_t v = s->sh->seed; copyout(&v, (user_addr_t)seed, 4); s->release(); return kIOReturnSuccess;
}
IOReturn IOSurfaceRootUserClient::tRelease(void *id, void *, void *, void *, void *, void *) {
	IOReturn r = kIOReturnBadArgument; IOLockLock(lk); Hold *h = held(U32(id)); if (h) { r = 0; if (!--h->count) drop(h); } IOLockUnlock(lk); return r;
}
/* hand a surface to this task: map it and fill the record; port: a surface it already has comes back with address -1 */
IOReturn IOSurfaceRootUserClient::give(IOSurface *s, IOExternalMethodArguments *a, bool port) {
	PiInfo *o = (PiInfo *)a->structureOutput; if (!o || a->structureOutputSize < sizeof(PiInfo)) return kIOReturnBadArgument;
	IOLockLock(lk); Hold *h = held(s->info.id); bool had = h != 0;
	if (!h) {
		h = (Hold *)IOMalloc(sizeof(*h)); bzero(h, sizeof(*h)); s->retain(); h->s = s;
		if (!(s->uaddr && s->owner == task)) h->m = s->mem->createMappingInTask(task, 0, kIOMapAnywhere);
		h->sm = s->shmem->createMappingInTask(task, 0, kIOMapAnywhere | kIOMapReadOnly);
		h->next = holds; holds = h;
		if (!h->sm || (!h->m && !(s->uaddr && s->owner == task))) { drop(h); IOLockUnlock(lk); PILOG("IOSurface: mapping %u failed", s->info.id); return kIOReturnNoMemory; }
	}
	if (!(had && port)) h->count++;
	*o = s->info; o->base = h->m ? h->m->getVirtualAddress() : s->uaddr; o->shared = h->sm->getVirtualAddress(); o->stamps = o->shared + 0x800; o->seed = s->sh->seed;
	if (had && port) o->base = ~0ULL;
	IOLockUnlock(lk); a->structureOutputSize = sizeof(PiInfo); return kIOReturnSuccess;
}
IOReturn IOSurfaceRootUserClient::externalMethod(uint32_t sel, IOExternalMethodArguments *a, IOExternalMethodDispatch *, OSObject *, void *) {
	const uint8_t *in = (const uint8_t *)a->structureInput; uint32_t n = a->structureInputSize; IOMemoryMap *im = 0; IOReturn r = kIOReturnUnsupported; IOSurface *s;
	uint8_t *tmp = 0;
	if (a->structureInputDescriptor) {
		n = (uint32_t)a->structureInputDescriptor->getLength(); if (n > (4u << 20)) return kIOReturnBadArgument;
		tmp = (uint8_t *)IOMalloc(n); if (!tmp) return kIOReturnNoMemory;
		if (a->structureInputDescriptor->prepare() == 0) { a->structureInputDescriptor->readBytes(0, tmp, n); a->structureInputDescriptor->complete(); }
		in = tmp;
	}
#define ID(x) (s = mine((uint32_t)(x)))
	switch (sel) {
	case 0: { /* create(parent) properties -> record */
		OSObject *o = OSUnserializeXML((const char *)in, n); OSDictionary *d = OSDynamicCast(OSDictionary, o);
		if (!d) { PILOG("IOSurface create: bad properties"); r = kIOReturnBadArgument; }
		else if ((s = IOSurface::create(d, task))) {
			s->info.parent = (uint32_t)a->scalarInput[0]; r = give(s, a, false);
			PILOG("IOSurface %u: %ux%u %c%c%c%c bpr %u size %u", s->info.id, s->info.width, s->info.height, (char)(s->info.fmt >> 24 ?: '.'), (char)(s->info.fmt >> 16 ?: '.'), (char)(s->info.fmt >> 8 ?: '.'), (char)(s->info.fmt ?: '.'), s->info.bpr, s->info.size);
			s->release();
		} else r = kIOReturnNoMemory;
		if (o) o->release(); break; }
	case 4: if ((s = IOSurface::find((uint32_t)a->scalarInput[0]))) { r = give(s, a, false); s->release(); } else r = kIOReturnNotFound; break;
	case 0x22: { OSObject *o = 0; r = IOUserClient::copyObjectForPortNameInTask(task, (mach_port_name_t)a->scalarInput[0], &o);
		if (r == 0) { if ((s = OSDynamicCast(IOSurface, o))) r = give(s, a, true); else r = kIOReturnBadArgument; } if (o) o->release();
		if (r) PILOG("IOSurface lookup of port %llx: %x", a->scalarInput[0], r); break; }
	case 0x23: if (ID(a->scalarInput[0])) { mach_port_name_t p = 0; r = IOUserClient::copyPortNameForObjectInTask(task, s, &p); a->scalarOutput[0] = p; s->release(); if (r) PILOG("IOSurface port: %x", r); } else r = kIOReturnBadArgument; break;
	case 5: if (ID(a->scalarInput[0])) { s->sh->ycbcr = (uint32_t)a->scalarInput[1]; s->release(); r = 0; } break;
	case 9: { /* {id,0,serialized [value,key] or [dict]} -> new generation */
		if (n < 9 || !ID(*(uint32_t *)in)) { r = kIOReturnBadArgument; break; }
		OSObject *o = OSUnserializeXML((const char *)in + 8, n - 8); OSArray *v = OSDynamicCast(OSArray, o); r = kIOReturnBadArgument;
		if (v && v->getCount()) {
			IOLockLock(surfLock); OSObject *x = v->getObject(0); OSString *k = OSDynamicCast(OSString, v->getObject(1)); OSDictionary *d;
			if (k) { s->values->setObject(k, x); r = 0; } else if ((d = OSDynamicCast(OSDictionary, x))) { s->values->merge(d); r = 0; }
			if (r == 0) r = s->bump(); IOLockUnlock(surfLock);
			if (a->structureOutput && a->structureOutputSize >= 4) { *(uint32_t *)a->structureOutput = s->sh->gen; a->structureOutputSize = 4; }
		}
		if (o) o->release(); s->release(); break; }
	case 0xb: { /* {id,0,key bytes} */
		if (n < 8 || !ID(*(uint32_t *)in)) { r = kIOReturnBadArgument; break; }
		char k[128]; uint32_t l = min(n - 8, 127u); memcpy(k, in + 8, l); k[l] = 0; IOLockLock(surfLock);
		if (k[0]) s->values->removeObject(k); else s->values->flushCollection(); r = s->bump(); IOLockUnlock(surfLock);
		if (a->structureOutput && a->structureOutputSize >= 4) { *(uint32_t *)a->structureOutput = s->sh->gen; a->structureOutputSize = 4; }
		s->release(); break; }
	case 0xa: { /* {id,0,key} -> {0,generation,serialized values} */
		if (n < 8 || !ID(*(uint32_t *)in)) { r = kIOReturnBadArgument; break; }
		OSSerialize *z = OSSerialize::binaryWithCapacity(4096); IOLockLock(surfLock); bool ok = z && s->values->serialize(z); uint32_t hd[2] = { 0, s->sh->gen }; IOLockUnlock(surfLock);
		uint32_t len = ok ? z->getLength() : 0; r = kIOReturnError;
		if (ok) {
			if (a->structureOutputDescriptor) {
				IOMemoryDescriptor *m = a->structureOutputDescriptor;
				if (m->getLength() < len + 8) r = kIOReturnNoSpace;
				else if ((r = m->prepare()) == 0) { m->writeBytes(0, hd, 8); m->writeBytes(8, z->text(), len); m->complete(); a->structureOutputDescriptorSize = len + 8; }
			} else if (a->structureOutputSize < len + 8) r = kIOReturnNoSpace;
			else { memcpy(a->structureOutput, hd, 8); memcpy((char *)a->structureOutput + 8, z->text(), len); a->structureOutputSize = len + 8; r = 0; }
		}
		if (z) z->release(); s->release(); break; }
	case 0x1b: if (n == 0x88 && ID(*(uint32_t *)(in + 128))) { /* fixed attachments: {bytes[0x70], size, mask, id} */
		memcpy(s->sh->bulk, in, min(*(uint32_t *)(in + 112), 0x70u)); s->sh->mask |= *(uint32_t *)(in + 120); s->release(); r = 0; } else r = kIOReturnBadArgument; break;
	case 0xd: { static const struct { uint32_t off, bpr, maxbpr, maxw, maxh; uint16_t f, ver; } lim = { 63, 63, 65536 * 4, 16384, 16384, 0, 1 };
		if (a->structureOutput && a->structureOutputSize >= 24) { memcpy(a->structureOutput, &lim, 24); a->structureOutputSize = 24; r = 0; } break; }
	case 0x14: if (a->scalarOutputCount) a->scalarOutput[0] = 0; r = 0; break; /* never purged */
	case 0x18: case 0x15: case 0x2f: case 0x11: case 0x12: case 0x13: case 0x2b: case 0x21: case 0x2e: case 0x16: r = 0; break; /* bookkeeping that has no effect here */
	case 0x19: a->scalarOutput[0] = 0; r = 0; break;
	case 0x2d: if (ID(a->scalarInput[0])) { ((uint64_t *)((char *)s->sh + 0x800))[4] = a->scalarInput[1]; s->release(); r = 0; } break;
	case 0x2c: if (a->structureOutput) a->structureOutputSize = 0; r = kIOReturnUnsupported; break;
	default: pilogcall("IOSurface UNHANDLED", sel, a); break;
	}
	if (tmp) IOFree(tmp, n);
	if (r && sel != 0x2c && sel != 0xa) PILOG("IOSurface sel %x -> %x", sel, r);
	return r;
}
IOReturn IOSurfaceRoot::newUserClient(task_t t, void *sec, UInt32 type, IOUserClient **h) {
	PILOG("IOSurfaceRoot open"); return piNewClient<IOSurfaceRoot, IOSurfaceRootUserClient>(this, t, sec, type, h);
}
void pi_surf_init() { surfLock = IOLockAlloc(); piPublish<IOSurfaceRoot>("IOSurfaceRoot"); }
