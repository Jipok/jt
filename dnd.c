/* See LICENSE for license details. Xdnd v3-v5 target, local file URIs only. */
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>
#include <wchar.h>
#include <X11/Xlib.h>
#include <X11/Xatom.h>
#include "st.h"
#include "dnd.h"

enum { Aware, Enter, Position, DndStatus, Leave, Drop, Finished, Selection,
       TypeList, Copy, Uri, NumAtoms };
static Atom a[NumAtoms];
static Display *d;
static Window win, source;
static int version, offered, accepted, pending;
static Time stamp;

void
dndinit(Display *display, Window target)
{
	char *names[] = {"XdndAware", "XdndEnter", "XdndPosition", "XdndStatus",
	    "XdndLeave", "XdndDrop", "XdndFinished", "XdndSelection",
	    "XdndTypeList", "XdndActionCopy", "text/uri-list"};
	unsigned long v = 5;
	d = display;
	win = target;
	XInternAtoms(d, names, NumAtoms, False, a);
	XChangeProperty(d, win, a[Aware], XA_ATOM, 32, PropModeReplace, (uchar *)&v, 1);
}

static int
hex(int c)
{
	if (BETWEEN(c, '0', '9')) return c-'0';
	if (BETWEEN(c|32, 'a', 'f')) return (c|32)-'a'+10;
	return -1;
}

/* Decode before quoting. Reject the entire list on any unrepresentable path. */
static char *
paths(char *data, size_t len)
{
	if (memchr(data, 0, len)) return NULL;
	char *out = xmalloc(4*len+1), *w = out, *next;
	for (char *p = data; *p; p = next) {
		next = p + strcspn(p, "\n");
		if (*next) {
			if (next > p && next[-1] == '\r') next[-1] = 0;
			*next++ = 0;
		}
		if (!*p || *p == '#') continue;
		if (strncasecmp(p, "file:/", 6)) goto fail;
		p += 5;
		if (p[1] == '/') {
			p += 2;
			if (*p != '/') {
				char *slash = strchr(p, '/'), host[256] = {0};
				if (!slash) goto fail;
				*slash = 0;
				if (strcasecmp(p, "localhost") &&
				    (gethostname(host, sizeof host-1) || strcasecmp(p, host))) goto fail;
				*slash = '/';
				p = slash;
			}
		}
		char *path = p, *q = p;
		while (*p) {
			int c = (uchar)*p++;
			if (c == '?' || c == '#') goto fail;
			if (c == '%') {
				int hi = hex((uchar)*p);
				if (hi < 0 || hex((uchar)p[1]) < 0) goto fail;
				c = hi*16 + hex((uchar)p[1]);
				p += 2;
			}
			if (c < 32 || c == 127) goto fail;
			*q++ = c;
		}
		*q = 0;
		if (w != out) *w++ = ' ';
		*w++ = '\'';
		mbstate_t state = {0};
		while (path < q) {
			wchar_t wc;
			size_t n = mbrtowc(&wc, path, q-path, &state);
			if (!n || n > (size_t)(q-path) || BETWEEN(wc, 0x80, 0x9f)) goto fail;
			if (*path == '\'') { memcpy(w, "'\\''", 4); w += 4; }
			else { memcpy(w, path, n); w += n; }
			path += n;
		}
		*w++ = '\'';
	}
	if (w != out) { *w = 0; return out; }
fail:
	free(out);
	return NULL;
}

/* The foreign source may disappear between the message and our reply. */
static XErrorHandler previous;
static unsigned long request;
static int
sourceerror(Display *display, XErrorEvent *e)
{
	if (e->serial == request && e->error_code == BadWindow) return 0;
	return previous(display, e);
}

static void
reply(Atom type, int success)
{
	XEvent event = {.xclient = {.type=ClientMessage, .window=source, .message_type=type, .format=32}};
	event.xclient.data.l[0] = win;
	if (type == a[DndStatus] || version >= 5) {
		event.xclient.data.l[1] = success;
		event.xclient.data.l[type == a[DndStatus] ? 4 : 2] = success ? a[Copy] : None;
	}
	previous = XSetErrorHandler(sourceerror);
	request = NextRequest(d);
	XSendEvent(d, source, False, NoEventMask, &event);
	XSync(d, False);
	XSetErrorHandler(previous);
}

static int
hasuri(const long *words)
{
	if (!(words[1] & 1))
		return (Atom)words[2]==a[Uri] || (Atom)words[3]==a[Uri] || (Atom)words[4]==a[Uri];
	Atom type;
	int fmt, found = 0;
	ulong n, left;
	uchar *data = NULL;
	previous = XSetErrorHandler(sourceerror);
	request = NextRequest(d);
	if (XGetWindowProperty(d, source, a[TypeList], 0, 256, False, XA_ATOM,
	                       &type, &fmt, &n, &left, &data)==Success && fmt==32 && !left)
		for (ulong i=0; i<n; ++i) found |= ((Atom *)data)[i]==a[Uri];
	XSetErrorHandler(previous);
	XFree(data);
	return found;
}

int
dndmessage(const XClientMessageEvent *e)
{
	Atom t = e->message_type;
	if (t!=a[Enter] && t!=a[Position] && t!=a[Leave] && t!=a[Drop]) return 0;
	if (e->window != win || e->format != 32 || !e->data.l[0]) return 1;
	if (t == a[Enter]) {
		source = e->data.l[0];
		version = (unsigned)e->data.l[1] >> 24;
		offered = version >= 3 && version <= 5 && hasuri(e->data.l);
		accepted = pending = 0;
	} else if ((Window)e->data.l[0] == source) {
		if (t == a[Leave]) source = None;
		else if (t == a[Position]) reply(a[DndStatus], accepted = offered);
		else if (accepted && !pending && XGetSelectionOwner(d,a[Selection]) == source) {
			pending = 1;
			stamp = e->data.l[2];
			XConvertSelection(d,a[Selection],a[Uri],a[Selection],win,stamp);
		} else {
			reply(a[Finished], 0);
			source = None;
		}
	}
	return 1;
}

int
dndselection(const XSelectionEvent *e, void (*paste)(const char *))
{
	if (e->selection != a[Selection]) return 0;
	if (!source || !pending || e->requestor!=win || e->target!=a[Uri] || e->time!=stamp) return 1;
	char *text = NULL;
	uchar *data = NULL;
	Atom type;
	int fmt;
	ulong n, left;
	/* One bounded property; never stream partial paths into the terminal. */
	if (e->property==a[Selection] && XGetSelectionOwner(d,a[Selection])==source) {
		if (XGetWindowProperty(d,win,a[Selection],0,64*1024/4,False,a[Uri],
		                       &type,&fmt,&n,&left,&data)==Success && type==a[Uri] && fmt==8 && !left)
			text = paths((char *)data, n);
		XDeleteProperty(d, win, a[Selection]);
	}
	XFree(data);
	if (text) paste(text);
	reply(a[Finished], text != NULL);
	free(text);
	source = None;
	pending = 0;
	return 1;
}
