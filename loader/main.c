/*
 * Raspberry Pi 4 (BCM2711) loader: copy the xnu kernel that tools/mkpi_payload.py
 * packed at PAYLOAD_PA into RAM, build boot_args and a minimal ADT behind it, and
 * jump to the kernel's entry point with the MMU and caches off, x0 = boot_args.
 */
#include <stdint.h>
#include "payload.h"
#include "font.h"

#define MMIO_BASE	0xfe000000UL
#define AUX_ENABLES	(MMIO_BASE + 0x215004)
#define AUX_MU_IO	(MMIO_BASE + 0x215040)
#define AUX_MU_IER	(MMIO_BASE + 0x215044)
#define AUX_MU_IIR	(MMIO_BASE + 0x215048)
#define AUX_MU_LCR	(MMIO_BASE + 0x21504c)
#define AUX_MU_MCR	(MMIO_BASE + 0x215050)
#define AUX_MU_LSR	(MMIO_BASE + 0x215054)
#define AUX_MU_CNTL	(MMIO_BASE + 0x215060)
#define AUX_MU_BAUD	(MMIO_BASE + 0x215068)
#define GPFSEL1		(MMIO_BASE + 0x200004)
/* BCM2711 replaced GPPUD/GPPUDCLK by per-pin pull controls: 2 bits each, 0 = none */
#define GPIO_PUP_PDN0	(MMIO_BASE + 0x2000e4)	/* GPIO0..15; GPIO14 = [29:28], GPIO15 = [31:30] */

/* BCM2711 "rng200" (iproc), as Linux's iproc-rng200.c drives it. QEMU raspi4b has no RNG. */
#define RNG_BASE	(MMIO_BASE + 0x104000)
#define RNG_CTRL	(RNG_BASE + 0x00)
#define RNG_SOFT_RESET	(RNG_BASE + 0x04)
#define RBG_SOFT_RESET	(RNG_BASE + 0x08)
#define RNG_FIFO_DATA	(RNG_BASE + 0x20)
#define RNG_FIFO_COUNT	(RNG_BASE + 0x24)

/*
 * GIC-400 (BCM2711). The architected timer is a PPI routed through it, not through
 * the BCM2836 local controller of the Pi 3: without this the kernel never gets a tick.
 * xnu's timer handler is the FIQ one (sleh_fiq); the IRQ handler pointer is NULL here.
 * The kernel has no GIC driver yet, so enable the boot CPU's interface and the
 * timer PPIs here; the kernel never acknowledges them, the level source is masked
 * by the timer code as on the Pi 3.
 */
#define GICD_BASE	0xff841000UL
#define GICC_BASE	0xff842000UL
#define GICD_CTLR	(GICD_BASE + 0x000)
#define GICD_IGROUPR0	(GICD_BASE + 0x080)
#define GICD_ISENABLER0	(GICD_BASE + 0x100)
#define GICD_IPRIORITYR(n)	(GICD_BASE + 0x400 + (n))
#define GICC_CTLR	(GICC_BASE + 0x000)
#define GICC_PMR	(GICC_BASE + 0x004)

#define mmio_w(a, v)	(*(volatile uint32_t *)(a) = (uint32_t)(v))
#define mmio_r(a)	(*(volatile uint32_t *)(a))

/* Kernel placement: virt_base is 32 MB below the Mach-O header (16K L2 block). */
#define KERNEL_VIRT_BASE	0xfffffff006000000ULL
#define KERNEL_PHYS_BASE	0x10000000ULL

static void uart_init(void)
{
	mmio_w(AUX_ENABLES, 1);
	mmio_w(AUX_MU_CNTL, 0);
	mmio_w(AUX_MU_LCR, 3);
	mmio_w(AUX_MU_MCR, 0);
	mmio_w(AUX_MU_IER, 0);
	mmio_w(AUX_MU_IIR, 0xc6);
	mmio_w(AUX_MU_BAUD, 270);		/* 115200 at a 250 MHz core clock (core_freq=250), as the kernel driver assumes */
	uint32_t r = mmio_r(GPFSEL1);
	r &= ~((7u << 12) | (7u << 15));
	r |= (2u << 12) | (2u << 15);		/* GPIO14/15 = ALT5 */
	mmio_w(GPFSEL1, r);
	mmio_w(GPIO_PUP_PDN0, mmio_r(GPIO_PUP_PDN0) & ~(0xfu << 28));
	mmio_w(AUX_MU_CNTL, 3);
}

/* the framebuffer, once there is one: the log also goes there, for a Pi without a serial adapter */
static volatile uint32_t *screen;
static uint32_t screen_pitch, screen_x, screen_y;	/* bytes; characters of 16x16 pixels */
#define FB_WIDTH	1024
#define FB_HEIGHT	768

