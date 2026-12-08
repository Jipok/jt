/* See LICENSE for license details. */
#include <errno.h>
#include <math.h>
#include <limits.h>
#include <locale.h>
#include <poll.h>
#include <signal.h>
#include <sys/select.h>
#include <time.h>
#include <unistd.h>
#include <wchar.h>
#include <libgen.h>
#include <X11/Xresource.h>
#include <X11/Xatom.h>
#include <X11/Xlib.h>
#include <X11/cursorfont.h>
#include <X11/keysym.h>
#include <X11/Xft/Xft.h>
#include <X11/XKBlib.h>

char *argv0;
#include "arg.h"
#include "st.h"
#include "win.h"
#include "monitor.h"
#include "keyboard.h"
#include "dnd.h"

/* types used in config.h */
typedef struct {
	uint mod;
	KeySym keysym;
	void (*func)(const Arg *);
	const Arg arg;
} Shortcut;

typedef struct {
	uint mod;
	uint button;
	void (*func)(const Arg *);
	const Arg arg;
	uint  release;
} MouseShortcut;

/* X modifiers */
#define XK_ANY_MOD    UINT_MAX
#define XK_NO_MOD     0
#define XK_SWITCH_MOD (1<<13|1<<14)

/* function definitions used in config.h */
static void clippaste(const Arg *);
static void numlock(const Arg *);
static void selpaste(const Arg *);
static void zoom(const Arg *);
static void zoomabs(const Arg *);
static void zoomreset(const Arg *);
static void ttysend(const Arg *);

/* config.h for applying patches and the configuration. */
#include "config.h"

/* XEMBED messages */
#define XEMBED_FOCUS_IN  4
#define XEMBED_FOCUS_OUT 5

/* macros */
#define IS_SET(flag)		((win.mode & (flag)) != 0)
#define TRUERED(x)		(((x) & 0xff0000) >> 8)
#define TRUEGREEN(x)		(((x) & 0xff00))
#define TRUEBLUE(x)		(((x) & 0xff) << 8)

typedef XftDraw *Draw;
typedef XftColor Color;
typedef XftGlyphFontSpec GlyphFontSpec;

/* Purely graphic info */
typedef struct {
	int tw, th; /* tty width and height */
	int w, h; /* window width and height */
	int bufw, bufh; /* backing size through the last pixel of this grid */
	int ox, oy; /* grid origin inside the window */
	int ch; /* char height */
	int textdy; /* top of the natural font box relative to the cell */
	int cw; /* char width  */
	int mode; /* window state/mode flags */
	int cursor; /* cursor style */
} TermWindow;

typedef struct {
	Display *dpy;
	Colormap cmap;
	Window win;
	Drawable buf;            /* text only, also the source of fast scroll blits */
	Pixmap frame;            /* published composite, only with image placements */
	Picture dstpicture;
	GlyphFontSpec *specbuf; /* font spec buffer used for rendering */
	Atom xembed, wmdeletewin, netwmname, netwmiconname, netwmpid;
	struct {
		XIM xim;
		XIC xic;
		XPoint spot;
		int col, row;
		XVaNestedList spotlist;
	} ime;
	Draw draw;
	Visual *vis;
	XSetWindowAttributes attrs;
	int scr;
	int isfixed; /* is fixed geometry? */
	int l, t; /* left and top offset */
	int gm; /* geometry mask */
} XWindow;

typedef struct {
	Atom xtarget;
	char *primary, *clipboard;
	struct timespec tclick1;
	struct timespec tclick2;
} XSelection;

/* Font structure */
#define Font Font_
typedef struct {
	int height;
	int width;
	int ascent;
	int descent;
	short lbearing;
	short rbearing;
	XftFont *match;
	FcFontSet *set;
	FcPattern *pattern;
} Font;

/* Drawing Context */
typedef struct {
	Color col[MAX(LEN(colorname), 256)], base[MAX(LEN(colorname), 256)];
	uchar override[MAX(LEN(colorname), 256)]; /* OSC owns col[i] only while set */
	Font font, bfont, ifont, ibfont;
	FcPattern *basepattern; /* unmodified request for on-demand variants */
	GC gc;
} DC;

static inline ushort sixd_to_16bit(int);
static int xmakeglyphfontspecs(XftGlyphFontSpec *, const Glyph *, int, int, int);
static void xdrawspan(Line, int, int, int, int);
static void xclear(int, int, int, int);
static int xgeommasktogravity(int);
static int ximopen(Display *);
static void ximinstantiate(Display *, XPointer, XPointer);
static void ximdestroy(XIM, XPointer, XPointer);
static int xicdestroy(XIC, XPointer, XPointer);
static int xinit(int, int);
static void cresize(int, int);
static void xresize(int, int);
static void xhints(void);
static int xloadcolor(int, const char *, Color *);
static int xloadfont(Font *, FcPattern *);
static void xloadfonts(const char *, double);
static void xunloadfont(Font *);
static void xunloadfonts(void);
static void xsetenv(void);
static void xseturgency(int);
static int evcol(XEvent *);
static int evrow(XEvent *);

static void expose(XEvent *);
static void visibility(XEvent *);
static void unmap(XEvent *);
static void cmessage(XEvent *);
static void resize(XEvent *);
static void focus(XEvent *);
static uint buttonmask(uint);
static int mouseaction(XEvent *, uint);
static void brelease(XEvent *);
static void bpress(XEvent *);
static void bmotion(XEvent *);
static void propnotify(XEvent *);
static void selnotify(XEvent *);
static void selclear_(XEvent *);
static void selrequest(XEvent *);
static void setsel(char *, Time);
static void mousesel(XEvent *, int);
static void mousereport(XEvent *);
static int match(uint, uint);

static void run(int);
static void mappingnotify(XEvent *);
static void usage(void);

static void (*handler[LASTEvent])(XEvent *) = {
	[MappingNotify] = mappingnotify,
	[ClientMessage] = cmessage,
	[ConfigureNotify] = resize,
	[VisibilityNotify] = visibility,
	[UnmapNotify] = unmap,
	[Expose] = expose,
	[FocusIn] = focus,
	[FocusOut] = focus,
	[MotionNotify] = bmotion,
	[ButtonPress] = bpress,
	[ButtonRelease] = brelease,
/*
 * Uncomment if you want the selection to disappear when you select something
 * different in another window.
 */
/*	[SelectionClear] = selclear_, */
	[SelectionNotify] = selnotify,
	[PropertyNotify] = propnotify,
	[SelectionRequest] = selrequest,
};

/* Globals */
static DC dc;
static struct { char label[8]; unsigned char owned[256]; } hex;
static struct { wchar_t *text; int len, caret; } preedit;
/* One idle deadline for the text and cursor visible in the last frame. */
static struct { double due; unsigned int interval; int text, cursor, cursoroff; } blink;
typedef struct {
	const XftGlyphFontSpec *specs;
	Color fg, bg;
	int x, width, len;
	ushort mode;
	uint32_t ul;
} InkRun;

/* Text layer of the backing pixmap, in visible (not history) coordinates. */
static struct {
	Line cells;
	InkRun *runs; /* One span's foregrounds, retained until all backgrounds are filled. */
	unsigned char *safe, *changed, *braille;
	int cols, rows, bulk, cursorrow;
	unsigned char ink[126 - 32 + 1]; /* printable ASCII: measured reach + 1 */
} paint;

static void
paintreset(int cols, int rows)
{
	paint.cols = cols;
	paint.rows = rows;
	paint.cursorrow = -1;
	paint.runs = xrealloc(paint.runs, cols * sizeof(*paint.runs));
	paint.cells = xrealloc(paint.cells, (size_t)cols * rows * sizeof(Glyph));
	paint.changed = xrealloc(paint.changed, cols);
	paint.safe = xrealloc(paint.safe, rows);
	paint.braille = xrealloc(paint.braille, rows);
	memset(paint.braille, 0, rows);
	memset(paint.safe, 0, rows);
}
static XWindow xw;
static XSelection xsel;
static TermWindow win;
static struct {
	Cursor hand;
	int pointing, ctrl, consumed;
} url;

/* Font Ring Cache */
enum {
	FRC_NORMAL,
	FRC_ITALIC,
	FRC_BOLD,
	FRC_ITALICBOLD
};

typedef struct {
	XftFont *font;
	int flags;
	Rune unicodep;
} Fontcache;

/* Fontcache is an array now. A new font will be appended to the array. */
static Fontcache *frc = NULL;
static int frclen = 0;
static int frccap = 0;
static char *usedfont = NULL;
static double usedfontsize = 0;
static double defaultfontsize = 0;
static double fontpoints; /* requested point size, before Xft applies screen DPI */

static char *opt_class = NULL;
static char **opt_cmd  = NULL;
static char *opt_embed = NULL;
static char *opt_font  = NULL;
static char *opt_io    = NULL;
static char *opt_name  = NULL;
static char *opt_title = NULL;

static uint buttons; /* presses routed to the application, until their release */

void
xsetclipboard(char *text)
{
	Atom clipboard = XInternAtom(xw.dpy, "CLIPBOARD", False);
	free(xsel.clipboard);
	xsel.clipboard = text;
	XSetSelectionOwner(xw.dpy, clipboard, xw.win, CurrentTime);
}

void
clippaste(const Arg *dummy)
{
	Atom clipboard;

	clipboard = XInternAtom(xw.dpy, "CLIPBOARD", 0);
	XConvertSelection(xw.dpy, clipboard, xsel.xtarget, clipboard,
			xw.win, CurrentTime);
}

void
selpaste(const Arg *dummy)
{
	XConvertSelection(xw.dpy, XA_PRIMARY, xsel.xtarget, XA_PRIMARY,
			xw.win, CurrentTime);
}

void
numlock(const Arg *dummy)
{
	win.mode ^= MODE_NUMLOCK;
}

void
zoom(const Arg *arg)
{
	Arg larg;

	larg.f = usedfontsize + arg->f;
	zoomabs(&larg);
}

void
zoomabs(const Arg *arg)
{
	xunloadfonts();
	xloadfonts(usedfont, MAX(2, arg->f));
	cresize(0, 0);
	redraw();
	xhints();
}

void
zoomreset(const Arg *arg)
{
	Arg larg;

	if (defaultfontsize > 0) {
		larg.f = defaultfontsize;
		zoomabs(&larg);
	}
}

void
ttysend(const Arg *arg)
{
	ttywrite(arg->s, strlen(arg->s), 1);
}

int
evcol(XEvent *e)
{
	int x = e->xbutton.x - win.ox;
	LIMIT(x, 0, win.tw - 1);
	return x / win.cw;
}

int
evrow(XEvent *e)
{
	int y = e->xbutton.y - win.oy;
	LIMIT(y, 0, win.th - 1);
	return y / win.ch;
}

void
mousesel(XEvent *e, int done)
{
	int type, seltype = SEL_REGULAR;
	uint state = e->xbutton.state & ~(Button1Mask | forcemousemod);

	for (type = 1; type < LEN(selmasks); ++type) {
		if (match(selmasks[type], state)) {
			seltype = type;
			break;
		}
	}
	selextend(evcol(e), evrow(e), seltype, done);
	if (done)
		setsel(getsel(), e->xbutton.time);
}

void
mousereport(XEvent *e)
{
	int len, btn, code;
	int x = evcol(e), y = evrow(e);
	int state = e->xbutton.state;
	char buf[40];
	static int ox, oy;

	if (e->type == MotionNotify) {
		if (x == ox && y == oy)
			return;
		if (!IS_SET(MODE_MOUSEMOTION) && !IS_SET(MODE_MOUSEMANY))
			return;
		/* MODE_MOUSEMOTION: no reporting if no button is pressed */
		if (IS_SET(MODE_MOUSEMOTION) && buttons == 0)
			return;
		/* Set btn to lowest-numbered pressed button, or 12 if no
		 * buttons are pressed. */
		for (btn = 1; btn <= 11 && !(buttons & (1<<(btn-1))); btn++)
			;
		code = 32;
	} else {
		btn = e->xbutton.button;
		/* Only buttons 1 through 11 can be encoded */
		if (btn < 1 || btn > 11)
			return;
		if (e->type == ButtonRelease) {
			/* MODE_MOUSEX10: no button release reporting */
			if (IS_SET(MODE_MOUSEX10))
				return;
			/* Don't send release events for the scroll wheel */
			if (btn == 4 || btn == 5)
				return;
		}
		code = 0;
	}

	ox = x;
	oy = y;

	/* Encode btn into code. If no button is pressed for a motion event in
	 * MODE_MOUSEMANY, then encode it as a release. */
	if ((!IS_SET(MODE_MOUSESGR) && e->type == ButtonRelease) || btn == 12)
		code += 3;
	else if (btn >= 8)
		code += 128 + btn - 8;
	else if (btn >= 4)
		code += 64 + btn - 4;
	else
		code += btn - 1;

	if (!IS_SET(MODE_MOUSEX10)) {
		code += ((state & ShiftMask  ) ?  4 : 0)
		      + ((state & Mod1Mask   ) ?  8 : 0) /* meta key: alt */
		      + ((state & ControlMask) ? 16 : 0);
	}

	if (IS_SET(MODE_MOUSESGR)) {
		len = snprintf(buf, sizeof(buf), "\033[<%d;%d;%d%c",
				code, x+1, y+1,
				e->type == ButtonRelease ? 'm' : 'M');
	} else if (x < 223 && y < 223) {
		len = snprintf(buf, sizeof(buf), "\033[M%c%c%c",
				32+code, 32+x+1, 32+y+1);
	} else {
		return;
	}

	ttywrite(buf, len, 0);
}

uint
buttonmask(uint button)
{
	return button == Button1 ? Button1Mask
	     : button == Button2 ? Button2Mask
	     : button == Button3 ? Button3Mask
	     : button == Button4 ? Button4Mask
	     : button == Button5 ? Button5Mask
	     : 0;
}

int
mouseaction(XEvent *e, uint release)
{
	MouseShortcut *ms;

	/* ignore Button<N>mask for Button<N> - it's set on release */
	uint state = e->xbutton.state & ~buttonmask(e->xbutton.button);

	for (ms = mshortcuts; ms < mshortcuts + LEN(mshortcuts); ms++) {
		if (ms->release == release &&
		    ms->button == e->xbutton.button &&
		    (match(ms->mod, state) ||  /* exact or forced */
		     match(ms->mod, state & ~forcemousemod))) {
			ms->func(&(ms->arg));
			return 1;
		}
	}

	return 0;
}

static int
urlhit(int x, int y, uint state, char uri[URL_MAX])
{
	x -= win.ox;
	y -= win.oy;
	return !xsyncactive() &&
	       match(ControlMask, state & ~forcemousemod) &&
	       (!IS_SET(MODE_MOUSE) || (state & forcemousemod)) &&
	       BETWEEN(x, 0, win.tw - 1) && BETWEEN(y, 0, win.th - 1) &&
	       turlat(x / win.cw, y / win.ch, uri);
}

