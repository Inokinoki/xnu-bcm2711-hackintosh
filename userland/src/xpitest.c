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
#include <stdio.h>
#include <unistd.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>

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
	for (;;) {
		Window r, c;
		int x, y, wx, wy;
		unsigned m;
		if (XQueryPointer(d, root, &r, &c, &x, &y, &wx, &wy, &m) && (x != lx || y != ly)) {
			/* a fresh /dev/console each time: once /etc/rc ends, the console login revokes the tty that
			 * stdout came from and writes to it are lost (the injected motion comes after that) */
			char line[64];
			int n = snprintf(line, sizeof line, "xpitest: pointer at %d %d\n", x, y);
			int fd = open("/dev/console", O_WRONLY | O_NOCTTY);
			if (fd >= 0) {
				write(fd, line, n);
				close(fd);
			} else {
				fputs(line, stdout);
				fflush(stdout);
			}
			lx = x;
			ly = y;
		}
		usleep(200000);
	}
}
