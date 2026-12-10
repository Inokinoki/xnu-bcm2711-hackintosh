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
#include <fcntl.h>
#include <stdarg.h>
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

	console("gstest: start");
	pool = [NSAutoreleasePool new];
	[NSApplication sharedApplication];
	console("gstest: application object up (backend loaded)");
	delegate = [GSTest new];
	[NSApp setDelegate:delegate];
	[NSApp run];
	[pool release];
	return 0;
}
