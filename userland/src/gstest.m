/*
 * gstest: a GNUstep AppKit client for the boot test (phase 3 of docs/x11-gnustep-plan.md).
 *
 * Opens a titled window "GSTEST" whose 400x300 content view is filled with rgb(32, 160, 96), with a label and a
 * button on it, at (100, 30) in AppKit's bottom-left coordinates (clear of the screen centre and of the pointer's
 * end point, which tools/check-xpi.py also looks at), then reports on the console and creates /tmp/gstest.shown
 * (/etc/rc waits for it). The CI checks the console line and finds the green rectangle on the screendump
 * (tools/check-xpi.py --gstest).
 *
 * Messages go to a freshly opened /dev/console: after /etc/rc ends, the console tty it handed down is revoked.
 */
#import <AppKit/AppKit.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static void
console(const char *fmt, ...)
{
	char buf[512];
	va_list ap;
	int fd, n;

	va_start(ap, fmt);
	n = vsnprintf(buf, sizeof(buf) - 1, fmt, ap);
	va_end(ap);
	if (n < 0)
		return;
	if (n > (int)sizeof(buf) - 2)
		n = sizeof(buf) - 2;
	buf[n++] = '\n';
	fd = open("/dev/console", O_WRONLY | O_NOCTTY);
	if (fd < 0) {
		fwrite(buf, 1, n, stdout);
		fflush(stdout);
		return;
	}
	write(fd, buf, n);
	close(fd);
}

/* where ADDR is: image+offset (for nm on the root's files) and the nearest exported symbol */
static void
where(const char *what, uintptr_t addr)
{
	Dl_info di;

	if (dladdr((void *)addr, &di) && di.dli_fname != NULL)
		console("gstest:   %s %p %s+0x%lx (%s+0x%lx)", what, (void *)addr, di.dli_fname,
		    (unsigned long)(addr - (uintptr_t)di.dli_fbase), di.dli_sname ? di.dli_sname : "?",
		    di.dli_saddr ? (unsigned long)(addr - (uintptr_t)di.dli_saddr) : 0UL);
	else
		console("gstest:   %s %p", what, (void *)addr);
}

static void
crashed(int sig, siginfo_t *si, void *ctx)
{
	ucontext_t *uc = ctx;
	uintptr_t *fp = (uintptr_t *)uc->uc_mcontext->__ss.__fp;
	int i;

	console("gstest: CRASH signal %d at address %p", sig, si->si_addr);
	for (i = 0; i < 29; i += 4)
		console("gstest:   x%d-x%d %016lx %016lx %016lx %016lx", i, i + 3,
		    (unsigned long)uc->uc_mcontext->__ss.__x[i], (unsigned long)uc->uc_mcontext->__ss.__x[i + 1],
		    (unsigned long)uc->uc_mcontext->__ss.__x[i + 2],
		    i + 3 < 29 ? (unsigned long)uc->uc_mcontext->__ss.__x[i + 3] : 0UL);
	where("pc", (uintptr_t)uc->uc_mcontext->__ss.__pc);
	where("lr", (uintptr_t)uc->uc_mcontext->__ss.__lr);
	for (i = 0; i < 24 && fp != NULL && ((uintptr_t)fp & 7) == 0; i++) {
		where("ret", fp[1]);
		fp = (uintptr_t *)fp[0];
	}
	_exit(128 + sig);
}

/* a report on the console for a crash: rc's console is all the boot test sees */
static void
crash_handler(void)
{
	static char altstack[64 * 1024];
	stack_t ss = { .ss_sp = altstack, .ss_size = sizeof(altstack) };
	struct sigaction sa = { .sa_sigaction = crashed, .sa_flags = SA_SIGINFO | SA_ONSTACK };

	sigaltstack(&ss, NULL);
	sigaction(SIGSEGV, &sa, NULL);
	sigaction(SIGBUS, &sa, NULL);
	sigaction(SIGILL, &sa, NULL);
	sigaction(SIGABRT, &sa, NULL);
	sigaction(SIGFPE, &sa, NULL);
	sigaction(SIGTRAP, &sa, NULL);
}

