/*
 * xwait: wait for an X window whose name contains TEXT, then print its name and where it is on the screen.
 *
 *   xwait TEXT [SECONDS]        (DISPLAY selects the server; default 60 s)
 *
 * Prints "xwait: window "NAME" at X Y WxH after Ns" and exits 0, or "xwait: no window "TEXT" after Ns" and exits
 * 1. Searches the whole window tree (a window manager reparents clients into its frames), mapped windows only;
 * the position is the window's own (its content, without the frame) in root coordinates. Messages go to a freshly
 * opened /dev/console as well as stdout, for the boot test (docs/x11-gnustep-plan.md, phase 3).
 */
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void
say(const char *fmt, ...)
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
	if (fd >= 0) {
		write(fd, buf, n);
		close(fd);
	} else {
		fwrite(buf, 1, n, stdout);
		fflush(stdout);
	}
}

/* a mapped window under W whose WM_NAME contains TEXT; its name in *NAME (XFree it) */
static Window
find(Display *dpy, Window w, const char *text, char **name)
{
	Window root, parent, *kids = NULL, hit = None;
	XWindowAttributes wa;
	unsigned int n, i;
	char *s = NULL;

	if (!XGetWindowAttributes(dpy, w, &wa) || wa.map_state != IsViewable)
		return None;
	if (XFetchName(dpy, w, &s) && s != NULL) {
		if (strstr(s, text) != NULL) {
			*name = s;
			return w;
		}
		XFree(s);
	}
	if (!XQueryTree(dpy, w, &root, &parent, &kids, &n))
		return None;
	for (i = 0; i < n && hit == None; i++)
		hit = find(dpy, kids[i], text, name);
	if (kids != NULL)
		XFree(kids);
	return hit;
}

static int
ignore(Display *dpy, XErrorEvent *e)
{
	(void)dpy;
	(void)e;
	return 0;	/* windows may go away while the tree is walked */
}

int
main(int argc, char **argv)
{
	Display *dpy;
	int seconds = argc > 2 ? atoi(argv[2]) : 60, ticks;

	if (argc < 2) {
		fprintf(stderr, "usage: xwait TEXT [SECONDS]\n");
		return 2;
	}
	if ((dpy = XOpenDisplay(NULL)) == NULL) {
		say("xwait: cannot open display %s", getenv("DISPLAY") ? getenv("DISPLAY") : "(unset)");
		return 1;
	}
	XSetErrorHandler(ignore);
	for (ticks = 0; ticks <= seconds * 4; ticks++) {
		char *name = NULL;
		Window w = find(dpy, DefaultRootWindow(dpy), argv[1], &name), child;
		XWindowAttributes wa;
		int x, y;

		if (w != None && XGetWindowAttributes(dpy, w, &wa) &&
		    XTranslateCoordinates(dpy, w, DefaultRootWindow(dpy), 0, 0, &x, &y, &child)) {
			say("xwait: window \"%s\" at %d %d %dx%d after %ds", name, x, y, wa.width, wa.height, ticks / 4);
			XFree(name);
			XCloseDisplay(dpy);
			return 0;
		}
		if (name != NULL)
			XFree(name);
		usleep(250000);
	}
	say("xwait: no window \"%s\" after %ds", argv[1], seconds);
	XCloseDisplay(dpy);
	return 1;
}