static void screen_putc(char c)
{
	if (!screen || c == '\r')
		return;
	if (c == '\n' || screen_x == FB_WIDTH / 16) {
		screen_x = 0;
		screen_y = (screen_y + 1) % (FB_HEIGHT / 16);
		if (c == '\n')
			return;
	}
	const uint8_t *glyph = font[c < 32 || c > 126 ? 0 : c - 32];
	for (uint32_t y = 0; y < 16; y++) {
		volatile uint32_t *row = screen + ((screen_y * 16 + y) * screen_pitch) / 4 + screen_x * 16;
		for (uint32_t x = 0; x < 16; x++)
			row[x] = glyph[y / 2] >> (x / 2) & 1 ? 0x00ffffff : 0x00203060;
	}
	screen_x++;
}

static void uart_putc(char c)
{
	screen_putc(c);
	/* bounded: without the UART's clock it never gets ready */
	for (int i = 0; !(mmio_r(AUX_MU_LSR) & 0x20) && i < 1000000; i++) ;
	mmio_w(AUX_MU_IO, (uint8_t)c);
}

static void uart_puts(const char *s)
{
	while (*s) {
		if (*s == '\n')
			uart_putc('\r');
		uart_putc(*s++);
	}
}

static void uart_hex(uint64_t v)
{
	uart_puts("0x");
	for (int i = 60; i >= 0; i -= 4) {
		int d = (v >> i) & 0xf;
		uart_putc(d < 10 ? '0' + d : 'a' + d - 10);
	}
}

static void uart_line(const char *label, uint64_t v)
{
	uart_puts("[loader] ");
	uart_puts(label);
	uart_puts(" ");
	uart_hex(v);
	uart_puts("\n");
}

/* Memory is Device-nGnRnE until the kernel turns its MMU on: word accesses only. */
static void copy64(uintptr_t dst, uintptr_t src, uint64_t n)
{
	volatile uint64_t *d = (volatile uint64_t *)dst;
	volatile const uint64_t *s = (volatile const uint64_t *)src;
	for (uint64_t i = 0; i < (n + 7) / 8; i++)
		d[i] = s[i];
}

static void zero64(uintptr_t dst, uint64_t n)
{
	volatile uint64_t *d = (volatile uint64_t *)dst;
	for (uint64_t i = 0; i < (n + 7) / 8; i++)
		d[i] = 0;
}

/*
 * Fill the 64-byte /chosen/random-seed the kernel's PRNG needs. The rng200 is used
 * when built with -DUSE_RNG200 (real hardware); otherwise a counter-based mix, which is NOT
 * secure and only for bring-up.
 */
static uint64_t cntpct(void)
{
	uint64_t v;
	__asm__ volatile("mrs %0, cntpct_el0" : "=r"(v));
	return v;
}

static void fill_seed(uint8_t *dst, uint32_t n)
{
	int hw = 0;
#ifdef USE_RNG200
	/* Real Pi 4 only: QEMU raspi4b has no device at RNG_BASE and the access aborts. */
	mmio_w(RNG_SOFT_RESET, 1);
	mmio_w(RBG_SOFT_RESET, 1);
	mmio_w(RNG_SOFT_RESET, 0);
	mmio_w(RBG_SOFT_RESET, 0);
	mmio_w(RNG_CTRL, 1);
	hw = 1;
	for (uint32_t i = 0; i < n && hw; i += 4) {
		uint32_t tries = 0;
		while ((mmio_r(RNG_FIFO_COUNT) & 0xff) == 0 && tries++ < 0x100000) ;
		if ((mmio_r(RNG_FIFO_COUNT) & 0xff) == 0) {
			hw = 0;
			break;
		}
		uint32_t w = mmio_r(RNG_FIFO_DATA);
		for (int k = 0; k < 4 && i + k < n; k++)
			dst[i + k] = (w >> (8 * k)) | 1;	/* never zero: the kernel rejects all-null seeds */
	}
#endif
	if (!hw) {
		uint64_t x = cntpct() ^ 0x9e3779b97f4a7c15ULL;
		for (uint32_t i = 0; i < n; i++) {
			x ^= x << 13; x ^= x >> 7; x ^= x << 17;
			dst[i] = (uint8_t)(x | 1);
		}
		uart_puts("[loader] random-seed: counter fallback (not secure)\n");
	} else {
		uart_puts("[loader] random-seed: BCM2711 rng200\n");
	}
}

