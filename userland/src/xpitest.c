/*
 * xpitest: an X client for the Xpi server (docs/x11-gnustep-plan.md, phases 1 and 2).
 *
 *   DISPLAY=:0 xpitest
 *
 * Waits for a window manager (_NET_SUPPORTING_WM_CHECK on the root, set by Window Maker) and maps an
 * override-redirect window, solid orange (0xff8000), at (100, 100), 300x200. The root is the window manager's
 * (Window Maker's workspace background). Then it stays connected and prints the pointer position whenever it
 * changes, and creates /tmp/xpitest.moved once the pointer has left where it first was, so that /etc/rc can wait
 * for the injected motion while its console output still reaches the serial log. The boot test checks the screen
 * with tools/check-xpi.py. Pixel values are written as they are: the screen is depth 24 TrueColor, 0x00RRGGBB.
 */
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <unistd.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/Xatom.h>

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

	/* the window manager: Window Maker sets _NET_SUPPORTING_WM_CHECK once it manages the screen */
	Atom check = XInternAtom(d, "_NET_SUPPORTING_WM_CHECK", False);
	int waited;
	for (waited = 0; waited < 300; waited++) {
		Atom type;
		int format;
		unsigned long n, left;
		unsigned char *data = NULL;
		int found = XGetWindowProperty(d, root, check, 0, 1, False, XA_WINDOW, &type, &format, &n, &left,
		    &data) == Success && type == XA_WINDOW && n == 1;
		if (data)
			XFree(data);
		if (found)
			break;
		sleep(1);
	}
	if (waited < 300)
		printf("xpitest: window manager after %ds\n", waited);
	else
		printf("xpitest: no window manager after %ds\n", waited);
	fflush(stdout);

	XSetWindowAttributes a = { .background_pixel = 0xff8000, .override_redirect = True };
	Window w = XCreateWindow(d, root, 100, 100, 300, 200, 0, CopyFromParent, InputOutput, CopyFromParent,
	    CWBackPixel | CWOverrideRedirect, &a);
	XStoreName(d, w, "xpitest");
	XMapRaised(d, w);
	XSync(d, False);
	printf("xpitest: XPITEST-PASS root and window drawn\n");
	fflush(stdout);

	int lx = -1, ly = -1, fx = -1, fy = -1, moved = 0;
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
			if (fx < 0) {
				fx = x;
				fy = y;
			} else if (!moved && (x != fx || y != fy)) {
				int fd = open("/tmp/xpitest.moved", O_WRONLY | O_CREAT | O_TRUNC, 0644);
				if (fd >= 0)
					close(fd);
				moved = 1;
			}
		}
		if (t % 300 == 0)       /* every minute: still connected and where the pointer is */
			console("xpitest: alive, pointer at %d %d\n", x, y);
		usleep(200000);
	}
}