@interface GSTestView : NSView
@end

@implementation GSTestView
- (void)drawRect:(NSRect)rect
{
	/* c / 255 lands exactly on c in cairo's 8-bit pixels */
	[[NSColor colorWithDeviceRed:32 / 255.0 green:160 / 255.0 blue:96 / 255.0 alpha:1.0] set];
	NSRectFill([self bounds]);
}
@end

@interface GSTest : NSObject
{
	NSWindow *window;
	unsigned beats;
}
@end

@implementation GSTest
- (void)applicationDidFinishLaunching:(NSNotification *)note
{
	NSTextField *label;
	NSButton *button;
	GSTestView *view;

	console("gstest: launched");
	window = [[NSWindow alloc] initWithContentRect:NSMakeRect(100, 30, 400, 300)
					     styleMask:NSTitledWindowMask | NSClosableWindowMask
					       backing:NSBackingStoreBuffered
						 defer:NO];
	[window setTitle:@"GSTEST"];
	view = [[GSTestView alloc] initWithFrame:NSMakeRect(0, 0, 400, 300)];
	[window setContentView:view];

	label = [[NSTextField alloc] initWithFrame:NSMakeRect(20, 250, 360, 24)];
	[label setStringValue:@"Hello from GNUstep on xnu"];
	[label setEditable:NO];
	[label setSelectable:NO];
	[label setBezeled:NO];
	[label setDrawsBackground:NO];
	[label setTextColor:[NSColor whiteColor]];
	[view addSubview:label];

	button = [[NSButton alloc] initWithFrame:NSMakeRect(20, 20, 100, 28)];
	[button setTitle:@"Quit"];
	[button setTarget:NSApp];
	[button setAction:@selector(terminate:)];
	[view addSubview:button];

	[window makeKeyAndOrderFront:nil];
	console("gstest: window ordered front");
	[self performSelector:@selector(report) withObject:nil afterDelay:3.0];
}

- (void)report
{
	NSRect f = [window frame];
	NSRect c = [[window contentView] frame];
	int fd;

	console("gstest: GSTEST-PASS window \"%s\" frame %.0f %.0f %.0f %.0f content %.0fx%.0f visible %d",
	    [[window title] UTF8String], f.origin.x, f.origin.y, f.size.width, f.size.height, c.size.width,
	    c.size.height, (int)[window isVisible]);
	fd = open("/tmp/gstest.shown", O_WRONLY | O_CREAT | O_TRUNC, 0644);
	if (fd >= 0)
		close(fd);
	[NSTimer scheduledTimerWithTimeInterval:60.0 target:self selector:@selector(beat:) userInfo:nil repeats:YES];
}

- (void)beat:(NSTimer *)t
{
	console("gstest: alive %u", ++beats);
}
@end

int
main(int argc, const char **argv)
{
	NSAutoreleasePool *pool;
	GSTest *delegate;

	crash_handler();
	console("gstest: start");
	pool = [NSAutoreleasePool new];
	console("gstest: autorelease pool");
	{
		/* the backend bundle, loaded here first so that a failure says why (NSApplication only asserts) */
		NSString *path = @"/usr/GNUstep/System/Library/Bundles/libgnustep-back-031.bundle";
		NSString *exe = [[NSBundle bundleWithPath:path] executablePath];
		void *h;

		console("gstest: backend executable %s", exe ? [exe UTF8String] : "(none)");
		h = exe ? dlopen([exe UTF8String], RTLD_LAZY | RTLD_GLOBAL) : NULL;
		console("gstest: backend dlopen %s", h ? "ok" : dlerror());
	}
	[NSApplication sharedApplication];
	console("gstest: application object up (backend loaded)");
	delegate = [GSTest new];
	[NSApp setDelegate:delegate];
	[NSApp run];
	[pool release];
	return 0;
}
