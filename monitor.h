/* See LICENSE for license details. */
#include <X11/Xlib.h>

typedef struct {
	XID id;
	int x, y, w, h, dpi;
	double hz;
} Output;

int monitorinit(Display *, Window);
int monitorevent(XEvent *);
const Output *monitorat(Window, int, int);