static void
linkcursor(int pointing)
{
	if (url.pointing == pointing)
		return;
	if (pointing && !url.hand)
		url.hand = XCreateFontCursor(xw.dpy, XC_hand2);
	XDefineCursor(xw.dpy, xw.win, pointing ? url.hand : xw.attrs.cursor);
	url.pointing = pointing;
}

static void
linkevents(int ctrl)
{
	long mask = xw.attrs.event_mask;

	url.ctrl = ctrl && IS_SET(MODE_FOCUSED);
	MODBIT(xw.attrs.event_mask, IS_SET(MODE_MOUSEMANY) || url.ctrl, PointerMotionMask);
	if (mask != xw.attrs.event_mask)
		XChangeWindowAttributes(xw.dpy, xw.win, CWEventMask, &xw.attrs);
}

static void
linkpoll(void)
{
	Window root, child;
	int rx, ry, x, y;
	uint state;
	char uri[URL_MAX];

	if (!IS_SET(MODE_FOCUSED) ||
	    !XQueryPointer(xw.dpy, xw.win, &root, &child, &rx, &ry, &x, &y, &state)) {
		linkevents(0);
		linkcursor(0);
		return;
	}
	linkevents((state & ControlMask) != 0);
	linkcursor(!(state & Button1Mask) && urlhit(x, y, state, uri));
}

void
bpress(XEvent *e)
{
	int btn = e->xbutton.button;
	struct timespec now;
	int snap;

	/* A local drag keeps the wheel even after the force-selection modifier
	 * is released. Re-anchor its moving end to the newly visible row. */
	if ((btn == Button4 || btn == Button5) &&
	    (e->xbutton.state & Button1Mask) && !(buttons & 1) && !url.consumed) {
		if (thistoryscroll(btn == Button4 ? 3 : -3))
			mousesel(e, 0);
		return;
	}

	if (IS_SET(MODE_MOUSE) && ((buttons & 1) || !(e->xbutton.state & forcemousemod))) {
		if (BETWEEN(btn, 1, 11))
			buttons |= 1 << (btn-1);
		mousereport(e);
		return;
	}

	/* Leave the alternate screen's wheel bindings to mouseaction. */
	if ((btn == Button4 || btn == Button5) &&
	    match(XK_NO_MOD, e->xbutton.state & ~forcemousemod) &&
	    thistoryscroll(btn == Button4 ? 3 : -3))
		return;

	if (mouseaction(e, 0))
		return;

	if (btn == Button1) {
		char uri[URL_MAX];
		linkcursor(0);
		if (urlhit(e->xbutton.x, e->xbutton.y, e->xbutton.state, uri)) {
			/* Don't report a release or drag for a press handled here. */
			url.consumed = 1;
			turlopen(uri, XConnectionNumber(xw.dpy));
			return;
		}
		/*
		 * If the user clicks below predefined timeouts specific
		 * snapping behaviour is exposed.
		 */
		clock_gettime(CLOCK_MONOTONIC, &now);
		if (TIMEDIFF(now, xsel.tclick2) <= tripleclicktimeout) {
			snap = SNAP_LINE;
		} else if (TIMEDIFF(now, xsel.tclick1) <= doubleclicktimeout) {
			snap = SNAP_WORD;
		} else {
			snap = 0;
		}
		xsel.tclick2 = xsel.tclick1;
		xsel.tclick1 = now;

		selstart(evcol(e), evrow(e), snap);
	}
}

void
propnotify(XEvent *e)
{
	XPropertyEvent *xpev = &e->xproperty;
	Atom clipboard = XInternAtom(xw.dpy, "CLIPBOARD", 0);
	if (xpev->state == PropertyNewValue &&
			(xpev->atom == XA_PRIMARY ||
			 xpev->atom == clipboard)) {
		selnotify(e);
	}
}

static void
pastepaths(const char *s)
{
	thistorybottom();
	if (IS_SET(MODE_BRCKTPASTE)) ttywrite("\033[200~", 6, 0);
	ttywrite(s, strlen(s), 1);
	if (IS_SET(MODE_BRCKTPASTE)) ttywrite("\033[201~", 6, 0);
}

void
selnotify(XEvent *e)
{
	ulong nitems, ofs, rem;
	int format;
	uchar *data, *last, *repl;
	Atom type, incratom, property = None;

	if (e->type == SelectionNotify && dndselection(&e->xselection, pastepaths))
		return;
	incratom = XInternAtom(xw.dpy, "INCR", 0);

	ofs = 0;
	if (e->type == SelectionNotify)
		property = e->xselection.property;
	else if (e->type == PropertyNotify)
		property = e->xproperty.atom;

	if (property == None)
		return;

	do {
		if (XGetWindowProperty(xw.dpy, xw.win, property, ofs,
					BUFSIZ/4, False, AnyPropertyType,
					&type, &format, &nitems, &rem,
					&data)) {
			fprintf(stderr, "Clipboard allocation failed\n");
			return;
		}

		if (e->type == PropertyNotify && nitems == 0 && rem == 0) {
			/*
			 * If there is some PropertyNotify with no data, then
			 * this is the signal of the selection owner that all
			 * data has been transferred. We won't need to receive
			 * PropertyNotify events anymore.
			 */
			MODBIT(xw.attrs.event_mask, 0, PropertyChangeMask);
			XChangeWindowAttributes(xw.dpy, xw.win, CWEventMask,
					&xw.attrs);
		}

		if (type == incratom) {
			/*
			 * Activate the PropertyNotify events so we receive
			 * when the selection owner does send us the next
			 * chunk of data.
			 */
			MODBIT(xw.attrs.event_mask, 1, PropertyChangeMask);
			XChangeWindowAttributes(xw.dpy, xw.win, CWEventMask,
					&xw.attrs);

			/*
			 * Deleting the property is the transfer start signal.
			 */
			XDeleteProperty(xw.dpy, xw.win, (int)property);
			continue;
		}

		/*
		 * As seen in getsel:
		 * Line endings are inconsistent in the terminal and GUI world
		 * copy and pasting. When receiving some selection data,
		 * replace all '\n' with '\r'.
		 * FIXME: Fix the computer world.
		 */
		repl = data;
		last = data + nitems * format / 8;
		while ((repl = memchr(repl, '\n', last - repl))) {
			*repl++ = '\r';
		}

		if (IS_SET(MODE_BRCKTPASTE) && ofs == 0)
			ttywrite("\033[200~", 6, 0);
		ttywrite((char *)data, nitems * format / 8, 1);
		if (IS_SET(MODE_BRCKTPASTE) && rem == 0)
			ttywrite("\033[201~", 6, 0);
		XFree(data);
		/* number of 32-bit chunks returned */
		ofs += nitems * format / 32;
	} while (rem > 0);

	/*
	 * Deleting the property again tells the selection owner to send the
	 * next data chunk in the property.
	 */
	XDeleteProperty(xw.dpy, xw.win, (int)property);
}

void
selclear_(XEvent *e)
{
	selclear();
}

void
selrequest(XEvent *e)
{
	XSelectionRequestEvent *xsre;
	XSelectionEvent xev;
	Atom xa_targets, string, clipboard;
	char *seltext;

	xsre = (XSelectionRequestEvent *) e;
	xev.type = SelectionNotify;
	xev.requestor = xsre->requestor;
	xev.selection = xsre->selection;
	xev.target = xsre->target;
	xev.time = xsre->time;
	if (xsre->property == None)
		xsre->property = xsre->target;

	/* reject */
	xev.property = None;

	xa_targets = XInternAtom(xw.dpy, "TARGETS", 0);
	if (xsre->target == xa_targets) {
		/* respond with the supported type */
		string = xsel.xtarget;
		XChangeProperty(xsre->display, xsre->requestor, xsre->property,
				XA_ATOM, 32, PropModeReplace,
				(uchar *) &string, 1);
		xev.property = xsre->property;
	} else if (xsre->target == xsel.xtarget || xsre->target == XA_STRING) {
		/*
		 * xith XA_STRING non ascii characters may be incorrect in the
		 * requestor. It is not our problem, use utf8.
		 */
		clipboard = XInternAtom(xw.dpy, "CLIPBOARD", 0);
		if (xsre->selection == XA_PRIMARY) {
			seltext = xsel.primary;
		} else if (xsre->selection == clipboard) {
			seltext = xsel.clipboard;
		} else {
			fprintf(stderr,
				"Unhandled clipboard selection 0x%lx\n",
				xsre->selection);
			return;
		}
		if (seltext != NULL) {
			XChangeProperty(xsre->display, xsre->requestor,
					xsre->property, xsre->target,
					8, PropModeReplace,
					(uchar *)seltext, strlen(seltext));
			xev.property = xsre->property;
		}
	}

	/* all done, send a notification to the listener */
	if (!XSendEvent(xsre->display, xsre->requestor, 1, 0, (XEvent *) &xev))
		fprintf(stderr, "Error sending SelectionNotify event\n");
}

void
setsel(char *str, Time t)
{
	if (!str)
		return;

	free(xsel.primary);
	xsel.primary = str;

	XSetSelectionOwner(xw.dpy, XA_PRIMARY, xw.win, t);
	if (XGetSelectionOwner(xw.dpy, XA_PRIMARY) != xw.win)
		selclear();
}

void
brelease(XEvent *e)
{
	int btn = e->xbutton.button;

	if (BETWEEN(btn, 1, 11) && (buttons & (1 << (btn-1)))) {
		buttons &= ~(1 << (btn-1));
		if (IS_SET(MODE_MOUSE))
			mousereport(e);
		return;
	}

	if (btn == Button1 && url.consumed) {
		url.consumed = 0;
		if (url.ctrl)
			linkpoll();
		return;
	}
	if (mouseaction(e, 1))
		return;
	if (btn == Button1)
		mousesel(e, 1);
}

void
bmotion(XEvent *e)
{
	char uri[URL_MAX];

	if (url.consumed)
		return;
	linkevents((e->xmotion.state & ControlMask) != 0);
	if ((e->xmotion.state & Button1Mask) && !(buttons & 1)) {
		mousesel(e, 0);
	} else if (IS_SET(MODE_MOUSE) && (buttons || !(e->xmotion.state & forcemousemod))) {
		linkcursor(0);
		mousereport(e);
	} else {
		linkcursor(IS_SET(MODE_FOCUSED) && urlhit(e->xmotion.x, e->xmotion.y, e->xmotion.state, uri));
	}
}

/* Move the published pixels without drawing pending PTY output. The GC
 * retains the border color from the last draw (or a new blank pixmap). */
static void
xshiftgrid(int ox, int oy)
{
	int right = ox + win.tw, bottom = oy + win.th;
	XRectangle padding[] = {
		{0, 0, win.bufw, oy}, {0, bottom, win.bufw, win.bufh-bottom},
		{0, oy, ox, win.th}, {right, oy, win.bufw-right, win.th},
	};
	Drawable layers[] = { xw.buf, xw.frame };
	for (size_t i=0; i<LEN(layers) && layers[i]; ++i) {
		XCopyArea(xw.dpy, layers[i], layers[i], dc.gc, win.ox, win.oy,
		          win.tw, win.th, ox, oy);
		XFillRectangles(xw.dpy, layers[i], dc.gc, padding, LEN(padding));
	}
	XCopyArea(xw.dpy, xw.frame ? xw.frame:xw.buf, xw.win, dc.gc, 0, 0, win.w, win.h, 0, 0);
}

void
cresize(int width, int height)
{
	int col, row, ox, oy;

	if (width != 0)
		win.w = width;
	if (height != 0)
		win.h = height;

	col = (win.w - 2 * borderpx) / win.cw;
	row = (win.h - 2 * borderpx) / win.ch;
	col = MAX(1, col);
	row = MAX(1, row);

	ox = centergrid ? MAX(borderpx, (win.w - col * win.cw) / 2) : borderpx;
	oy = centergrid ? MAX(borderpx, (win.h - row * win.ch) / 2) : borderpx;
	/* Font changes call cresize(0, 0) and still need a new surface. */
	if (width && height && win.tw == col * win.cw && win.th == row * win.ch) {
		if (ox == win.ox && oy == win.oy)
			return; /* Expose copies newly visible padding from the pixmap. */
		xshiftgrid(ox, oy);
		win.ox = ox;
		win.oy = oy;
		xximspot(xw.ime.col, xw.ime.row);
		if (url.ctrl)
			linkpoll();
		return;
	}
	win.ox = ox;
	win.oy = oy;
	tresize(col, row);
	xresize(col, row);
	xximspot(xw.ime.col, xw.ime.row);
	ttyresize(win.tw, win.th);
	xrequestframe();
}

static void
freeframe(void)
{
	if (!xw.frame) return;
	XRenderFreePicture(xw.dpy,xw.dstpicture);
	XFreePixmap(xw.dpy,xw.frame);
	xw.frame = None;
}

void
xresize(int col, int row)
{
	win.tw = col * win.cw;
	win.th = row * win.ch;

	win.bufw = 2 * borderpx + win.tw + win.cw - 1;
	win.bufh = 2 * borderpx + win.th + win.ch - 1;
	freeframe();
	XFreePixmap(xw.dpy, xw.buf);
	xw.buf = XCreatePixmap(xw.dpy, xw.win, win.bufw, win.bufh,
			DefaultDepth(xw.dpy, xw.scr));
	XftDrawChange(xw.draw, xw.buf);
	XSetForeground(xw.dpy, dc.gc, dc.col[IS_SET(MODE_REVERSE) ? defaultfg : defaultbg].pixel);
	XFillRectangle(xw.dpy, xw.buf, dc.gc, 0, 0, win.bufw, win.bufh);

	/* resize to new width */
	xw.specbuf = xrealloc(xw.specbuf, col * sizeof(GlyphFontSpec));
	paintreset(col, row);
}

ushort
sixd_to_16bit(int x)
{
	return x == 0 ? 0 : 0x3737 + 0x2828 * x;
}

int
xloadcolor(int i, const char *name, Color *ncolor)
{
	XRenderColor color = { .alpha = 0xffff };

	if (!name) {
		if (BETWEEN(i, 16, 255)) { /* 256 color */
			if (i < 6*6*6+16) { /* same colors as xterm */
				color.red   = sixd_to_16bit( ((i-16)/36)%6 );
				color.green = sixd_to_16bit( ((i-16)/6) %6 );
				color.blue  = sixd_to_16bit( ((i-16)/1) %6 );
			} else { /* greyscale */
				color.red = 0x0808 + 0x0a0a * (i - (6*6*6+16));
				color.green = color.blue = color.red;
			}
			return XftColorAllocValue(xw.dpy, xw.vis,
			                          xw.cmap, &color, ncolor);
		} else
			name = colorname[i];
	}

	return XftColorAllocName(xw.dpy, xw.vis, xw.cmap, name, ncolor);
}