/* Find the copied ADT's "random-seed" property and fill its value. */
static void seed_adt(uintptr_t adt, uint64_t size)
{
	static const char name[] = "random-seed";
	const uint8_t *b = (const uint8_t *)adt;
	for (uint64_t i = 0; i + 32 + 4 + 64 <= size; i += 4) {
		int hit = 1;
		for (int k = 0; name[k]; k++)
			if (b[i + k] != (uint8_t)name[k]) { hit = 0; break; }
		if (hit && b[i + 11] == 0) {
			uint32_t len = *(const uint32_t *)(adt + i + 32);
			if ((len & 0x7fffffff) == 64) {
				fill_seed((uint8_t *)(adt + i + 36), 64);
				return;
			}
		}
	}
	uart_puts("[loader] no random-seed property in the ADT\n");
}

static int magic_ok(const char *m)
{
	static const char want[] = PAYLOAD_MAGIC;
	for (int i = 0; i < 8; i++)
		if (m[i] != want[i])
			return 0;
	return 1;
}

static void gic_init(void)
{
	mmio_w(GICD_CTLR, 0);
	mmio_w(GICD_IGROUPR0, 0);			/* banked interrupts: group 0 = FIQ, which is where xnu takes its timer */
	for (int i = 24; i < 32; i += 4)
		mmio_w(GICD_IPRIORITYR(i), 0x80808080u);
	mmio_w(GICD_ISENABLER0, (1u << 30) | (1u << 29) | (1u << 27) | (1u << 26));	/* phys, sec phys, virt, hyp timers */
	mmio_w(GICD_CTLR, 1);
	mmio_w(GICC_PMR, 0xff);
	mmio_w(GICC_CTLR, 1 | (1u << 3));		/* enable group 0, signal it as FIQ */
}

/*
 * Framebuffer through the firmware mailbox (property channel 8), as Linux's simplefb gets it.
 * QEMU raspi4b implements the same interface (bcm2835_property + bcm2835_fb). The returned
 * address is a GPU bus address; the ARM physical address is its low 30 bits.
 */
#define MBOX_BASE	(MMIO_BASE + 0xb880)
#define MBOX_READ	(MBOX_BASE + 0x00)
#define MBOX_STATUS0	(MBOX_BASE + 0x18)
#define MBOX_WRITE	(MBOX_BASE + 0x20)
#define MBOX_STATUS1	(MBOX_BASE + 0x38)
static volatile uint32_t mbox_msg[32] __attribute__((aligned(16)));

static int mbox_call(void)
{
	uint32_t addr = ((uint32_t)(uintptr_t)mbox_msg & ~0xfu) | 0xc0000000u | 8;
	for (int i = 0; mmio_r(MBOX_STATUS1) & 0x80000000u; i++)
		if (i > 1000000)
			return 0;
	mmio_w(MBOX_WRITE, addr);
	for (int i = 0; i < 1000000; i++) {
		if (mmio_r(MBOX_STATUS0) & 0x40000000u)
			continue;
		uint32_t r = mmio_r(MBOX_READ);
		if (r == addr)
			return mbox_msg[1] == 0x80000000u;
	}
	return 0;
}

/* Returns 1 and fills base (physical), pitch, w, h when the firmware gave a 32 bpp framebuffer. */
static int fb_init(uint64_t *base, uint32_t *pitch)
{
	static const uint32_t req[] = {
		0, 0,
		0x00048003, 8, 0, FB_WIDTH, FB_HEIGHT,	/* physical width, height */
		0x00048004, 8, 0, FB_WIDTH, FB_HEIGHT,	/* virtual width, height */
		0x00048005, 4, 0, 32,			/* depth */
		0x00048006, 4, 0, 0,			/* pixel order BGR: a pixel word is 0x00RRGGBB */
		0x00040001, 8, 0, 16, 0,		/* allocate: alignment in, base and size out */
		0x00040008, 4, 0, 0,			/* pitch */
		0,
	};
	int n = sizeof(req) / sizeof(req[0]);
	for (int i = 0; i < n; i++)
		mbox_msg[i] = req[i];
	mbox_msg[0] = n * 4;
	if (!mbox_call())
		return 0;
	uint32_t bus = mbox_msg[23], pit = mbox_msg[28];	/* alloc response and pitch value words */
	if (!bus || !pit || mbox_msg[15] != 32)
		return 0;
	*base = bus & 0x3fffffffu;
	*pitch = pit;
	return 1;
}

typedef void (*kernel_entry_t)(uint64_t boot_args_pa);

