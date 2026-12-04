/* See LICENSE for license details. */
#include <stdlib.h>
#include <X11/Xatom.h>
#include <X11/extensions/Xrandr.h>
#include "monitor.h"

/* Query topology only on RandR changes, not per ConfigureNotify or per frame. */
static Display *dpy;
static Atom dpiatom;
static Window root;
static int eventbase, stale, count;
static Output *outputs;
static RRCrtc current;

static double
rate(const XRRModeInfo *m)
{
	double hz;
	if (!m->hTotal || !m->vTotal)
		return 0;
	hz = (double)m->dotClock / m->hTotal / m->vTotal;
	if (m->modeFlags & RR_Interlace) hz *= 2;
	if (m->modeFlags & RR_DoubleScan) hz /= 2;
	return hz;
}

static int
outputdpi(RROutput output)
{
	Atom type;
	int format, dpi = 0;
	unsigned long count, rest;
	unsigned char *data = NULL;
	if (XRRGetOutputProperty(dpy, output, dpiatom, 0, 1, False, False, XA_INTEGER,
	                         &type, &format, &count, &rest, &data) == Success &&
	    type == XA_INTEGER && format == 32 && count == 1 && !rest) {
		long n = *(long *)data;
		if (n > 0 && n <= 960) dpi = n;
	}
	XFree(data);
	return dpi;
}

static void
refresh(void)
{
	XRRScreenResources *r = XRRGetScreenResourcesCurrent(dpy, root);
	XRRCrtcInfo *c;
	int i, j;

	free(outputs);
	outputs = NULL;
	count = stale = 0;
	if (!r)
		return;
	outputs = calloc(r->ncrtc, sizeof(*outputs));
	for (i = 0; outputs && i < r->ncrtc; ++i) {
		if (!(c = XRRGetCrtcInfo(dpy, r, r->crtcs[i])))
			continue;
		if (c->mode && c->noutput) {
			Output *o = &outputs[count++];
			o->id = r->crtcs[i];
			o->dpi = outputdpi(c->outputs[0]);
			o->x = c->x; o->y = c->y; o->w = c->width; o->h = c->height;
			for (j = 0; j < r->nmode; ++j)
				if (r->modes[j].id == c->mode) {
					o->hz = rate(&r->modes[j]);
					break;
				}
		}
		XRRFreeCrtcInfo(c);
	}
	XRRFreeScreenResources(r);
}

int
monitorinit(Display *display, Window screenroot)
{
	int error, major, minor;
	if (!XRRQueryExtension(display, &eventbase, &error) ||
	    !XRRQueryVersion(display, &major, &minor) ||
	    major < 1 || (major == 1 && minor < 3))
		return 0;
	dpy = display;
	root = screenroot;
	dpiatom = XInternAtom(dpy, "DPI", False);
	XRRSelectInput(dpy, root, RRScreenChangeNotifyMask | RRCrtcChangeNotifyMask |
	               RROutputChangeNotifyMask | RROutputPropertyNotifyMask);
	return stale = 1;
}

int
monitorevent(XEvent *ev)
{
	if (!dpy || (ev->type != eventbase + RRScreenChangeNotify &&
	             ev->type != eventbase + RRNotify))
		return 0;
	if (ev->type == eventbase + RRNotify &&
	    ((XRRNotifyEvent *)ev)->subtype == RRNotify_OutputProperty &&
	    ((XRROutputPropertyNotifyEvent *)ev)->property != dpiatom)
		return 0;
	if (ev->type == eventbase + RRScreenChangeNotify)
		XRRUpdateConfiguration(ev);
	return stale = 1;
}

static const Output *
choose(int x, int y, int w, int h)
{
	const Output *best = NULL, *old = NULL;
	long long maxarea = 0;
	for (int i = 0; i < count; ++i) {
		Output *o = &outputs[i];
		int left = x > o->x ? x : o->x, top = y > o->y ? y : o->y;
		int right = x+w < o->x+o->w ? x+w : o->x+o->w;
		int bottom = y+h < o->y+o->h ? y+h : o->y+o->h;
		if (right <= left || bottom <= top)
			continue;
		long long area = (long long)(right-left) * (bottom-top);
		if (current == o->id) old = o;
		if (area > maxarea || (area == maxarea && current == o->id)) {
			maxarea = area;
			best = o;
		}
	}
	return old && maxarea*5 < (long long)w*h*3 ? old : best;
}

const Output *
monitorat(Window win, int w, int h)
{
	Window child;
	int x, y;
	const Output *out = NULL;
	if (stale) refresh();
	if (count == 1)
		out = outputs;
	else if (count && XTranslateCoordinates(dpy, win, root, 0, 0, &x, &y, &child))
		out = choose(x, y, w, h);
	current = out ? out->id : None;
	return out;
}