void
xloadcols(void)
{
	for (int i = 0; i < LEN(dc.col); ++i) {
		if (dc.override[i]) XftColorFree(xw.dpy, xw.vis, xw.cmap, &dc.col[i]);
		dc.col[i] = dc.base[i];
		dc.override[i] = 0;
	}
	if (paint.rows) memset(paint.safe, 0, paint.rows);
}

static const char *
resource(XrmDatabase db, const char *key)
{
	char name[256], class[256], *type;
	XrmValue value;
	snprintf(name, sizeof name, "%s.%s", opt_name ? opt_name : "st", key);
	snprintf(class, sizeof class, "%s.%c%s", opt_class ? opt_class : "St", key[0]-'a'+'A', key+1);
	return db && XrmGetResource(db, name, class, &type, &value) ? value.addr : NULL;
}

static double
resnumber(XrmDatabase db, const char *key, double fallback, double min, double max, int integer)
{
	const char *s = resource(db, key);
	if (!s) return fallback;
	char *end;
	double v = strtod(s, &end);
	if (end != s && !*end && BETWEEN(v, min, max) && (!integer || v == floor(v))) return v;
	fprintf(stderr, "jt: ignoring invalid %s: %s\n", key, s);
	return fallback;
}

static void
xresources(int initial)
{
	Window root = RootWindow(xw.dpy, 0); /* RESOURCE_MANAGER belongs to screen zero */
	Atom type;
	int format, changed = 0;
	unsigned long count, rest;
	unsigned char *raw = NULL;
	int rc = XGetWindowProperty(xw.dpy, root, XA_RESOURCE_MANAGER, 0, 1<<18, False,
	    XA_STRING, &type, &format, &count, &rest, &raw);
	XrmDatabase db = NULL;
	if (rc == Success && type == XA_STRING && format == 8 && !rest)
		db = XrmGetStringDatabase((char *)raw);
	else if (rc != Success || type != None) {
		fprintf(stderr, "jt: cannot read RESOURCE_MANAGER\n");
		if (!initial) { XFree(raw); return; }
	}
	XFree(raw);
	if (initial && db) {
		const char *s = resource(db, "font");
		if (s && *s && !opt_font) font = xstrdup(s);
		borderpx = resnumber(db, "borderpx", borderpx, 0, 256, 1);
		centergrid = resnumber(db, "centergrid", centergrid, 0, 1, 1);
		historyrows = resnumber(db, "historyrows", historyrows, 0, 1000000, 1);
		cwscale = resnumber(db, "cwscale", cwscale, .25, 4, 0);
		chscale = resnumber(db, "chscale", chscale, .25, 4, 0);
		ctrlcopy = resnumber(db, "ctrlCopy", ctrlcopy, 0, 1, 1);
		cursorshape = resnumber(db, "cursorshape", cursorshape, 0, 7, 1);
	}
	unsigned int ms = resnumber(db, "blinktimeout", blinktimeout, 0, UINT_MAX, 1);
	if (ms != blink.interval) {
		blink.interval = ms;
		blink.due = blink.cursoroff = 0;
		if (IS_SET(MODE_BLINK)) {
			win.mode &= ~MODE_BLINK;
			tsetdirtattr(ATTR_BLINK);
		}
		if (!initial) xrequestframe();
	}
	for (int i = 0; i < LEN(dc.base); ++i) {
		char key[24];
		const char *s = NULL;
		if (i == defaultfg) s = resource(db, "foreground");
		else if (i == defaultbg) s = resource(db, "background");
		else if (i == defaultcs) s = resource(db, "cursorColor");
		else if (i < 16) {
			snprintf(key, sizeof key, "color%d", i);
			s = resource(db, key);
		} else if (!initial) continue;
		Color c;
		if (!xloadcolor(i, s, &c)) {
			fprintf(stderr, "jt: invalid color %s at index %d\n", s ? s : "(default)", i);
			if (!initial) continue;
			if (!xloadcolor(i, NULL, &c)) die("cannot allocate default color %d\n", i);
		}
		if (!initial) {
			changed |= memcmp(&dc.base[i].color, &c.color, sizeof c.color) != 0;
			XftColorFree(xw.dpy, xw.vis, xw.cmap, &dc.base[i]);
		}
		dc.base[i] = c;
		if (!dc.override[i]) dc.col[i] = c;
	}
	if (db) XrmDestroyDatabase(db);
	if (changed) {
		memset(paint.safe, 0, paint.rows);
		redraw();
		treporttheme(0);
	}
}

int
xpreferdark(void)
{
	/* Classify the configured background, never an application's OSC override. */
	XRenderColor c = dc.base[defaultbg].color;
	return 299*c.red + 587*c.green + 114*c.blue < 32768*1000;
}

int
xgetcolor(int x, unsigned char *r, unsigned char *g, unsigned char *b)
{
	if (!BETWEEN(x, 0, (int)LEN(dc.col) - 1))
		return 1;

	*r = dc.col[x].color.red >> 8;
	*g = dc.col[x].color.green >> 8;
	*b = dc.col[x].color.blue >> 8;

	return 0;
}

int
xsetcolorname(int x, const char *name)
{
	Color ncolor;

	if (!BETWEEN(x, 0, (int)LEN(dc.col) - 1))
		return 1;

	if (name && !xloadcolor(x, name, &ncolor))
		return 1;

	if (dc.override[x]) XftColorFree(xw.dpy, xw.vis, xw.cmap, &dc.col[x]);
	dc.override[x] = name != NULL;
	dc.col[x] = name ? ncolor : dc.base[x];
	memset(paint.safe, 0, paint.rows);

	return 0;
}

/*
 * Absolute coordinates.
 */
void
xclear(int x1, int y1, int x2, int y2)
{
	XftDrawRect(xw.draw,
			&dc.col[IS_SET(MODE_REVERSE)? defaultfg : defaultbg],
			x1, y1, x2-x1, y2-y1);
}

void
xhints(void)
{
	XClassHint class = {opt_name ? opt_name : "st-256color",
	                    opt_class ? opt_class : "st-256color"};
	XWMHints wm = {.flags = InputHint, .input = 1};
	XSizeHints *sizeh;

	sizeh = XAllocSizeHints();

	sizeh->flags = PSize | PResizeInc | PBaseSize | PMinSize;
	sizeh->height = win.h;
	sizeh->width = win.w;
	sizeh->height_inc = sizeh->width_inc = 1;
	sizeh->base_height = 2 * borderpx;
	sizeh->base_width = 2 * borderpx;
	sizeh->min_height = win.ch + 2 * borderpx;
	sizeh->min_width = win.cw + 2 * borderpx;
	if (xw.isfixed) {
		sizeh->flags |= PMaxSize;
		sizeh->min_width = sizeh->max_width = win.w;
		sizeh->min_height = sizeh->max_height = win.h;
	}
	if (xw.gm & (XValue|YValue)) {
		sizeh->flags |= USPosition | PWinGravity;
		sizeh->x = xw.l;
		sizeh->y = xw.t;
		sizeh->win_gravity = xgeommasktogravity(xw.gm);
	}

	XSetWMProperties(xw.dpy, xw.win, NULL, NULL, NULL, 0, sizeh, &wm,
			&class);
	XFree(sizeh);
}

int
xgeommasktogravity(int mask)
{
	switch (mask & (XNegative|YNegative)) {
	case 0:
		return NorthWestGravity;
	case XNegative:
		return NorthEastGravity;
	case YNegative:
		return SouthWestGravity;
	}

	return SouthEastGravity;
}

int
xloadfont(Font *f, FcPattern *pattern)
{
	FcPattern *configured;
	FcPattern *match;
	FcResult result;
	XGlyphInfo extents;
	int wantattr, haveattr;

	/*
	 * Manually configure instead of calling XftMatchFont
	 * so that we can use the configured pattern for
	 * "missing glyph" lookups.
	 */
	configured = FcPatternDuplicate(pattern);
	if (!configured)
		return 1;

	FcConfigSubstitute(NULL, configured, FcMatchPattern);
	XftDefaultSubstitute(xw.dpy, xw.scr, configured);

	match = FcFontMatch(NULL, configured, &result);
	if (!match) {
		FcPatternDestroy(configured);
		return 1;
	}

	if (!(f->match = XftFontOpenPattern(xw.dpy, match))) {
		FcPatternDestroy(configured);
		FcPatternDestroy(match);
		return 1;
	}

	if ((XftPatternGetInteger(pattern, "slant", 0, &wantattr) ==
	    XftResultMatch)) {
		/* Report substitutions without changing the requested ink. */
		if ((XftPatternGetInteger(f->match->pattern, "slant", 0,
		    &haveattr) != XftResultMatch) || haveattr < wantattr) {
			fputs("font slant does not match\n", stderr);
		}
	}

	if ((XftPatternGetInteger(pattern, "weight", 0, &wantattr) ==
	    XftResultMatch)) {
		if ((XftPatternGetInteger(f->match->pattern, "weight", 0,
		    &haveattr) != XftResultMatch) || haveattr != wantattr) {
			fputs("font weight does not match\n", stderr);
		}
	}

	XftTextExtentsUtf8(xw.dpy, f->match,
		(const FcChar8 *) ascii_printable,
		strlen(ascii_printable), &extents);

	f->set = NULL;
	f->pattern = configured;

	f->ascent = f->match->ascent;
	f->descent = f->match->descent;
	f->lbearing = 0;
	f->rbearing = f->match->max_advance_width;

	f->height = f->ascent + f->descent;
	f->width = DIVCEIL(extents.xOff, strlen(ascii_printable));

	return 0;
}

void
xloadfonts(const char *fontstr, double fontsize)
{
	FcPattern *pattern;
	double fontval;

	if (fontstr[0] == '-')
		pattern = XftXlfdParse(fontstr, False, False);
	else
		pattern = FcNameParse((const FcChar8 *)fontstr);

	if (!pattern)
		die("can't open font %s\n", fontstr);

	if (fontsize > 1) {
		FcPatternDel(pattern, FC_PIXEL_SIZE);
		FcPatternDel(pattern, FC_SIZE);
		FcPatternAddDouble(pattern, FC_PIXEL_SIZE, (double)fontsize);
		usedfontsize = fontsize;
	} else {
		if (FcPatternGetDouble(pattern, FC_PIXEL_SIZE, 0, &fontval) ==
				FcResultMatch) {
			usedfontsize = fontval;
		} else if (FcPatternGetDouble(pattern, FC_SIZE, 0, &fontval) ==
				FcResultMatch) {
			fontpoints = fontval;
			usedfontsize = -1;
		} else {
			/*
			 * Default font size is 12, if none given. This is to
			 * have a known usedfontsize value.
			 */
			FcPatternAddDouble(pattern, FC_PIXEL_SIZE, 12);
			usedfontsize = 12;
		}
		defaultfontsize = usedfontsize;
	}

	if (xloadfont(&dc.font, pattern))
		die("can't open font %s\n", fontstr);

	if (usedfontsize < 0) {
		FcPatternGetDouble(dc.font.match->pattern,
		                   FC_PIXEL_SIZE, 0, &fontval);
		usedfontsize = fontval;
		if (fontsize == 0)
			defaultfontsize = fontval;
	}

	/* Setting character width and height. */
	win.cw = ceilf(dc.font.width * cwscale);
	win.ch = ceilf(dc.font.height * chscale);
	win.textdy = ceilf((win.ch - dc.font.height) * 0.5f);

	dc.basepattern = pattern;
}

static void
xloadvariant(Font *f, int mode)
{
	FcPattern *pattern = FcPatternDuplicate(dc.basepattern);
	if (!pattern) die("cannot duplicate font pattern\n");
	FcPatternDel(pattern, FC_SLANT);
	FcPatternAddInteger(pattern, FC_SLANT, mode & ATTR_ITALIC ? FC_SLANT_ITALIC : FC_SLANT_ROMAN);
	if (mode & ATTR_BOLD) {
		FcPatternDel(pattern, FC_WEIGHT);
		FcPatternAddInteger(pattern, FC_WEIGHT, FC_WEIGHT_BOLD);
	}
	if (xloadfont(f, pattern)) die("can't open variant of %s\n", usedfont);
	FcPatternDestroy(pattern);
}

void
xunloadfont(Font *f)
{
	if (!f->match) return;
	XftFontClose(xw.dpy, f->match);
	FcPatternDestroy(f->pattern);
	if (f->set)
		FcFontSetDestroy(f->set);
	*f = (Font){0};
}

void
xunloadfonts(void)
{
	memset(paint.ink, 0, sizeof(paint.ink));
	/* Free the loaded fonts in the font cache.  */
	while (frclen > 0)
		XftFontClose(xw.dpy, frc[--frclen].font);

	FcPatternDestroy(dc.basepattern);
	xunloadfont(&dc.font);
	xunloadfont(&dc.bfont);
	xunloadfont(&dc.ifont);
	xunloadfont(&dc.ibfont);
}

/* XIM delivers replacements indexed in characters, not UTF-8 bytes. */
static int
preeditdraw(XIC ic, XPointer client, XPointer data)
{
	XIMPreeditDrawCallbackStruct *d = (void *)data;
	XIMText *t = d->text;
	int first = d->chg_first, cut = d->chg_length;
	int add = t ? t->length : 0;

	if (t && !t->string.multi_byte) goto caret; /* feedback only */
	if (first < 0 || first > preedit.len || cut < 0 || cut > preedit.len-first)
		return 0;
	int keep = preedit.len-cut;
	if (add > INT_MAX-keep) return 0;
	if (add > cut)
		preedit.text = xrealloc(preedit.text, (size_t)(keep+add) * sizeof(wchar_t));
	if (first+cut < preedit.len)
		wmemmove(preedit.text+first+add, preedit.text+first+cut, keep-first);
	if (add) {
		wchar_t *dst = preedit.text+first;
		if (t->encoding_is_wchar) wmemcpy(dst, t->string.wide_char, add);
		else if (mbstowcs(dst, t->string.multi_byte, add) != (size_t)add)
			wmemset(dst, L'\uFFFD', add);
	}
	preedit.len = keep+add;
caret:
	preedit.caret = d->caret;
	LIMIT(preedit.caret, 0, preedit.len);
	xrequestframe();
	return 0;
}

static int
preeditreset(XIC ic, XPointer client, XPointer data)
{
	free(preedit.text);
	preedit.text = NULL;
	preedit.len = preedit.caret = 0;
	xrequestframe();
	return -1; /* start callback: no length limit */
}

static int
preeditcaret(XIC ic, XPointer client, XPointer data)
{
	XIMPreeditCaretCallbackStruct *c = (void *)data;
	switch (c->direction) {
	case XIMAbsolutePosition: preedit.caret = c->position; break;
	case XIMForwardChar: if (preedit.caret < preedit.len) ++preedit.caret; break;
	case XIMBackwardChar: if (preedit.caret) --preedit.caret; break;
	default: break;
	}
	LIMIT(preedit.caret, 0, preedit.len);
	c->position = preedit.caret;
	xrequestframe();
	return 0;
}

