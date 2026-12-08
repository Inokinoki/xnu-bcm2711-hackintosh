/*
 * xpitest: an X client for the Xpi server (docs/x11-gnustep-plan.md, phase 1).
 *
 *   DISPLAY=:0 xpitest
 *
 * Paints the root window solid teal (0x008080) and maps an override-redirect window, solid orange (0xff8000),
 * at (100, 100), 300x200, then stays connected and prints the pointer position whenever it changes, so the boot
 * test can check the screen (tools/check-xpi.py) and the pointer path (serial mouse -> BCM2837Pointer -> Xpi ->
 * X protocol). Pixel values are written as they are: the screen is depth 24 TrueColor, 0x00RRGGBB.
 */
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <unistd.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>

/* A line on a freshly opened /dev/console: once /etc/rc ends, the console login revokes the tty that stdout came
 * from and writes to it are lost (the boot test injects its pointer motion after that). */
static void
console(const char *fmt, ...)
{
	char line[128];
	va_list ap;
	va_start(ap, fmt);
	int n = vsnprintf(line, sizeof line, fmt, ap);
	va_end(ap);
	if (n <= 0)
		return;
	if (n >= (int)sizeof line)
		n = sizeof line - 1;
	int fd = open("/dev/console", O_WRONLY | O_NOCTTY);
	if (fd >= 0) {
		write(fd, line, n);
		close(fd);
	} else {
		fputs(line, stdout);
		fflush(stdout);
	}
}

int
main(void)
{
	/* out of /etc/rc's process group, or its exit (SIGHUP) ends the test window */
	setsid();
	Display *d = XOpenDisplay(NULL);
	if (!d) {
		printf("xpitest: cannot open display\n");
		return 1;
	}
	int s = DefaultScreen(d);
	Window root = RootWindow(d, s);
	printf("xpitest: display %s, screen %dx%d depth %d, vendor %s %d\n", DisplayString(d),
	    DisplayWidth(d, s), DisplayHeight(d, s), DefaultDepth(d, s), ServerVendor(d), VendorRelease(d));

	XSetWindowBackground(d, root, 0x008080);
	XClearWindow(d, root);

	XSetWindowAttributes a = { .background_pixel = 0xff8000, .override_redirect = True };
	Window w = XCreateWindow(d, root, 100, 100, 300, 200, 0, CopyFromParent, InputOutput, CopyFromParent,
	    CWBackPixel | CWOverrideRedirect, &a);
	XStoreName(d, w, "xpitest");
	XMapRaised(d, w);
	XSync(d, False);
	printf("xpitest: XPITEST-PASS root and window drawn\n");
	fflush(stdout);

	int lx = -1, ly = -1;
	for (unsigned t = 1;; t++) {
		Window r, c;
		int x, y, wx, wy;
		unsigned m;
		if (!XQueryPointer(d, root, &r, &c, &x, &y, &wx, &wy, &m))
			x = y = -1;
		if (x != lx || y != ly) {
			console("xpitest: pointer at %d %d\n", x, y);
			lx = x;
			ly = y;
		}
		if (t % 300 == 0)       /* every minute: still connected and where the pointer is */
			console("xpitest: alive, pointer at %d %d\n", x, y);
		usleep(200000);
	}
}