void loader_main(uint64_t dtb)
{
	(void)dtb;
	uint64_t fb = 0;
	uint32_t pitch = 0;

	uart_init();
	if (fb_init(&fb, &pitch)) {
		for (uint32_t y = 0; y < FB_HEIGHT; y++)
			for (uint32_t x = 0; x < FB_WIDTH; x++)
				((volatile uint32_t *)fb)[y * pitch / 4 + x] = 0x00203060;
		screen_pitch = pitch;
		screen = (volatile uint32_t *)fb;
	}
	uart_puts("\n[loader] PIXNU loader, BCM2711\n");
	{
		uint64_t midr, hz;

		__asm__ volatile("mrs %0, midr_el1; mrs %1, cntfrq_el0" : "=r"(midr), "=r"(hz));
		uart_line("cpu", midr);
		uart_line("timer_hz", hz);
	}

	const struct payload *p = (const struct payload *)PAYLOAD_PA;
	if (!magic_ok(p->magic)) {
		uart_puts("[loader] no payload at PAYLOAD_PA\n");
		return;
	}
	if (p->version != 1) {
		uart_puts("[loader] payload version mismatch\n");
		return;
	}
	uint64_t pa_of_va = p->phys_base - p->virt_base;	/* pa = va + this */
	uart_line("virt_base", p->virt_base);
	uart_line("phys_base", p->phys_base);
	uart_line("entry_va", p->entry_va);
	uart_line("nsegs", p->nsegs);

	if (p->phys_base != KERNEL_PHYS_BASE || p->phys_base + p->mem_size > PAYLOAD_PA || p->virt_base != KERNEL_VIRT_BASE) {
		uart_puts("[loader] payload placement does not match this loader\n");
		return;
	}

	for (uint32_t i = 0; i < p->nsegs; i++) {
		const struct payload_seg *s = &p->segs[i];
		uintptr_t dst = s->vmaddr + pa_of_va;
		copy64(dst, (uintptr_t)p + s->file_off, s->file_size);
		if (s->vmsize > s->file_size)
			zero64(dst + ((s->file_size + 7) & ~7UL), s->vmsize - ((s->file_size + 7) & ~7UL));
	}
	uart_line("segments copied, kernel_end", p->kernel_end + pa_of_va);

	/* ADT, then boot_args, right behind the kernel; everything below topOfKernelData is ours. */
	uintptr_t adt_pa = p->kernel_end + pa_of_va;
	copy64(adt_pa, (uintptr_t)p + p->adt_off, p->adt_size);
	seed_adt(adt_pa, p->adt_size);
	uintptr_t ba_pa = (adt_pa + p->adt_size + PAGE_16K - 1) & ~(PAGE_16K - 1);
	uintptr_t top = ba_pa + PAGE_16K;

	zero64(ba_pa, PAGE_16K);
	volatile struct boot_args *ba = (volatile struct boot_args *)ba_pa;
	ba->Revision = 2;
	ba->Version = 2;
	ba->virtBase = p->virt_base;
	ba->physBase = p->phys_base;
	ba->memSize = p->mem_size;
	ba->topOfKernelData = top;
	ba->Video.v_display = 0;		/* 0 = text mode: the kernel prints its console on the framebuffer */
	if (fb) {
		ba->Video.v_baseAddr = fb;
		ba->Video.v_rowBytes = pitch;
		ba->Video.v_width = FB_WIDTH;
		ba->Video.v_height = FB_HEIGHT;
		ba->Video.v_depth = 32;
		uart_line("framebuffer", fb);
		uart_line("fb_pitch", pitch);
	} else {
		uart_puts("[loader] no framebuffer from the firmware\n");
	}
	ba->machineType = 0;
	ba->deviceTreeP = adt_pa - pa_of_va;	/* xnu reads it with the MMU on: a VA */
	ba->deviceTreeLength = (uint32_t)p->adt_size;
	for (int i = 0; i < BOOT_LINE_LENGTH; i++)
		ba->CommandLine[i] = p->cmdline[i];
	ba->memSizeActual = p->mem_size;
	gic_init();

	/*
	 * Secondary cores. On the Pi the firmware's armstub holds cores 1-3 in its spin table
	 * (0xd8 + 8 * n) until it reads an address there; send them to _start, which drops them
	 * to EL1 and parks them on cpu_release (0x80040) for the kernel. On QEMU they already
	 * started at _start and these writes land in unused RAM.
	 */
	{
		extern char _start[], cpu_release[];
		for (int n = 1; n < 4; n++)
			*(volatile uint64_t *)(uintptr_t)(0xd8 + 8 * n) = (uint64_t)(uintptr_t)_start;
		__asm__ volatile("dsb sy; sev" ::: "memory");
		uart_line("cpu_release", (uint64_t)(uintptr_t)cpu_release);
	}
	uart_line("boot_args", ba_pa);
	uart_line("jump", p->entry_va + pa_of_va);

	__asm__ volatile("dsb sy; ic iallu; dsb sy; isb" ::: "memory");
	((kernel_entry_t)(p->entry_va + pa_of_va))(ba_pa);
	uart_puts("[loader] kernel returned\n");
}