int
ximopen(Display *dpy)
{
	XIMCallback imdestroy = { .client_data = NULL, .callback = ximdestroy };
	XICCallback icdestroy = { .client_data = NULL, .callback = xicdestroy };

	xw.ime.xim = XOpenIM(xw.dpy, NULL, NULL, NULL);
	if (xw.ime.xim == NULL)
		return 0;

	if (XSetIMValues(xw.ime.xim, XNDestroyCallback, &imdestroy, NULL))
		fprintf(stderr, "XSetIMValues: "
		                "Could not set XNDestroyCallback.\n");

	xw.ime.spotlist = XVaCreateNestedList(0, XNSpotLocation, &xw.ime.spot,
	                                      NULL);

	if (xw.ime.xic == NULL) {
		XICCallback reset = {NULL, preeditreset}, draw = {NULL, preeditdraw}, caret = {NULL, preeditcaret};
		XVaNestedList attrs = XVaCreateNestedList(0, XNPreeditStartCallback, &reset,
		        XNPreeditDrawCallback, &draw, XNPreeditCaretCallback, &caret,
		        XNPreeditDoneCallback, &reset, NULL);
		xw.ime.xic = XCreateIC(xw.ime.xim, XNInputStyle, XIMPreeditCallbacks | XIMStatusNothing,
		                       XNClientWindow, xw.win, XNDestroyCallback, &icdestroy,
		                       XNPreeditAttributes, attrs, NULL);
		XFree(attrs);
	}
	if (xw.ime.xic == NULL) {
		xw.ime.xic = XCreateIC(xw.ime.xim, XNInputStyle,
		                       XIMPreeditNothing | XIMStatusNothing,
		                       XNClientWindow, xw.win,
		                       XNDestroyCallback, &icdestroy,
		                       NULL);
	}
	if (xw.ime.xic == NULL)
		fprintf(stderr, "XCreateIC: Could not create input context.\n");
	else if (IS_SET(MODE_FOCUSED))
		XSetICFocus(xw.ime.xic);

	return 1;
}

void
ximinstantiate(Display *dpy, XPointer client, XPointer call)
{
	if (ximopen(dpy))
		XUnregisterIMInstantiateCallback(xw.dpy, NULL, NULL, NULL,
		                                 ximinstantiate, NULL);
}

void
ximdestroy(XIM xim, XPointer client, XPointer call)
{
	xw.ime.xim = NULL;
	XRegisterIMInstantiateCallback(xw.dpy, NULL, NULL, NULL,
	                               ximinstantiate, NULL);
	XFree(xw.ime.spotlist);
}

int
xicdestroy(XIC xim, XPointer client, XPointer call)
{
	preeditreset(xim, client, call);
	xw.ime.xic = NULL;
	return 1;
}

int
xinit(int cols, int rows)
{
	XGCValues gcvalues;
	Window parent, root;
	pid_t thispid = getpid();

	if (!(xw.dpy = XOpenDisplay(NULL)))
		die("can't open display\n");
	xw.scr = XDefaultScreen(xw.dpy);
	xw.vis = XDefaultVisual(xw.dpy, xw.scr);

	root = XRootWindow(xw.dpy, xw.scr);
	XSetWindowAttributes hidden = {.override_redirect = True};
	xw.win = XCreateWindow(xw.dpy, root, 0, 0, 1, 1, 0,
			DefaultDepth(xw.dpy, xw.scr), InputOutput, xw.vis,
			CWOverrideRedirect, &hidden);
	/* Give the child a usable WINDOWID before loading fonts. */
	xsetenv();
	XSync(xw.dpy, False);
	int ptyfd = ttynew(shell, opt_io, opt_cmd);

	/* font */
	if (!FcInit())
		die("could not init fontconfig.\n");

	xw.cmap = XDefaultColormap(xw.dpy, xw.scr);
	XrmInitialize();
	XSelectInput(xw.dpy, RootWindow(xw.dpy, 0), PropertyChangeMask);
	xresources(1);
	xresetcursor();
	usedfont = (opt_font == NULL)? font : opt_font;
	xloadfonts(usedfont, 0);

	/* adjust fixed window geometry */
	win.w = 2 * borderpx + cols * win.cw;
	win.h = 2 * borderpx + rows * win.ch;
	if (xw.gm & XNegative)
		xw.l += DisplayWidth(xw.dpy, xw.scr) - win.w - 2;
	if (xw.gm & YNegative)
		xw.t += DisplayHeight(xw.dpy, xw.scr) - win.h - 2;

	/* Events */
	xw.attrs.background_pixel = dc.col[defaultbg].pixel;
	xw.attrs.border_pixel = dc.col[defaultbg].pixel;
	xw.attrs.bit_gravity = NorthWestGravity;
	kittyinit(xw.dpy);
	xw.attrs.event_mask = FocusChangeMask | KeymapStateMask | KeyPressMask | KeyReleaseMask
		| ExposureMask | VisibilityChangeMask | StructureNotifyMask
		| ButtonMotionMask | ButtonPressMask | ButtonReleaseMask;
	xw.attrs.colormap = xw.cmap;
	xw.attrs.cursor = XCreateFontCursor(xw.dpy, mouseshape);

	if (!(opt_embed && (parent = strtol(opt_embed, NULL, 0))))
		parent = root;
	XMoveResizeWindow(xw.dpy, xw.win, xw.l, xw.t, win.w, win.h);
	XChangeWindowAttributes(xw.dpy, xw.win,
			CWBackPixel | CWBorderPixel | CWBitGravity | CWEventMask | CWColormap | CWCursor,
			&xw.attrs);
	if (parent != root)
		XReparentWindow(xw.dpy, xw.win, parent, xw.l, xw.t);

	memset(&gcvalues, 0, sizeof(gcvalues));
	gcvalues.graphics_exposures = False;
	dc.gc = XCreateGC(xw.dpy, xw.win, GCGraphicsExposures,
			&gcvalues);
	xw.buf = XCreatePixmap(xw.dpy, xw.win, win.w, win.h,
			DefaultDepth(xw.dpy, xw.scr));
	XSetForeground(xw.dpy, dc.gc, dc.col[defaultbg].pixel);
	XFillRectangle(xw.dpy, xw.buf, dc.gc, 0, 0, win.w, win.h);

	/* font spec buffer */
	xw.specbuf = xmalloc(cols * sizeof(GlyphFontSpec));
	paintreset(cols, rows);

	/* Xft rendering context */
	xw.draw = XftDrawCreate(xw.dpy, xw.buf, xw.vis, xw.cmap);

	dndinit(xw.dpy, xw.win);
	xw.xembed = XInternAtom(xw.dpy, "_XEMBED", False);
	xw.wmdeletewin = XInternAtom(xw.dpy, "WM_DELETE_WINDOW", False);
	xw.netwmname = XInternAtom(xw.dpy, "_NET_WM_NAME", False);
	xw.netwmiconname = XInternAtom(xw.dpy, "_NET_WM_ICON_NAME", False);
	XSetWMProtocols(xw.dpy, xw.win, &xw.wmdeletewin, 1);

	xw.netwmpid = XInternAtom(xw.dpy, "_NET_WM_PID", False);
	XChangeProperty(xw.dpy, xw.win, xw.netwmpid, XA_CARDINAL, 32,
			PropModeReplace, (uchar *)&thispid, 1);

	win.mode = MODE_NUMLOCK;
	xresettitle();
	xhints();
	/* Only the hidden sizing bypasses the window manager. */
	hidden.override_redirect = False;
	XChangeWindowAttributes(xw.dpy, xw.win, CWOverrideRedirect, &hidden);
	XMapWindow(xw.dpy, xw.win);
	XSync(xw.dpy, False);

	clock_gettime(CLOCK_MONOTONIC, &xsel.tclick1);
	clock_gettime(CLOCK_MONOTONIC, &xsel.tclick2);
	xsel.primary = NULL;
	xsel.clipboard = NULL;
	xsel.xtarget = XInternAtom(xw.dpy, "UTF8_STRING", 0);
	if (xsel.xtarget == None)
		xsel.xtarget = XA_STRING;
	return ptyfd;
}

/* Left/right/up/down arms; high bits mark heavy strokes, or paired rails at U+2550..256C. */
static const uchar linearms[128] = {
	0x03,0x33,0x0c,0xcc, [0x0c] = 0x0a,0x2a,0x8a,0xaa,
	0x09,0x19,0x89,0x99,0x06,0x26,0x46,0x66, /* ┐┑┒┓└┕┖┗ */
	0x05,0x15,0x45,0x55,0x0e,0x2e,0x4e,0x8e, /* ┘┙┚┛├┝┞┟ */
	0xce,0x6e,0xae,0xee,0x0d,0x1d,0x4d,0x8d, /* ┠┡┢┣┤┥┦┧ */
	0xcd,0x5d,0x9d,0xdd,0x0b,0x1b,0x2b,0x3b, /* ┨┩┪┫┬┭┮┯ */
	0x8b,0x9b,0xab,0xbb,0x07,0x17,0x27,0x37, /* ┰┱┲┳┴┵┶┷ */
	0x47,0x57,0x67,0x77,0x0f,0x1f,0x2f,0x3f, /* ┸┹┺┻┼┽┾┿ */
	0x4f,0x8f,0xcf,0x5f,0x6f,0x9f,0xaf,0x7f, /* ╀╁╂╃╄╅╆╇ */
	0xbf,0xdf,0xef,0xff,
	[0x50] = 0x33,0xcc,0x2a,0x8a,0xaa,0x19,0x89,0x99, /* ═║╒╓╔╕╖╗ */
	0x26,0x46,0x66,0x15,0x45,0x55,0x2e,0xce, /* ╘╙╚╛╜╝╞╟ */
	0xee,0x1d,0xcd,0xdd,0x3b,0x8b,0xbb,0x37, /* ╠╡╢╣╤╥╦╧ */
	0x47,0x77,0x3f,0xcf,0xff, /* ╨╩╪╫╬ */
	[0x74] = 0x01,0x04,0x02,0x08,
	0x11,0x44,0x22,0x88,0x23,0x8c,0x13,0x4c, /* ╸╹╺╻╼╽╾╿ */
};

static int
iscellshape(Rune u)
{
	return (BETWEEN(u, 0x2500, 0x257f) && linearms[u-0x2500]) ||
	       BETWEEN(u, 0x256d, 0x2570) || BETWEEN(u, 0x2580, 0x259f);
}

int
xmakeglyphfontspecs(XftGlyphFontSpec *specs, const Glyph *glyphs, int len, int x, int y)
{
	float winx = win.ox + x * win.cw, winy = win.oy + y * win.ch, xp, yp;
	float texty = winy + win.textdy;
	ushort mode, prevmode = USHRT_MAX;
	Font *font = &dc.font;
	int frcflags = FRC_NORMAL;
	float runewidth = win.cw;
	Rune rune;
	FT_UInt glyphidx;
	FcResult fcres;
	FcPattern *fcpattern, *fontpattern;
	FcFontSet *fcsets[] = { NULL };
	FcCharSet *fccharset;
	int i, f, numspecs = 0;

	for (i = 0, xp = winx, yp = texty + font->ascent; i < len; ++i) {
		/* Fetch rune and mode for current glyph. */
		rune = glyphs[i].u;
		mode = glyphs[i].mode;

		/* Skip dummy wide-character spacing. */
		if (mode & ATTR_WDUMMY)
			continue;

		if (ISBRAILLE(rune)) paint.braille[y] = 1;
		if (iscellshape(rune) || (ISBRAILLE(rune) && tbrailleneighbor(x+i, y))) {
			specs[numspecs++] = (XftGlyphFontSpec){NULL, rune, xp, winy};
			xp += win.cw * ((mode & ATTR_WIDE) ? 2 : 1);
			continue;
		}
		/* Determine font for glyph if different from previous glyph. */
		if (prevmode != mode) {
			prevmode = mode;
			font = &dc.font;
			frcflags = FRC_NORMAL;
			runewidth = win.cw * ((mode & ATTR_WIDE) ? 2.0f : 1.0f);
			if ((mode & ATTR_ITALIC) && (mode & ATTR_BOLD)) {
				font = &dc.ibfont;
				frcflags = FRC_ITALICBOLD;
			} else if (mode & ATTR_ITALIC) {
				font = &dc.ifont;
				frcflags = FRC_ITALIC;
			} else if (mode & ATTR_BOLD) {
				font = &dc.bfont;
				frcflags = FRC_BOLD;
			}
			if (!font->match) xloadvariant(font, mode);
			yp = texty + font->ascent;
		}

		/* Lookup character index with default font. */
		glyphidx = XftCharIndex(xw.dpy, font->match, rune);
		if (glyphidx) {
			specs[numspecs].font = font->match;
			specs[numspecs].glyph = glyphidx;
			specs[numspecs].x = (short)xp;
			specs[numspecs].y = (short)yp;
			xp += runewidth;
			numspecs++;
			continue;
		}

		/* Fallback on font cache, search the font cache for match. */
		for (f = 0; f < frclen; f++) {
			glyphidx = XftCharIndex(xw.dpy, frc[f].font, rune);
			/* Everything correct. */
			if (glyphidx && frc[f].flags == frcflags)
				break;
			/* We got a default font for a not found glyph. */
			if (!glyphidx && frc[f].flags == frcflags
					&& frc[f].unicodep == rune) {
				break;
			}
		}

		/* Nothing was found. Use fontconfig to find matching font. */
		if (f >= frclen) {
			if (!font->set)
				font->set = FcFontSort(0, font->pattern,
				                       1, 0, &fcres);
			fcsets[0] = font->set;

			/*
			 * Nothing was found in the cache. Now use
			 * some dozen of Fontconfig calls to get the
			 * font for one single character.
			 *
			 * Xft and fontconfig are design failures.
			 */
			fcpattern = FcPatternDuplicate(font->pattern);
			fccharset = FcCharSetCreate();

			FcCharSetAddChar(fccharset, rune);
			FcPatternAddCharSet(fcpattern, FC_CHARSET,
					fccharset);
			FcPatternAddBool(fcpattern, FC_SCALABLE, 1);

			FcConfigSubstitute(0, fcpattern,
					FcMatchPattern);
			FcDefaultSubstitute(fcpattern);

			fontpattern = FcFontSetMatch(0, fcsets, 1,
					fcpattern, &fcres);

			/* Allocate memory for the new cache entry. */
			if (frclen >= frccap) {
				frccap += 16;
				frc = xrealloc(frc, frccap * sizeof(Fontcache));
			}

			frc[frclen].font = XftFontOpenPattern(xw.dpy,
					fontpattern);
			if (!frc[frclen].font)
				die("XftFontOpenPattern failed seeking fallback font: %s\n",
					strerror(errno));
			frc[frclen].flags = frcflags;
			frc[frclen].unicodep = rune;

			glyphidx = XftCharIndex(xw.dpy, frc[frclen].font, rune);

			f = frclen;
			frclen++;

			FcPatternDestroy(fcpattern);
			FcCharSetDestroy(fccharset);
		}

		specs[numspecs].font = frc[f].font;
		specs[numspecs].glyph = glyphidx;
		specs[numspecs].x = (short)xp;
		specs[numspecs].y = (short)yp;
		xp += runewidth;
		numspecs++;
	}

	return numspecs;
}

