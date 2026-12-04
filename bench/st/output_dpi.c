/* Isolated, single-output Xvfb only: this test changes and deletes output DPI.
 * Run inside st -f 'Liberation Mono:pixelsize=16' -e ... pixel (see notes/03).
 */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <termios.h>
#include <unistd.h>
#include <X11/Xatom.h>
#include <X11/Xft/Xft.h>
#include <X11/extensions/Xrandr.h>

static Display *dpy;
static RROutput output;
static Atom dpi;

static void
setdpi(long n)
{
	if (n < 0)
		XRRDeleteOutputProperty(dpy, output, dpi);
	else
		XRRChangeOutputProperty(dpy, output, dpi, XA_INTEGER, 32, PropModeReplace,
		                        (unsigned char *)&n, 1);
	XSync(dpy, False);
}

/* Compare the cell reported through the PTY with independent Xft metrics. */
static void
expect(int px)
{
	char name[80], reply[64];
	snprintf(name, sizeof name, "Liberation Mono:pixelsize=%d", px);
	XftFont *f = XftFontOpenName(dpy, DefaultScreen(dpy), name);
	assert(f);
	int want = f->ascent + f->descent, h = 0, stable = 0;
	XftFontClose(dpy, f);
	for (int i = 0; i < 80 && stable < 5; ++i) {
		usleep(20000);
		assert(write(1, "\033[16t", 5) == 5);
		size_t n = 0;
		do {
			assert(n + 1 < sizeof reply && read(0, reply+n, 1) == 1);
		} while (reply[n++] != 't');
		reply[n] = 0;
		assert(sscanf(reply, "\033[6;%d;", &h) == 1);
		stable = h == want ? stable + 1 : 0;
	}
	fprintf(stderr, "%d px: cell height %d (expected %d)\n", px, h, want);
	assert(stable == 5);
}

int
main(int argc, char **argv)
{
	assert(argc == 2);
	alarm(20);
	dpy = XOpenDisplay(NULL);
	assert(dpy);
	XRRScreenResources *r = XRRGetScreenResourcesCurrent(dpy, DefaultRootWindow(dpy));
	assert(r && r->noutput == 1);
	output = r->outputs[0];
	XRRFreeScreenResources(r);
	dpi = XInternAtom(dpy, "DPI", False);
	struct termios t;
	assert(tcgetattr(0, &t) == 0);
	cfmakeraw(&t);
	assert(tcsetattr(0, TCSANOW, &t) == 0);
	setdpi(96); /* Make the property deletable even on a fresh stock X server. */
	assert(system("xrandr --dpi 96") == 0);
	if (!strcmp(argv[1], "pixel")) {
		setdpi(-1); expect(16);
		assert(system("xrandr --dpi 192") == 0);
		expect(32);
		setdpi(96); expect(16);
		assert(system("xrandr --dpi 96") == 0);
		setdpi(144); expect(24);
		setdpi(192); expect(32);
		assert(system("xdotool windowfocus \"$WINDOWID\" key ctrl+equal ctrl+equal") == 0);
		expect(34);
		setdpi(96); expect(17);
		assert(system("xdotool key ctrl+0") == 0);
		expect(16);
		setdpi(192); expect(32);
		setdpi(-1); expect(16);
	} else if (!strcmp(argv[1], "point")) { /* size=12, Xft.dpi: 144 */
		setdpi(-1); expect(24);
		assert(system("xrandr --dpi 192") == 0);
		expect(24);
		setdpi(192); expect(32);
		setdpi(96); expect(16);
		setdpi(-1); expect(24);
	} else { /* size=12, no Xft.dpi */
		assert(!strcmp(argv[1], "screen"));
		setdpi(-1); expect(16);
		assert(system("xrandr --dpi 192") == 0);
		expect(32);
		assert(system("xrandr --dpi 96") == 0);
		expect(16);
	}
	fputs("PASS\n", stderr);
	return 0;
}
