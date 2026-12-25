#pragma once
struct PiPlane { uint32_t width, height, x8, offset, bpr, size; uint16_t bpe; uint8_t ew, eh, ncomp, addrfmt, xx[2]; uint8_t depth[4], bitoff[4], name[4], type[4], range[4]; uint8_t rest[128 - 52]; };
struct PiInfo { uint64_t base, shared, stamps; uint32_t id, size, width, height, bpr, offset, fmt, x52, planes, x60; uint16_t bpe; uint8_t ew, eh; uint32_t cache, seed; uint8_t subsampling, nouse, x78[2]; uint32_t parent, slices; uint64_t trace, prot; PiPlane plane[20]; };
static_assert(sizeof(PiPlane) == 128 && __offsetof(PiPlane, depth) == 32, "plane"); static_assert(sizeof(PiInfo) == 0xa68 && __offsetof(PiInfo, bpe) == 64 && __offsetof(PiInfo, parent) == 80 && __offsetof(PiInfo, prot) == 96, "record");
struct PiShared { uint64_t rid; uint32_t x8, seed; uint64_t x16; uint32_t use[2], gen, ycbcr, vsize, x44; uint8_t bulk[0x70]; uint32_t used[4], mask; };
static_assert(__offsetof(PiShared, use) == 24 && __offsetof(PiShared, bulk) == 48 && __offsetof(PiShared, used) == 160, "shared");
class IOSurface : public OSObject { OSDeclareDefaultStructors(IOSurface)
public:
	IOSurface *next; PiInfo info; IOMemoryDescriptor *mem; IOBufferMemoryDescriptor *shmem; PiShared *sh; OSDictionary *values; uint64_t uaddr; task_t owner;
	static IOSurface *create(OSDictionary *d, task_t task); static IOSurface *find(uint32_t id); void free() APPLE_KEXT_OVERRIDE;
	IOReturn bump() { sh->gen = (sh->gen + 2) | 1; return kIOReturnSuccess; }
};