/* Compose paired rails one axis at a time. End each rail at the matching
 * corner of a perpendicular pair; a lone single branch stops at the near rail. */
static int
doublerails(XRectangle *rects, int arms, int x, int y, int w, int h, int t)
{
	/* Leave a margin outside both rails, even for a bold 7px cell. */
	int gap = MAX(1, MIN(t, MIN(w,h)-2*t-2));
	int offset[] = {-(t+gap+1)/2, 0, (t+gap)/2};
	int n = 0;
	for (int axis = 0; axis < 2; ++axis) {
		int along = axis ? h : w, across = axis ? w : h;
		int sides = arms & 3, paired = (arms >> 4) & 3, cross = (arms >> 6) & 3;
		int mid = (along-t+1)/2, center = (across-t+1)/2;
		for (int rail = -1; sides && rail <= 1; ++rail) {
			if ((rail != 0) != (paired != 0)) continue;
			for (int side = 1; side <= 2; side *= 2) {
				if (!(sides & side)) continue;
				int endrail = 0, near = side == 1 ? -1 : 1;
				if (rail && cross)
					endrail = (cross & (rail < 0 ? 1 : 2)) ? near : -near;
				else if (cross && sides != 3)
					endrail = cross == 3 ? near : -near;
				int join = mid + offset[endrail+1];
				int a = side == 1 ? 0 : join, b = center + offset[rail+1];
				int length = side == 1 ? join+t : along-join;
				rects[n++] = axis ? (XRectangle){x+b,y+a,t,length} : (XRectangle){x+a,y+b,length,t};
			}
		}
		arms = ((arms & 0x33) << 2) | ((arms & 0xcc) >> 2);
	}
	return n;
}

/* Return the ink of one cell; Braille and double crossings need at most eight rectangles. */
static int
cellrects(XRectangle *rects, Rune u, int x, int y, int w, int h, int stem)
{
	static const uchar bits[2][4] = {{1,2,4,64},{8,16,32,128}};
	/* U+2596..259F quadrants on the same 2x4 grid as Braille. */
	static const uchar quadrants[] = {0x44,0xa0,0x03,0xe7,0xa3,0x5f,0xbb,0x18,0x5c,0xfc};
	int n = 0;
	if (u < 0x2580) {
		int arms = linearms[u-0x2500], heavy = arms >> 4;
		if (BETWEEN(u,0x2550,0x256c)) {
			int size = MIN(w,h);
			if (size >= 3) return doublerails(rects, arms, x,y,w,h, stem);
			heavy = 0; /* Not enough pixels for a gap: draw a single stroke. */
		}
		for (int weight = 1; weight <= 2; ++weight) {
			int a = weight == 1 ? arms & ~heavy : heavy;
			int t = MIN(MIN(w,h), weight * stem);
			int l = (w-t+1)/2, b = (h-t+1)/2;
			if (a & 3) {
				int start = a & 1 ? 0 : l;
				rects[n++] = (XRectangle){x+start, y+b, (a & 2 ? w : l+t)-start, t};
			}
			if (a & 12) {
				int start = a & 4 ? 0 : b;
				rects[n++] = (XRectangle){x+l, y+start, t, (a & 8 ? h : b+t)-start};
			}
		}
		return n;
	}
	if ((ISBRAILLE(u) && u != 0x28ff) || BETWEEN(u,0x2596,0x259f)) {
		int mask = ISBRAILLE(u) ? u & 255 : quadrants[u-0x2596];
		for (int c = 0; c < 2; ++c)
			for (int r = 0; r < 4; ++r)
				if (mask & bits[c][r])
					rects[n++] = (XRectangle){x+c*w/2, y+r*h/4,
					            (c+1)*w/2-c*w/2, (r+1)*h/4-r*h/4};
		return n;
	}
	int left = 0, right = w, top = 0, bottom = h;
	if (BETWEEN(u,0x2581,0x2588)) top = ((0x2588-u)*h+3)/8;
	else if (u == 0x2580) bottom = h/2;
	else if (u == 0x2594) bottom = (h+3)/8;
	else if (BETWEEN(u,0x2589,0x258f)) right = ((0x2590-u)*w+3)/8;
	else if (u == 0x2590) left = w/2;
	else if (u == 0x2595) left = (7*w+3)/8;
	rects[0] = (XRectangle){x+left, y+top, right-left, bottom-top};
	return 1;
}

/* One quarter-ring with tangent ends; mirror it about the straight strokes. */
static int
cornerpoints(XPoint *p, Rune u, int x, int y, int w, int h, int t)
{
	static const int arc[] = {0,8,29,62,100}; /* quarter circle at 22.5-degree steps */
	int l = (w-t+1)/2, b = (h-t+1)/2;
	int dx = u == 0x256d || u == 0x2570 ? 1 : -1, dy = u <= 0x256e ? 1 : -1;
	int endx = dx > 0 ? w-l : l+t, endy = dy > 0 ? h-b : b+t;
	int r = MAX(t, MIN(endx,endy)-1), n = 0;
	p[n++] = (XPoint){0,endy};
	for (int i = 0; i < 5; ++i)
		p[n++] = (XPoint){(r*arc[i]+50)/100, (r*arc[4-i]+50)/100};
	p[n++] = (XPoint){endx,0};
	p[n++] = (XPoint){endx,t};
	for (int i = 4; i >= 0; --i)
		p[n++] = (XPoint){t+((r-t)*arc[i]+50)/100, t+((r-t)*arc[4-i]+50)/100};
	p[n++] = (XPoint){t,endy};
	for (int i = 0; i < n; ++i) {
		p[i].x = x+l+(dx < 0 ? t : 0)+dx*p[i].x;
		p[i].y = y+b+(dy < 0 ? t : 0)+dy*p[i].y;
	}
	return n;
}

/* Fill adjacent equal shades with one mix of the resolved text colors. */
static int
xdrawshade(const XftGlyphFontSpec *s, int len, Color *fg, Color *bg, int w, int h)
{
	int n = 1, a = s->glyph - 0x2590, b = 4-a;
	XRenderColor c = {
		(a*fg->color.red   + b*bg->color.red   + 2)/4,
		(a*fg->color.green + b*bg->color.green + 2)/4,
		(a*fg->color.blue  + b*bg->color.blue  + 2)/4, 0xffff
	};
	Color shade;
	while (n < len && s[n].glyph == s->glyph) ++n;
	if (XftColorAllocValue(xw.dpy, xw.vis, xw.cmap, &c, &shade)) {
		XftDrawRect(xw.draw, &shade, s->x, s->y, n*w, h);
		XftColorFree(xw.dpy, xw.vis, xw.cmap, &shade);
	}
	return n;
}

/* Shapes never extend outside their cells. */
static void
xdrawshapes(InkRun *run)
{
	const XftGlyphFontSpec *specs = run->specs;
	int len = run->len, w = run->width / len, h = win.ch;
	int size = MIN(w,h), stem = MAX(1,(size+4)/8);
	XRectangle rects[128];
	if (boxdraw_bold && (run->mode & ATTR_BOLD) && size >= 7)
		stem = MAX(stem+1, (3*stem+1)/2);
	XSetForeground(xw.dpy, dc.gc, run->fg.pixel);
	while (len) {
		int n = 0;
		do {
			int used = 1;
			if (BETWEEN(specs->glyph,0x2591,0x2593)) {
				used = xdrawshade(specs, len, &run->fg, &run->bg, w, h);
			} else if (BETWEEN(specs->glyph,0x256d,0x2570)) {
				XPoint points[14];
				int count = cornerpoints(points, specs->glyph, specs->x, specs->y, w, h, stem);
				XFillPolygon(xw.dpy, xw.buf, dc.gc, points, count, Nonconvex, CoordModeOrigin);
			} else {
				n += cellrects(rects+n, specs->glyph, specs->x, specs->y, w, h, stem);
			}
			specs += used;
			len -= used;
		} while (len && n <= (int)LEN(rects)-8);
		if (n) XFillRectangles(xw.dpy, xw.buf, dc.gc, rects, n);
	}
}

/* One period of the wave, dots or dashes, reused across colors and spans. */
static Pixmap
underlinestipple(int style, int t)
{
	static Pixmap masks[3];
	static int scale;
	if (scale != t) {
		for (int i = 0; i < LEN(masks); ++i) {
			if (masks[i]) XFreePixmap(xw.dpy, masks[i]);
			masks[i] = None;
		}
		scale = t;
	}
	Pixmap *mask = &masks[style-3];
	if (*mask) return *mask;
	int w = (style == 3 ? 8 : style == 4 ? 3 : 5) * t;
	int h = style == 3 ? 3*t : t, stride = DIVCEIL(w,8);
	uchar *bits = xmalloc((size_t)stride*h);
	memset(bits, 0, (size_t)stride*h);
	for (int x = 0; x < w; ++x) {
		int top = 0;
		if (style == 3) top = lround(t * (1 - cos(6.283185307179586*x/w)));
		else if (x >= (style == 4 ? t : 3*t)) break;
		for (int y = top; y < top+t; ++y) bits[y*stride + x/8] |= 1 << (x%8);
	}
	*mask = XCreateBitmapFromData(xw.dpy, xw.win, (char *)bits, w, h);
	free(bits);
	return *mask;
}

static void
xunderline(int style, Color *ink, int x, int y, int width)
{
	int size = MIN(dc.font.height, win.ch);
	int t = MAX(1, (size+8)/20);
	if (size < 3 && style <= 3) style = 1;
	int h = style == 2 || style == 3 ? 3*t : t;
	/* Place the ink in the natural font box, then clip its position to the cell. */
	int pos = dc.font.height-h;
	if (style != 3) pos = MIN(pos, dc.font.ascent+1-h/2);
	int top = y + MAX(0, MIN(win.textdy+pos, win.ch-h));
	if (style == 1) {
		XftDrawRect(xw.draw, ink, x, top, width, t);
		return;
	}
	if (style == 2) {
		XftDrawRect(xw.draw, ink, x, top, width, t);
		XftDrawRect(xw.draw, ink, x, top+2*t, width, t);
		return;
	}
	/* Anchor the pattern to the grid, not to the current draw run. */
	XGCValues gc = {.foreground=ink->pixel, .fill_style=FillStippled,
	    .stipple=underlinestipple(style,t), .ts_x_origin=win.ox, .ts_y_origin=top};
	XChangeGC(xw.dpy, dc.gc, GCForeground|GCFillStyle|GCStipple|GCTileStipXOrigin|GCTileStipYOrigin, &gc);
	XFillRectangle(xw.dpy, xw.buf, dc.gc, x, top, width, h);
	XSetFillStyle(xw.dpy, dc.gc, FillSolid);
}

static XRenderColor
xrgb(uint32_t c)
{
	return (XRenderColor){TRUERED(c), TRUEGREEN(c), TRUEBLUE(c), 0xffff};
}

/* Resolve a source color before SGR 7/selection swaps the two roles.
 * A cursor contrast check needs only its RGB, not an allocated Xft color. */
static XRenderColor
cellcolor(Glyph g, int fore, Color *out)
{
	uint32_t c = fore ? g.fg : g.bg;
	int invert = IS_SET(MODE_REVERSE), faint = fore && (g.mode & ATTR_BOLD_FAINT) == ATTR_FAINT;
	if (invert && c == (fore ? defaultfg : defaultbg)) {
		c = fore ? defaultbg : defaultfg;
		invert = 0;
	}
	XRenderColor v = IS_TRUECOL(c) ? xrgb(c) : dc.col[c].color;
	if (invert) { v.red = ~v.red; v.green = ~v.green; v.blue = ~v.blue; }
	if (faint) { v.red /= 2; v.green /= 2; v.blue /= 2; }
	if (out) {
		if (!invert && !faint && !IS_TRUECOL(c)) *out = dc.col[c];
		else if (!XftColorAllocValue(xw.dpy, xw.vis, xw.cmap, &v, out))
			*out = dc.col[fore ? defaultfg : defaultbg];
	}
	return v;
}

static int
glyphhidden(Glyph g)
{
	return g.mode & ATTR_INVISIBLE || (g.mode & ATTR_BLINK && win.mode & MODE_BLINK);
}

static void
xfillrun(InkRun *run, const XftGlyphFontSpec *specs, Glyph base, int len, int x, int y, Color fg, Color bg)
{
	int charlen = len * ((base.mode & ATTR_WIDE) ? 2 : 1);
	int winx = win.ox + x * win.cw, winy = win.oy + y * win.ch,
	    width = charlen * win.cw;

	/* Intelligent cleaning up of the borders. */
	if (x == 0) {
		xclear(0, (y == 0)? 0 : winy, win.ox,
			(winy + win.ch >= win.oy + win.th)? win.bufh : winy + win.ch);
	}
	if (winx + width >= win.ox + win.tw) {
		xclear(winx + width, (y == 0)? 0 : winy, win.bufw,
			((winy + win.ch >= win.oy + win.th)? win.bufh : (winy + win.ch)));
	}
	if (y == 0)
		xclear(winx, 0, winx + width, win.oy);
	if (winy + win.ch >= win.oy + win.th)
		xclear(winx, winy + win.ch, winx + width, win.bufh);

	/* Clean up the region we want to draw to. */
	XftDrawRect(xw.draw, &bg, winx, winy, width, win.ch);

	*run = (InkRun){specs, fg, bg, winx, width, glyphhidden(base) ? 0 : len,
	                base.mode & (ATTR_ULMASK|ATTR_STRUCK), base.ul};
	if (len && !specs[0].font) run->mode |= base.mode & ATTR_BOLD;
}

/* Paint cache only; selection and SGR 7 must remain distinguishable. */
enum { PAINT_SELECTED = 1 << 15 };

static void
paintcolors(Glyph g, Color *fg, Color *bg)
{
	int sel = !!(g.mode & PAINT_SELECTED);
	int reverse = !!(g.mode & ATTR_REVERSE) ^ sel;
	cellcolor(g, 1, reverse ? bg : fg);
	cellcolor(g, 0, reverse ? fg : bg);
	if (sel && fg->pixel == bg->pixel) {
		int invert = IS_SET(MODE_REVERSE);
		*fg = dc.col[invert ? defaultfg : defaultbg];
		*bg = dc.col[invert ? defaultbg : defaultfg];
	}
}

static void
xdrawbackground(InkRun *run, const XftGlyphFontSpec *specs, Glyph g, int len, int x, int y)
{
	Color fg, bg;
	paintcolors(g, &fg, &bg);
	xfillrun(run, specs, g, len, x, y, fg, bg);
}

static void
xdrawink(InkRun *run, int winy)
{
	int len = run->len, winx = run->x, width = run->width;
	Color *fg = &run->fg;
	if (!len) return;
	if (!run->specs[0].font)
		xdrawshapes(run);
	else
		XftDrawGlyphFontSpec(xw.draw, fg, run->specs, len);

	/* Render underline and strikethrough. */
	int style = (run->mode & ATTR_ULMASK) / ATTR_UNDERLINE;
	if (style) {
		Color rgb, *ink = fg;
		if (run->ul) {
			uint32_t c = run->ul - 1;
			if (IS_TRUECOL(c)) {
				XRenderColor v = xrgb(c);
				if (XftColorAllocValue(xw.dpy, xw.vis, xw.cmap, &v, &rgb)) ink = &rgb;
			} else ink = &dc.col[c];
		}
		xunderline(style, ink, winx, winy, width);
		if (ink == &rgb) XftColorFree(xw.dpy, xw.vis, xw.cmap, &rgb);
	}

	if (run->mode & ATTR_STRUCK) {
		int t = MAX(1, MIN(win.ch, (int)(usedfontsize / 20 + .5)));
		int top = win.textdy + 2 * dc.font.ascent / 3 - t / 2;
		LIMIT(top, 0, win.ch-t);
		XftDrawRect(xw.draw, fg, winx, winy + top, width, t);
	}
}

/* Clip once to the dirty span, not to the boundaries between styles. */
static void
xdrawforeground(InkRun *runs, int n, int x1, int x2, int y)
{
	int winy = win.oy + win.ch*y;
	XRectangle r = {0, 0, (x2-x1)*win.cw, win.ch};
	XftDrawSetClipRectangles(xw.draw, win.ox + x1*win.cw, winy, &r, 1);
	for (int i = 0; i < n; ++i) {
		InkRun *a = &runs[i];
		/* Xft combines overlapping masks within a glyph request. Don't split
		 * identical text ink just because the background or SGR changed. */
		while (i+1 < n && a->len && a->specs[0].font) {
			InkRun *b = &runs[i+1];
			if (!b->len || !b->specs[0].font || a->mode != b->mode ||
			    a->ul != b->ul || memcmp(&a->fg.color, &b->fg.color, sizeof a->fg.color))
				break;
			a->len += b->len;
			a->width += b->width;
			++i;
		}
		xdrawink(a, winy);
	}
	XftDrawSetClip(xw.draw, NULL);
}

static double
linear(ushort component)
{
	double s = (component >> 8) / 255.;
	return s <= 0.04045 ? s / 12.92 : pow((s + 0.055) / 1.055, 2.4);
}

/* Relative sRGB luminance plus the contrast ratio's common offset. */
static double
light(XRenderColor c)
{
	return .05 + .2126*linear(c.red) + .7152*linear(c.green) + .0722*linear(c.blue);
}

static Color
cursorcontrast(Color preferred, Color alternate, double against, double ratio)
{
	double a = light(preferred.color);
	if (MAX(a, against) >= ratio * MIN(a, against)) return preferred;
	a = light(alternate.color);
	if (MAX(a, against) >= ratio * MIN(a, against)) return alternate;
	/* Even if the whole palette was redefined, black or white reaches 4.5:1. */
	if (against/.05 >= 1.05/against)
		return (Color){BlackPixel(xw.dpy, xw.scr), {0,0,0,0xffff}};
	return (Color){WhitePixel(xw.dpy, xw.scr), {0xffff,0xffff,0xffff,0xffff}};
}

/* Both inputs are overlays. Borrow the cached row and invalidate it so the
 * regular text renderer restores it on the next frame, even after a cancel. */
static void
xdrawpreview(int cx, int cy, Glyph g, const wchar_t *s, int n, int caret)
{
	int cols = paint.cols, start = 0, end = 0, width = 0;
	/* Slide the view only until the caret fits, then clip at whole glyphs. */
	while (end < n) {
		int w = 1 + (wcwidth(s[end]) == 2);
		if (end > caret && width+w > cols) break;
		width += w;
		++end;
		while (width > cols) {
			width -= 1 + (wcwidth(s[start]) == 2);
			++start;
		}
	}
	int left = MIN(cx, cols-width), x = left;
	Line row = paint.cells + (size_t)cy * cols;
	g.mode = (g.mode & ATTR_REVERSE) | ATTR_UNDERLINE;
	g.ul = 0;
	for (int i = start; i < end; ++i) {
		row[x] = g;
		row[x].u = s[i];
		if (i == caret) row[x].mode ^= ATTR_REVERSE;
		if (wcwidth(s[i]) == 2) {
			row[x++].mode |= ATTR_WIDE;
			row[x] = (Glyph){.mode = ATTR_WDUMMY};
		}
		++x;
	}
	xdrawspan(row, left, cy, x, 0);
	paint.cursorrow = cy;
	paint.safe[cy] = 0;
}

void
xdrawcursor(int cx, int cy, Glyph g, int moved)
{
	int x = win.ox + cx * win.cw, y = win.oy + cy * win.ch;

	if (hex.label[0]) {
		wchar_t label[sizeof hex.label];
		int len = mbstowcs(label, hex.label, LEN(label)); /* ASCII */
		xdrawpreview(cx, cy, g, label, len, len);
		return;
	}
	if (preedit.len && IS_SET(MODE_FOCUSED)) {
		xdrawpreview(cx, cy, g, preedit.text, preedit.len, preedit.caret);
		return;
	}
	if (IS_SET(MODE_HIDE))
		return;
	if (blink.interval && IS_SET(MODE_FOCUSED) &&
	    (win.cursor <= 1 || win.cursor == 3 || win.cursor == 5)) {
		blink.cursor = 1;
		if (moved) {
			blink.cursoroff = 0;
			if (!blink.text) blink.due = 0;
		}
		if (blink.cursoroff) return;
	}

	int sel = selected(cx, cy);
	/* U+2588 paints every pixel in the cell with its foreground. */
	int solid = g.u == 0x2588 && !glyphhidden(g);
	double under;
	if (sel) {
		Color fg, bg;
		g.mode |= PAINT_SELECTED;
		paintcolors(g, &fg, &bg);
		under = light(solid ? fg.color : bg.color);
	} else {
		under = light(cellcolor(g, !!(g.mode & ATTR_REVERSE) ^ solid, NULL));
	}
	Color preferred = dc.col[sel ? defaultrcs : defaultcs];
	Color text = dc.col[sel ? defaultfg : defaultbg];
	Color drawcol = cursorcontrast(preferred, text, under, 3.0);

	/* The cursor is an overlay, not part of the cached text. A viewport
	 * change may reveal an identical cell without another cursor draw. */
	paint.cursorrow = cy;
	paint.cells[(size_t)cy * paint.cols + cx].u = UINT32_MAX;
	/* draw the new one */
	if (IS_SET(MODE_FOCUSED)) {
		switch (win.cursor) {
		case 7: /* st extension */
			g.u = 0x2603; /* snowman (U+2603) */
			/* FALLTHROUGH */
		case 0: /* Blinking Block */
		case 1: /* Blinking Block (Default) */
		case 2: { /* Steady Block */
			if (solid && win.cursor != 7) {
				XftDrawRect(xw.draw, &drawcol, x, y,
				            win.cw * (1 + !!(g.mode & ATTR_WIDE)), win.ch);
				break;
			}
			XftGlyphFontSpec spec;
			InkRun run;
			int n = xmakeglyphfontspecs(&spec, &g, 1, cx, cy);
			text = cursorcontrast(text, preferred, light(drawcol.color), 4.5);
			xfillrun(&run, &spec, g, n, cx, cy, text, drawcol);
			xdrawforeground(&run, 1, cx, cx+1+!!(g.mode & ATTR_WIDE), cy);
			break;
		}
		case 3: /* Blinking Underline */
		case 4: /* Steady Underline */
			XftDrawRect(xw.draw, &drawcol, x, y + win.ch - cursorthickness,
					win.cw, cursorthickness);
			break;
		case 5: /* Blinking bar */
		case 6: /* Steady bar */
			XftDrawRect(xw.draw, &drawcol, x, y, cursorthickness, win.ch);
			break;
		}
	} else {
		XftDrawRect(xw.draw, &drawcol, x, y, win.cw - 1, 1);
		XftDrawRect(xw.draw, &drawcol, x, y, 1, win.ch - 1);
		XftDrawRect(xw.draw, &drawcol, x + win.cw - 1, y, 1, win.ch - 1);
		XftDrawRect(xw.draw, &drawcol, x, y + win.ch - 1, win.cw, 1);
	}
}

void
xsetenv(void)
{
	char buf[sizeof(long) * 8 + 1];

	snprintf(buf, sizeof(buf), "%lu", xw.win);
	setenv("WINDOWID", buf, 1);
}

void
xreportpixels(int cell)
{
	char buf[40];
	int len = snprintf(buf, sizeof buf, "\033[%d;%d;%dt", cell ? 6 : 4,
	                   cell ? win.ch : win.th, cell ? win.cw : win.tw);
	ttywrite(buf, len, 0);
}

static struct {
	XTextProperty name[2];
	int mask;
} titles[10];
static int ntitles;

static void
freetitle(int i)
{
	XFree(titles[i].name[0].value);
	XFree(titles[i].name[1].value);
}

void
xresettitle(void)
{
	while (ntitles)
		freetitle(--ntitles);
	xsettitle(NULL);
}

void
xstacktitle(int push, int which)
{
	Atom utf8[] = { xw.netwmiconname, xw.netwmname };
	Atom legacy[] = { XA_WM_ICON_NAME, XA_WM_NAME };
	int mask = which ? which : 3;

	if (push) {
		if (ntitles == LEN(titles)) {
			freetitle(0);
			--ntitles;
			memmove(titles, titles + 1, ntitles * sizeof *titles);
		}
		memset(&titles[ntitles], 0, sizeof *titles);
		titles[ntitles].mask = mask;
		for (int i = 0; i < 2; ++i)
			if (mask & (1 << i))
				XGetTextProperty(xw.dpy, xw.win, &titles[ntitles].name[i], utf8[i]);
		++ntitles;
	} else if (ntitles) {
		--ntitles;
		for (int i = 0; i < 2; ++i) {
			XTextProperty *p = &titles[ntitles].name[i];
			if (mask & titles[ntitles].mask & (1 << i)) {
				if (p->value) {
					XSetTextProperty(xw.dpy, xw.win, p, utf8[i]);
					XSetTextProperty(xw.dpy, xw.win, p, legacy[i]);
				} else {
					XDeleteProperty(xw.dpy, xw.win, utf8[i]);
					XDeleteProperty(xw.dpy, xw.win, legacy[i]);
				}
			}
		}
		freetitle(ntitles);
	}
}

void
xseticontitle(char *p)
{
	XTextProperty prop;
	DEFAULT(p, opt_title);

	if (p[0] == '\0')
		p = opt_title;

	if (Xutf8TextListToTextProperty(xw.dpy, &p, 1, XUTF8StringStyle,
	                                &prop) != Success)
		return;
	XSetWMIconName(xw.dpy, xw.win, &prop);
	XSetTextProperty(xw.dpy, xw.win, &prop, xw.netwmiconname);
	XFree(prop.value);
}

void
xsettitle(char *p)
{
	XTextProperty prop;
	DEFAULT(p, opt_title);

	if (p[0] == '\0')
		p = opt_title;

	if (Xutf8TextListToTextProperty(xw.dpy, &p, 1, XUTF8StringStyle,
	                                &prop) != Success)
		return;
	XSetWMName(xw.dpy, xw.win, &prop);
	XSetTextProperty(xw.dpy, xw.win, &prop, xw.netwmname);
	XFree(prop.value);
}

/* Scrolls preserve the relative order of surviving rows. Copy upward
 * runs top to bottom and downward runs bottom to top so every source
 * still contains the last frame, including for overlapping VT regions. */
static void
copyrows(const int *dirty, int rows, int step)
{
	for (int y = step > 0 ? 0 : rows-1; BETWEEN(y, 0, rows-1);) {
		int first = y, src = dirty[y]-2;
		y += step;
		if (src < 0 || (src-first)*step <= 0) continue;
		while (BETWEEN(y, 0, rows-1) && dirty[y] >= 2 && dirty[y]-2-y == src-first)
			y += step;
		int top = MIN(first,y-step), n = (y-first)*step;
		XCopyArea(xw.dpy, xw.buf, xw.buf, dc.gc, win.ox,
		          win.oy + (top+src-first)*win.ch, win.tw, n*win.ch,
		          win.ox, win.oy + top*win.ch);
		memset(paint.safe+top, 0, n);
		memset(paint.braille+top, 0, n);
	}
}

int
xstartdraw(int *dirty, int rows)
{
	if (!IS_SET(MODE_VISIBLE)) return 0;
	/* Restore the old overlay with its row's text, including neighboring ink. */
	if (paint.cursorrow >= 0 && !dirty[paint.cursorrow]) dirty[paint.cursorrow] = 1;
	paint.cursorrow = -1;
	int n = 0, moved = 0, prev = 0;
	for (int y = 0; y < rows; ++y) {
		/* Re-evaluate old Braille at vertical edits and blit boundaries. */
		int d = dirty[y];
		if (d >= 2 ? paint.braille[d-2] :
		    (paint.braille[y] && (prev || (y+1 < rows && dirty[y+1]))))
			dirty[y] = 1;
		prev = d;
		n += dirty[y] == 1;
		moved |= dirty[y] >= 2;
	}
	if (moved) {
		copyrows(dirty, rows, 1);
		copyrows(dirty, rows, -1);
	}
	/* During a resize or full-screen repaint, populating and comparing
	 * a snapshot costs more than the local edits it might eliminate. */
	paint.bulk = n > rows/2;
	return 1;
}

static void
xdrawspan(Line line, int x1, int y1, int x2, int raw)
{
	int i, x, ox, numspecs, nruns = 0;
	Glyph base, new;
	XftGlyphFontSpec *specs = xw.specbuf;

	numspecs = xmakeglyphfontspecs(specs, &line[x1], x2 - x1, x1, y1);
	i = ox = 0;
	for (x = x1; x < x2 && i < numspecs; x++) {
		new = line[x];
		if (new.mode & ATTR_WDUMMY)
			continue;
		if (raw && selected(x,y1)) new.mode |= PAINT_SELECTED;
		if (i > 0 && (ATTRCMP(base, new) || (specs[0].font == NULL) != (specs[i].font == NULL))) {
			xdrawbackground(&paint.runs[nruns++], specs, base, i, ox, y1);
			specs += i;
			numspecs -= i;
			i = 0;
		}
		if (i == 0) {
			ox = x;
			base = new;
		}
		i++;
	}
	if (i > 0)
		xdrawbackground(&paint.runs[nruns++], specs, base, i, ox, y1);
	xdrawforeground(paint.runs, nruns, x1, x2, y1);
}

/* Never split a dirty span where old or new ink may cross the cut.
 * Common monospace glyphs reach at most one cell
 * beyond their origin; keep the original whole-row renderer for others. */
enum { LEFT_INK = 1, RIGHT_INK = 2, FULL_ROW = 4, CHANGED = 8 };

static int
cellink(Glyph g)
{
	if (g.mode & (ATTR_BOLD|ATTR_ITALIC|ATTR_WIDE|ATTR_WDUMMY|ATTR_BLINK)) return FULL_ROW;
	if (iscellshape(g.u)) return 0; /* rectangles never overhang their cell */
	if (!BETWEEN(g.u, 32, 126)) return FULL_ROW;
	int i = g.u - 32;
	if (!paint.ink[i]) {
		FT_UInt idx = XftCharIndex(xw.dpy, dc.font.match, g.u);
		int reach = FULL_ROW;
		if (idx) {
			XGlyphInfo ext;
			XftGlyphExtents(xw.dpy, dc.font.match, &idx, 1, &ext);
			int l = -ext.x, r = l + ext.width;
			if (l >= -win.cw && r <= 2*win.cw)
				reach = (l < 0 ? LEFT_INK : 0) | (r > win.cw ? RIGHT_INK : 0);
		}
		paint.ink[i] = reach+1;
	}
	return paint.ink[i]-1;
}

void
xdrawline(Line line, int y)
{
	Line old = paint.cells + (size_t)y * paint.cols;
	int valid = paint.safe[y], first = paint.cols, last = -1;
	paint.braille[y] = 0;
	if (paint.bulk) goto whole;
	for (int x = 0; x < paint.cols; ++x) {
		Glyph g = line[x];
		if (selected(x,y)) g.mode |= PAINT_SELECTED;
		int dirty = !valid || old[x].u != g.u || ATTRCMP(old[x], g);
		int ink = cellink(g);
		if (ink == FULL_ROW) goto whole;
		/* UINT32_MAX marks cursor damage, not a glyph. Its overlay is
		 * clipped to the cursor cell; the old text may still overhang. */
		if (dirty && valid) ink |= old[x].u == UINT32_MAX ? LEFT_INK|RIGHT_INK : cellink(old[x]);
		paint.changed[x] = ink | (dirty ? CHANGED : 0);
		if (!dirty) continue;
		first = MIN(first,x);
		last = x;
		old[x] = g;
	}
	paint.safe[y] = 1;
	if (!valid) {
		xdrawspan(old, 0, y, paint.cols, 0);
		return;
	}
	/* Bridge short clean gaps: another Xft clip/background/glyph request
	 * costs more than a handful of adjacent specs. */
	for (int start = first; start <= last;) {
		while (start > 0 && ((paint.changed[start] & LEFT_INK) ||
		       (paint.changed[start-1] & RIGHT_INK))) --start;
		int end = start+1, x = end;
		while (x < paint.cols && x-end < 8) {
			if ((paint.changed[x] & CHANGED) || (x == end &&
			    ((paint.changed[x-1] & RIGHT_INK) || (paint.changed[x] & LEFT_INK)))) end = x+1;
			++x;
		}
		xdrawspan(old, start, y, end, 0);
		while (x <= last && !(paint.changed[x] & CHANGED)) ++x;
		start = x;
	}
	return;
whole:
	paint.safe[y] = 0;
	xdrawspan(line, 0, y, paint.cols, 1);
}

void
xcellsize(int *cw, int *ch)
{
	*cw=win.cw;
	*ch=win.ch;
}

unsigned long
ximgupload(unsigned char *rgba, int w, int h)
{
	XRenderPictFormat *fmt = XRenderFindStandardFormat(xw.dpy,PictStandardARGB32);
	if (!fmt) return None;
	XImage *xi = XCreateImage(xw.dpy,xw.vis,32,ZPixmap,0,(char *)rgba,w,h,32,0);
	if (!xi) return None;
	Picture picture = None;
	if (xi->bits_per_pixel==32 && xi->bytes_per_line==4*w) {
		for (int i=0; i<w*h; ++i) {
			unsigned char *p=rgba+4*i;
			unsigned a=p[3], r=(p[0]*a+127)/255, g=(p[1]*a+127)/255, b=(p[2]*a+127)/255;
			if (xi->byte_order==LSBFirst) { p[0]=b; p[1]=g; p[2]=r; }
			else { p[0]=a; p[1]=r; p[2]=g; p[3]=b; }
		}
		Pixmap pm=XCreatePixmap(xw.dpy,xw.win,w,h,32);
		GC gc=XCreateGC(xw.dpy,pm,0,NULL);
		XPutImage(xw.dpy,pm,gc,xi,0,0,0,0,w,h);
		picture=XRenderCreatePicture(xw.dpy,pm,fmt,0,NULL);
		XFreeGC(xw.dpy,gc);
		XFreePixmap(xw.dpy,pm); /* picture retains the drawable */
	}
	xi->data=NULL; /* decoder owns the pixels */
	XDestroyImage(xi);
	return picture;
}

void
ximgfree(unsigned long picture)
{
	XRenderFreePicture(xw.dpy,picture);
}

/* The text pixmap is never stamped with images. Blits and transparent PNGs
 * thus both read fresh text; Expose uses only the last published composite. */
static void
compose(const Placement *p, int offset, int top, int end)
{
	for (; p; p=p->next) {
		if (p->top+offset >= paint.rows) continue;
		int x=win.ox+p->col*win.cw+p->dx, y=win.oy+(p->row+offset)*win.ch+p->dy;
		int y0=MAX(MAX(top,y),win.oy+(p->top+offset)*win.ch);
		int y1=MIN(MIN(end,y+p->dh),win.oy+(p->end+offset)*win.ch);
		y1=MIN(y1,win.oy+win.th);
		int w=MIN(p->dw,win.ox+win.tw-x);
		if (w<=0 || y0>=y1) continue;
		XTransform tr={.matrix={
			{XDoubleToFixed((double)p->w/p->dw),0,XDoubleToFixed(p->x)},
			{0,XDoubleToFixed((double)p->h/p->dh),XDoubleToFixed(p->y)},
			{0,0,XDoubleToFixed(1)}}};
		Picture src=p->image->picture;
		XRenderSetPictureTransform(xw.dpy,src,&tr);
		XRenderComposite(xw.dpy,PictOpOver,src,None,xw.dstpicture,0,y0-y,0,0,x,y0,w,y1-y0);
	}
}

void
xfinishdraw(const int *dirty, int rows, Graphics *g, int offset)
{
	static int previous_offset;
	int first=g->first+offset, end=g->end+offset;
	g->first=g->end=0;
	/* A pinned history view can change its offset without dirtying the old
	 * image rows. Recompose against the new live/history boundary. */
	if (xw.frame && previous_offset!=offset) { first=0; end=rows; }
	previous_offset=offset;
	if (!g->places && xw.frame) {
		freeframe();
		first=0; end=rows;
	} else if (g->places && !xw.frame) {
		xw.frame=XCreatePixmap(xw.dpy,xw.win,win.bufw,win.bufh,DefaultDepth(xw.dpy,xw.scr));
		xw.dstpicture=XRenderCreatePicture(xw.dpy,xw.frame,XRenderFindVisualFormat(xw.dpy,xw.vis),0,NULL);
		XCopyArea(xw.dpy,xw.buf,xw.frame,dc.gc,0,0,win.bufw,win.bufh,0,0);
		first=0; end=rows;
	}
	/* Include padding along the outer edges: glyph drawing clears it too. */
	for (int y = 0; y < rows;) {
		if (!dirty[y] && (y<first || y>=end)) {
			++y;
			continue;
		}
		int top = y ? win.oy + y * win.ch : 0;
		do ++y; while (y < rows && (dirty[y] || (y>=first && y<end)));
		int bottom = y == rows ? win.h : win.oy + y * win.ch;
		if (xw.frame) {
			XCopyArea(xw.dpy,xw.buf,xw.frame,dc.gc,0,top,win.w,bottom-top,0,top);
			compose(g->places,offset,top,bottom);
		}
		XCopyArea(xw.dpy, xw.frame ? xw.frame:xw.buf, xw.win, dc.gc, 0, top,
		          win.w, bottom - top, 0, top);
	}
	XSetForeground(xw.dpy, dc.gc,
			dc.col[IS_SET(MODE_REVERSE)?
				defaultfg : defaultbg].pixel);
	if (url.ctrl)
		linkpoll();
}

void
xximspot(int x, int y)
{
	xw.ime.col = x;
	xw.ime.row = y;
	if (xw.ime.xic == NULL)
		return;

	xw.ime.spot.x = win.ox + x * win.cw;
	xw.ime.spot.y = win.oy + (y + 1) * win.ch;

	XSetICValues(xw.ime.xic, XNPreeditAttributes, xw.ime.spotlist, NULL);
}

static void
hexcancel(void)
{
	hex.label[0] = '\0';
}

void
expose(XEvent *ev)
{
	XExposeEvent *e = &ev->xexpose;
	XCopyArea(xw.dpy, xw.frame ? xw.frame:xw.buf, xw.win, dc.gc, e->x, e->y,
	          e->width, e->height, e->x, e->y);
}

void
visibility(XEvent *ev)
{
	XVisibilityEvent *e = &ev->xvisibility;

	MODBIT(win.mode, e->state != VisibilityFullyObscured, MODE_VISIBLE);
}

void
unmap(XEvent *ev)
{
	win.mode &= ~MODE_VISIBLE;
}

void
xsetmode(int set, unsigned int flags)
{
	int mode = win.mode;
	MODBIT(win.mode, set, flags);
	if (url.ctrl && ((win.mode ^ mode) & MODE_MOUSE))
		linkpoll();
	else if ((win.mode ^ mode) & MODE_MOUSEMANY)
		linkevents(0);
	if ((win.mode & MODE_REVERSE) != (mode & MODE_REVERSE)) {
		memset(paint.safe, 0, paint.rows);
		redraw();
	}
}

int
xsetcursor(int cursor)
{
	if (!BETWEEN(cursor, 0, 7)) /* 7: st extension */
		return 1;
	if (cursor != win.cursor) blink.cursoroff = 0;
	win.cursor = cursor;
	return 0;
}

void
xresetcursor(void)
{
	xsetcursor(cursorshape);
}

void
xseturgency(int add)
{
	XWMHints *h;

	if (!(h = XGetWMHints(xw.dpy, xw.win)))
		return;

	MODBIT(h->flags, add, XUrgencyHint);
	XSetWMHints(xw.dpy, xw.win, h);
	XFree(h);
}

void
xbell(void)
{
	if (!(IS_SET(MODE_FOCUSED)))
		xseturgency(1);
	if (bellvolume)
		XkbBell(xw.dpy, xw.win, bellvolume, (Atom)NULL);
}

void
focus(XEvent *ev)
{
	XFocusChangeEvent *e = &ev->xfocus;

	if (e->mode == NotifyGrab)
		return;

	if (ev->type == FocusIn) {
		if (xw.ime.xic)
			XSetICFocus(xw.ime.xic);
		win.mode |= MODE_FOCUSED;
		linkpoll();
		xseturgency(0);
		if (IS_SET(MODE_FOCUS))
			ttywrite("\033[I", 3, 0);
	} else {
		hexcancel();
		if (xw.ime.xic)
			XUnsetICFocus(xw.ime.xic);
		win.mode &= ~MODE_FOCUSED;
		linkpoll();
		if (IS_SET(MODE_FOCUS))
			ttywrite("\033[O", 3, 0);
	}
}

int
match(uint mask, uint state)
{
	return mask == XK_ANY_MOD || mask == (state & ~ignoremod);
}

static void
mappingnotify(XEvent *ev)
{
	XRefreshKeyboardMapping(&ev->xmapping);
	kittyinvalidate();
}

static int
kittysend(XKeyEvent *e, int action, KeySym sym, const char *text, int len, int flags)
{
	char buf[64 + 8 * 64];
	size_t size = kittybufsize(len);
	if (!size) return 0;
	char *seq = size <= sizeof buf ? buf : xmalloc(size);
	int n = kittykey(e, action, sym, text, len, flags, seq, size);
	if (n > 0) {
		if (action != KEY_RELEASE)
			thistorybottom();
		ttywrite(seq, n, 1);
	}
	if (seq != buf)
		free(seq);
	return n > 0;
}

static void
hexedit(XKeyEvent *e, KeySym sym)
{
	size_t n = strlen(hex.label);
	if (sym == XK_Escape) {
		hexcancel();
	} else if (sym == XK_Return || sym == XK_KP_Enter) {
		Rune r = strtoul(hex.label+1, NULL, 16);
		if (r < 0x20 || BETWEEN(r, 0x7f, 0x9f) || BETWEEN(r, 0xd800, 0xdfff) || r > 0x10ffff) {
			hex.label[0] = '?'; /* keep the code available for correction */
			return;
		}
		char buf[4];
		int len = utf8encode(r, buf);
		hexcancel();
		/* A text commit has no physical Enter key or modifiers. */
		if (!kittysend(e, KEY_PRESS, NoSymbol, buf, len, tkeyflags())) {
			thistorybottom();
			ttywrite(buf, len, 1);
		}
	} else if (sym == XK_BackSpace) {
		if (n > 1) hex.label[n-1] = '\0';
		hex.label[0] = 'u';
	} else {
		if (BETWEEN(sym, XK_KP_0, XK_KP_9)) sym = '0' + (sym-XK_KP_0);
		if (n < sizeof hex.label-1 && (BETWEEN(sym,'0','9') || BETWEEN(sym,'a','f') || BETWEEN(sym,'A','F'))) {
			hex.label[0] = 'u';
			hex.label[n] = sym;
			hex.label[n+1] = '\0';
		}
	}
}

static int
hexkey(XKeyEvent *e, int action)
{
	unsigned k = e->keycode, mods;
	KeySym sym;
	if (!k || k >= LEN(hex.owned)) return 0;
	if (action == KEY_RELEASE) {
		int owned = hex.owned[k];
		hex.owned[k] = 0;
		return owned;
	}
	if (action == KEY_PRESS) hex.owned[k] = 0;
	if (!hex.label[0] && hex.owned[k]) return 1; /* held Enter after commit */
	if (IS_SET(MODE_KBDLOCK) || (!hex.label[0] &&
	    !match(ControlMask|ShiftMask, e->state & 0xff & ~LockMask))) return 0;
	if (!XkbLookupKeySym(e->display, k, e->state, &mods, &sym)) return 0;
	/* Non-Latin layouts can still use the physical U and A..F keys. */
	if (BETWEEN(sym, 0x100, 0xfcff) || sym >= 0x01000000) sym = keybase(e);
	if (!hex.label[0]) {
		if (action != KEY_PRESS || (sym != XK_u && sym != XK_U)) return 0;
		thistorybottom();
		strcpy(hex.label, "u");
	} else {
		hexedit(e, sym);
	}
	hex.owned[k] = 1;
	xrequestframe();
	return 1;
}

/* Keep repeats and release on the route chosen at press, even if Shift goes up. */
static int
clipboardkey(XKeyEvent *e, int action, int flags)
{
	enum { COPY = 1, PASTE, SEND_C, SEND_V };
	static uchar route[256];
	unsigned k = e->keycode, mods = (e->state & 0xff) & ~(ignoremod | LockMask);
	if (!k || k >= LEN(route)) return 0;
	if (action == KEY_PRESS) {
		route[k] = 0;
		if (mods != TERMMOD && !(ctrlcopy && mods == ControlMask)) return 0;
		KeySym sym = XkbKeycodeToKeysym(e->display, k, XkbGroupForCoreState(e->state), 0);
		if (BETWEEN(sym, 0x100, 0xfcff) || sym >= 0x01000000) sym = keybase(e);
		if (sym != XK_c && sym != XK_v) return 0;
		route[k] = ctrlcopy && mods == TERMMOD ?
		           (sym == XK_c ? SEND_C : SEND_V) : (sym == XK_c ? COPY : PASTE);
	}
	int bind = route[k];
	if (action == KEY_RELEASE) route[k] = 0;
	if (bind == COPY && action == KEY_PRESS) {
		char *text = getsel();
		if (text) xsetclipboard(text);
	} else if (bind == PASTE && action != KEY_RELEASE) {
		clippaste(NULL);
	} else if (bind == SEND_C || bind == SEND_V) {
		KeySym sym = bind == SEND_C ? XK_c : XK_v;
		char text = bind == SEND_C ? '\003' : '\026';
		e->state &= ~ShiftMask;
		if (!(flags && kittysend(e, action, sym, &text, 1, flags)) && action != KEY_RELEASE) {
			thistorybottom();
			ttywrite(&text, 1, 1);
		}
	}
	return bind != 0;
}

static void
kpress(XKeyEvent *e, int action)
{
	KeySym ksym = NoSymbol;
	char small[64], *buf = small, legacy[32];
	int len, flags = tkeyflags();
	Rune c;
	Status status;
	Shortcut *bp;

	if (IS_SET(MODE_KBDLOCK) || clipboardkey(e, action, flags))
		return;
	if (action == KEY_RELEASE) {
		if (flags & KEY_EVENTS)
			kittysend(e, action, NoSymbol, NULL, 0, flags);
		return;
	}

	if (xw.ime.xic) {
		int (*lookup)(XIC, XKeyPressedEvent *, char *, int, KeySym *, Status *) =
			(flags & (KEY_ALL|KEY_TEXT)) == (KEY_ALL|KEY_TEXT) ? Xutf8LookupString : XmbLookupString;
		len = lookup(xw.ime.xic, e, small, sizeof small, &ksym, &status);
		if (status == XBufferOverflow) {
			buf = xmalloc(len);
			len = lookup(xw.ime.xic, e, buf, len, &ksym, &status);
			if (status == XBufferOverflow)
				goto done;
		}
		if (status == XLookupChars)
			ksym = NoSymbol;
	} else {
		len = XLookupString(e, small, sizeof small, &ksym, NULL);
	}
	/* 1. shortcuts */
	for (bp = shortcuts; bp < shortcuts + LEN(shortcuts); bp++) {
		if (ksym == bp->keysym && match(bp->mod, e->state)) {
			bp->func(&(bp->arg));
			goto done;
		}
	}

	/* Local history navigation only on the main screen. */
	if (match(ShiftMask, e->state) && (ksym == XK_Prior || ksym == XK_Next) &&
	    thistorypage(ksym == XK_Prior ? 1 : -1))
		goto done;
	if (flags && kittysend(e, action, ksym, buf, len, flags))
		goto done;
	/* 2. legacy function and navigation keys */
	int n = legacykey(e, ksym, win.mode, legacy, sizeof legacy);
	if (n) {
		thistorybottom();
		ttywrite(legacy, n, 1);
		goto done;
	}

	/* 3. composed string from input method */
	if (len == 0)
		goto done;
	if (len == 1 && e->state & Mod1Mask) {
		if (IS_SET(MODE_8BIT)) {
			if (*buf < 0177) {
				c = *buf | 0x80;
				len = utf8encode(c, buf);
			}
		} else {
			buf[1] = buf[0];
			buf[0] = '\033';
			len = 2;
		}
	}
	thistorybottom();
	ttywrite(buf, len, 1);
done:
	if (buf != small)
		free(buf);
}

void
cmessage(XEvent *e)
{
	if (dndmessage(&e->xclient)) return;
	/*
	 * See xembed specs
	 *  http://standards.freedesktop.org/xembed-spec/xembed-spec-latest.html
	 */
	if (e->xclient.message_type == xw.xembed && e->xclient.format == 32) {
		if (e->xclient.data.l[1] == XEMBED_FOCUS_IN) {
			win.mode |= MODE_FOCUSED;
			linkpoll();
			xseturgency(0);
		} else if (e->xclient.data.l[1] == XEMBED_FOCUS_OUT) {
			hexcancel();
			kittyfocus(NULL);
			win.mode &= ~MODE_FOCUSED;
			linkpoll();
		}
	} else if (e->xclient.data.l[0] == xw.wmdeletewin) {
		ttyhangup();
		exit(0);
	}
}

void
resize(XEvent *e)
{
	if (e->xconfigure.width == win.w && e->xconfigure.height == win.h)
		return;

	cresize(e->xconfigure.width, e->xconfigure.height);
}

/* Absolute CLOCK_MONOTONIC deadlines in milliseconds. No frame timer in idle. */
static double nextframe, syncend;
static double interval;
static int pending;

static void
selectoutput(void)
{
	static double normal;
	const Output *o = monitorat(xw.win, win.w, win.h);
	double hz = framehz ? framehz : o && o->hz > 0 ? o->hz : 60;
	double dpi = o ? o->dpi : 0;
	int mm = DisplayHeightMM(xw.dpy, xw.scr);

	double step = 1000.0 / hz;
	if (nextframe)
		nextframe += step - interval; /* keep deadline relative to last draw */
	interval = step;
	if (!normal)
		normal = defaultfontsize;
	/* Preserve Xft's point-size match if its DPI was set explicitly. */
	if (!dpi && mm > 0 && !(fontpoints && XGetDefault(xw.dpy, "Xft", "dpi")))
		dpi = 25.4 * DisplayHeight(xw.dpy, xw.scr) / mm;
	double base = dpi > 0 && dpi <= 960 ?
	    MAX(2, dpi * (fontpoints ? fontpoints / 72 : normal / 96)) : normal;
	if (fabs(base - defaultfontsize) > 0.01) {
		double size = usedfontsize * base / defaultfontsize;
		defaultfontsize = base;
		zoomabs(&(Arg){ .f = size });
	}
}

static double
nowms(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec * 1000.0 + t.tv_nsec / 1e6;
}

void
xrequestframe(void)
{
	pending = 1;
}

static void
present(double now)
{
	if (!pending || syncend || now < nextframe)
		return;
	pending = 0;
	blink.cursor = 0; /* xdrawcursor arms it only on the live, visible screen */
	draw();
	XFlush(xw.dpy);
	nextframe = now + interval;
	if (!blink.cursor) blink.cursoroff = 0;
	blink.text = blink.interval && tattrset(ATTR_BLINK);
	if (!blink.text && !blink.cursor)
		blink.due = 0;
	else if (!blink.due)
		blink.due = now + blink.interval;
}

int
xsyncactive(void)
{
	return syncend != 0;
}

void
xsyncupdate(int set)
{
	double now = nowms();
	if (set && !syncend) {
		/* A preceding block may have ended in this very PTY read. */
		present(now);
		syncend = now + synctimeout;
	} else if (!set) {
		syncend = 0;
		xrequestframe();
	}
}

static void
ximinit(void)
{
	if (!ximopen(xw.dpy))
		XRegisterIMInstantiateCallback(xw.dpy, NULL, NULL, NULL, ximinstantiate, NULL);
}

void
run(int ptyfd)
{
	XEvent ev;
	int w = win.w, h = win.h;
	struct pollfd pty = {ptyfd, POLLIN};
	int xfd = XConnectionNumber(xw.dpy), bytes;
	fd_set readfds;
	struct timespec wait, *timeout;
	double now, deadline, remaining;
	int firstoutput = 1, needim = 1, watch = 0, moved = 0;
	int probe = 1;
	interval = 1000.0 / (framehz ? framehz : 60);

	/* Waiting for window mapping */
	do {
		XNextEvent(xw.dpy, &ev);
		/*
		 * This XFilterEvent call is required because of XOpenIM. It
		 * does filter out the key event and some client message for
		 * the input method too.
		 */
		if (XFilterEvent(&ev, None))
			continue;
		if (ev.type == ConfigureNotify) {
			w = ev.xconfigure.width;
			h = ev.xconfigure.height;
		}
	} while (ev.type != MapNotify);

#ifdef __OpenBSD__
	if (pledge("stdio rpath tty proc exec", NULL) == -1)
		die("pledge\n");
#endif
	cresize(w, h);

	for (;;) {
		now = nowms();
		deadline = syncend ? syncend : pending ? nextframe : -1;
		if (blink.due && (deadline < 0 || blink.due < deadline))
			deadline = blink.due;
		if (XPending(xw.dpy))
			deadline = now;
		timeout = NULL;
		if (deadline >= 0) {
			remaining = MAX(0, deadline - now);
			wait.tv_sec = remaining / 1000;
			wait.tv_nsec = (remaining - wait.tv_sec * 1000) * 1e6;
			timeout = &wait;
		}
		FD_ZERO(&readfds);
		FD_SET(xfd, &readfds);
		FD_SET(pty.fd, &readfds);
		if (pselect(MAX(xfd, pty.fd)+1, &readfds, NULL, NULL, timeout, NULL) < 0) {
			if (errno == EINTR)
				continue;
			die("pselect: %s\n", strerror(errno));
		}
		/* Drain what's already readable, without changing ttywriteraw's
		 * blocking fd contract or starving the X queue under bulk output. */
		if (FD_ISSET(pty.fd, &readfds)) {
			if (firstoutput) {
				/* Mapping an empty window mustn't throttle the first PTY frame. */
				nextframe = 0;
				firstoutput = 0;
			}
			bytes = 0;
			do {
				bytes += ttyread();
			} while (bytes < 65536 && poll(&pty, 1, 0) > 0);
		}
		while (XPending(xw.dpy)) {
			XNextEvent(xw.dpy, &ev);
			if (ev.type == PropertyNotify && ev.xproperty.window == RootWindow(xw.dpy, 0)) {
				if (ev.xproperty.atom == XA_RESOURCE_MANAGER) xresources(0);
				continue;
			}
			if (monitorevent(&ev)) {
				moved = 1;
				continue;
			}
			if (ev.type == ConfigureNotify || ev.type == ReparentNotify)
				moved = 1;
			if (ev.type == KeyPress && needim) {
				needim = 0;
				ximinit();
			}
			if (ev.type == KeymapNotify) {
				kittyfocus(ev.xkeymap.key_vector);
			} else if (ev.type == KeyPress || ev.type == KeyRelease) {
				int action = kittyaction(&ev.xkey);
				KeySym mod = XkbKeycodeToKeysym(xw.dpy, ev.xkey.keycode, XkbGroupForCoreState(ev.xkey.state), 0);
				if (mod == XK_Control_L || mod == XK_Control_R ||
				    ((ev.xkey.state & ControlMask) && IsModifierKey(mod)))
					linkpoll();
				/* Local hex input precedes XIM; close any presses already sent to the PTY. */
				if (action && !hexkey(&ev.xkey, action) &&
				    (!XFilterEvent(&ev, None) || action == KEY_RELEASE))
					kpress(&ev.xkey, action);
			} else if (ev.type < LASTEvent && !XFilterEvent(&ev, None) && handler[ev.type]) {
				handler[ev.type](&ev);
				if (ev.type != Expose && ev.type != ConfigureNotify &&
				    (ev.type != MotionNotify || (ev.xmotion.state & Button1Mask)))
					xrequestframe();
			}
		}
		now = nowms();
		if (syncend && now >= syncend)
			syncend = 0;
		if (blink.due && now >= blink.due) {
			if (blink.text) {
				win.mode ^= MODE_BLINK;
				tsetdirtattr(ATTR_BLINK);
			}
			if (blink.cursor) blink.cursoroff ^= 1;
			blink.due = now + blink.interval;
			xrequestframe();
		}
		present(now);
		if (needim && !firstoutput && !pending && nextframe && IS_SET(MODE_VISIBLE)) {
			needim = 0;
			ximinit();
		}
		if (probe && nextframe && !firstoutput) {
			/* Default path: send the first PTY frame before querying RandR. */
			probe = 0;
			watch = monitorinit(xw.dpy, RootWindow(xw.dpy, xw.scr));
			selectoutput();
		} else if (watch && moved) {
			selectoutput();
		}
		moved = 0;
	}
}

void
usage(void)
{
	die("usage: %s [-aiv] [-c class] [-f font] [-g geometry]"
	    " [-n name] [-o file]\n"
	    "          [-T title] [-t title] [-w windowid]"
	    " [[-e] command [args ...]]\n", argv0);
}

int
main(int argc, char *argv[])
{
	xw.l = xw.t = 0;
	xw.isfixed = False;

	ARGBEGIN {
	case 'a':
		allowaltscreen = 0;
		break;
	case 'c':
		opt_class = EARGF(usage());
		break;
	case 'e':
		if (argc > 0)
			--argc, ++argv;
		goto run;
	case 'f':
		opt_font = EARGF(usage());
		break;
	case 'g':
		xw.gm = XParseGeometry(EARGF(usage()),
				&xw.l, &xw.t, &cols, &rows);
		break;
	case 'i':
		xw.isfixed = 1;
		break;
	case 'o':
		opt_io = EARGF(usage());
		break;
	case 'n':
		opt_name = EARGF(usage());
		break;
	case 't':
	case 'T':
		opt_title = EARGF(usage());
		break;
	case 'w':
		opt_embed = EARGF(usage());
		break;
	case 'v':
		die("%s " VERSION "\n", argv0);
		break;
	default:
		usage();
	} ARGEND;

run:
	if (getenv("ST_FRAME_HZ")) {
		const char *value = getenv("ST_FRAME_HZ");
		char *end;
		long hz = strtol(value, &end, 10);
		if (end == value || *end || hz < 0 || hz > 1000)
			die("ST_FRAME_HZ: expected 0 (auto) or 1..1000\n");
		framehz = hz;
	}
	if (argc > 0) /* eat all remaining arguments */
		opt_cmd = argv;

	if (!opt_title)
		opt_title = opt_cmd ? opt_cmd[0] : "jt";

	setlocale(LC_CTYPE, "");
	XSetLocaleModifiers("");
	cols = MAX(cols, 1);
	rows = MAX(rows, 1);
	tnew(cols, rows);
	int ptyfd = xinit(cols, rows);
	selinit();
	run(ptyfd);

	return 0;
}
