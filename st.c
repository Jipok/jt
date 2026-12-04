/* See LICENSE for license details. */
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pwd.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <sys/select.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#include <wchar.h>

#include "st.h"
#include "win.h"

#if   defined(__linux)
 #include <pty.h>
#elif defined(__OpenBSD__) || defined(__NetBSD__) || defined(__APPLE__)
 #include <util.h>
#elif defined(__FreeBSD__) || defined(__DragonFly__)
 #include <libutil.h>
#endif

/* Arbitrary sizes */
#define UTF_INVALID   0xFFFD
#define UTF_SIZ       4
#define ESC_BUF_SIZ   (128*UTF_SIZ)
#define ESC_ARG_SIZ   16
#define STR_BUF_SIZ   ESC_BUF_SIZ
#define STR_ARG_SIZ   ESC_ARG_SIZ

/* macros */
#define IS_SET(flag)		((term.mode & (flag)) != 0)
#define ISCONTROLC0(c)		(BETWEEN(c, 0, 0x1f) || (c) == 0x7f)
#define ISCONTROLC1(c)		(BETWEEN(c, 0x80, 0x9f))
#define ISCONTROL(c)		(ISCONTROLC0(c) || ISCONTROLC1(c))
#define ISDELIM(u)		(u && wcschr(worddelimiters, u))

enum term_mode {
	MODE_WRAP        = 1 << 0,
	MODE_INSERT      = 1 << 1,
	MODE_ALTSCREEN   = 1 << 2,
	MODE_CRLF        = 1 << 3,
	MODE_ECHO        = 1 << 4,
	MODE_PRINT       = 1 << 5,
	MODE_UTF8        = 1 << 6,
	MODE_THEME       = 1 << 7, /* unsolicited color preference reports */
};

enum cursor_movement {
	CURSOR_SAVE,
	CURSOR_LOAD
};

enum cursor_state {
	CURSOR_DEFAULT  = 0,
	CURSOR_WRAPNEXT = 1,
	CURSOR_ORIGIN   = 2
};

enum charset {
	CS_GRAPHIC0,
	CS_GRAPHIC1,
	CS_UK,
	CS_USA,
	CS_MULTI,
	CS_GER,
	CS_FIN
};

enum escape_state {
	ESC_START      = 1,
	ESC_CSI        = 2,
	ESC_STR        = 4,  /* DCS, OSC, PM, APC */
	ESC_ALTCHARSET = 8,
	ESC_STR_END    = 16, /* a final string was encountered */
	ESC_TEST       = 32, /* Enter in test mode */
	ESC_UTF8       = 64,
};

typedef struct {
	Glyph attr; /* current char attributes */
	int x;
	int y;
	char state;
} TCursor;

typedef struct {
	int mode;
	int type;
	int snap;
	/*
	 * Selection variables:
	 * nb – normalized coordinates of the beginning of the selection
	 * ne – normalized coordinates of the end of the selection
	 * ob – original coordinates of the beginning of the selection
	 * oe – original coordinates of the end of the selection
	 */
	struct {
		int x, y;
	} nb, ne, ob, oe;

	int alt;
} Selection;

/* History slots own former screen rows. Allocate cells only as output arrives. */
#include "reflow.h"
typedef struct {
	HistoryRow *slots;
	int next, len, offset;
} History;

/* Internal representation of the screen */
/* The first entry is the base mode; pushes evict it when full. */
typedef struct {
	unsigned char flags[16], top;
} KeyStack;

typedef struct {
	int row;      /* nb row */
	int col;      /* nb col */
	History hist;
	Graphics graphics[2]; /* main/alternate have independent image IDs */
	KeyStack keys[2];
	TCursor saved[2];
	Line *line;   /* screen */
	Line *alt;    /* alternate screen */
	int *dirty;   /* dirtyness of lines */
	TCursor c;    /* cursor */
	int ocx;      /* old cursor col */
	int ocy;      /* old cursor row */
	int top;      /* top    scroll limit */
	int bot;      /* bottom scroll limit */
	int mode;     /* terminal mode flags */
	int esc;      /* escape state flags */
	char trantbl[4]; /* charset table translation */
	int charset;  /* current charset */
	int icharset; /* selected charset for sequence */
	int *tabs;
	Rune lastc;   /* last printed char outside of sequence, 0 if control */
} Term;

/* CSI Escape sequence structs */
/* ESC '[' [[ [<priv>] <arg> [;]] <mode> [<mode>]] */
typedef struct {
	char buf[ESC_BUF_SIZ]; /* raw string */
	size_t len;            /* raw string length */
	char priv;
	int arg[ESC_ARG_SIZ];
	char sub[ESC_ARG_SIZ];    /* a colon follows this SGR parameter */
	int narg;              /* nb of args */
	char mode[2];
} CSIEscape;

/* STR Escape sequence structs */
/* ESC type [[ [<priv>] <arg> [;]] <mode>] ESC '\' */
typedef struct {
	char type;             /* ESC type ... */
	char *buf;             /* allocated raw string */
	size_t siz;            /* allocation size */
	size_t len;            /* raw string length */
	int discarded;         /* oversized APC: consume through its terminator */
	char *args[STR_ARG_SIZ];
	int narg;              /* nb of args */
} STREscape;

static void execsh(char *, char **);
static void sigchld(int);
static void ttywriteraw(const char *, size_t);

static void csidump(void);
static void csihandle(void);
static void csiparse(void);
static void csireset(void);
static void osc_color_response(int, int, int);
static int eschandle(uchar);
static void strdump(void);
static void strhandle(void);
static void strparse(void);
static void strreset(void);

static void tprinter(char *, size_t);
static void tdumpsel(void);
static void tdumpline(int);
static void tdump(void);
static void tclearregion(int, int, int, int);
static void tcursor(int);
static void tdeletechar(int);
static void tdeleteline(int);
static void tinsertblank(int);
static void tinsertblankline(int);
static int tlinelen(int);
static void tmoveto(int, int);
static void tmoveato(int, int);
static void tnewline(int);
static void tputtab(int);
static void tputc(Rune);
static void treset(void);
static void tscrollup(int, int, int);
static void tscrolldown(int, int);
static void tsetattr(void);
static void tsetchar(Rune, const Glyph *, int, int);
static void tsetdirt(int, int);
static void tsetscroll(int, int);
static void tswapscreen(void);
static void tsetmode(int, int, const int *, int);
static int twrite(const char *, int, int);
static void tfulldirt(void);
static void tcontrolcode(uchar );
static void tdectest(char );
static void tdefutf8(char);
static int32_t sgrcolor(const int *, int);
static void tdeftran(char);
static void tstrsequence(uchar);


static void selnormalize(void);
static void selscroll(int, int);
static void selsnap(int *, int *, int);

static Rune utf8decodebyte(char, size_t *);
static char utf8encodebyte(Rune, size_t);
static size_t utf8validate(Rune *, size_t);

static char *base64dec(const char *);

static ssize_t xwrite(int, const char *, size_t);

/* Globals */
static Term term;
static Selection sel;
static CSIEscape csiescseq;
static STREscape strescseq;
static int iofd = 1;
static int cmdfd;
static pid_t pid;

static const uchar utfbyte[UTF_SIZ + 1] = {0x80,    0, 0xC0, 0xE0, 0xF0};
static const uchar utfmask[UTF_SIZ + 1] = {0xC0, 0x80, 0xE0, 0xF0, 0xF8};
static const Rune utfmin[UTF_SIZ + 1] = {       0,    0,  0x80,  0x800,  0x10000};
static const Rune utfmax[UTF_SIZ + 1] = {0x10FFFF, 0x7F, 0x7FF, 0xFFFF, 0x10FFFF};

ssize_t
xwrite(int fd, const char *s, size_t len)
{
	size_t aux = len;
	ssize_t r;

	while (len > 0) {
		r = write(fd, s, len);
		if (r < 0)
			return r;
		len -= r;
		s += r;
	}

	return aux;
}

void *
xmalloc(size_t len)
{
	void *p;

	if (!(p = malloc(len)))
		die("malloc: %s\n", strerror(errno));

	return p;
}

void *
xrealloc(void *p, size_t len)
{
	if ((p = realloc(p, len)) == NULL)
		die("realloc: %s\n", strerror(errno));

	return p;
}

char *
xstrdup(const char *s)
{
	char *p;

	if ((p = strdup(s)) == NULL)
		die("strdup: %s\n", strerror(errno));

	return p;
}

size_t
utf8decode(const char *c, Rune *u, size_t clen)
{
	size_t i, j, len, type;
	Rune udecoded;

	*u = UTF_INVALID;
	if (!clen)
		return 0;
	udecoded = utf8decodebyte(c[0], &len);
	if (!BETWEEN(len, 1, UTF_SIZ))
		return 1;
	for (i = 1, j = 1; i < clen && j < len; ++i, ++j) {
		udecoded = (udecoded << 6) | utf8decodebyte(c[i], &type);
		if (type != 0)
			return j;
	}
	if (j < len)
		return 0;
	*u = udecoded;
	utf8validate(u, len);

	return len;
}

Rune
utf8decodebyte(char c, size_t *i)
{
	for (*i = 0; *i < LEN(utfmask); ++(*i))
		if (((uchar)c & utfmask[*i]) == utfbyte[*i])
			return (uchar)c & ~utfmask[*i];

	return 0;
}

size_t
utf8encode(Rune u, char *c)
{
	size_t len, i;

	len = utf8validate(&u, 0);
	if (len > UTF_SIZ)
		return 0;

	for (i = len - 1; i != 0; --i) {
		c[i] = utf8encodebyte(u, 0);
		u >>= 6;
	}
	c[0] = utf8encodebyte(u, len);

	return len;
}

char
utf8encodebyte(Rune u, size_t i)
{
	return utfbyte[i] | (u & ~utfmask[i]);
}

size_t
utf8validate(Rune *u, size_t i)
{
	if (!BETWEEN(*u, utfmin[i], utfmax[i]) || BETWEEN(*u, 0xD800, 0xDFFF))
		*u = UTF_INVALID;
	for (i = 1; *u > utfmax[i]; ++i)
		;

	return i;
}

char *
base64dec(const char *src)
{
	static const char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
	char *text = xmalloc(strlen(src) / 4 * 3 + 3), *dst = text;
	unsigned acc = 0, bits = 0;
	for (; *src && *src != '='; ++src) {
		const char *digit = strchr(alphabet, *src);
		if (!digit) goto invalid;
		acc = (acc << 6) | (digit - alphabet);
		bits += 6;
		if (bits >= 8) {
			bits -= 8;
			if (!(*dst++ = acc >> bits)) goto invalid; /* X selection is text */
			acc &= (1u << bits) - 1;
		}
	}
	size_t pad = strspn(src, "=");
	if (src[pad] || bits == 6 || acc || (pad && pad != bits/2)) goto invalid;
	*dst = '\0';
	return text;
invalid:
	free(text);
	return NULL;
}

void
selinit(void)
{
	sel.mode = SEL_IDLE;
	sel.snap = 0;
	sel.ob.x = -1;
}

static int
viewoffset(void)
{
	return IS_SET(MODE_ALTSCREEN) ? 0 : term.hist.offset;
}

/* Logical y: negative in saved history, nonnegative on the live screen. */
static Line
lineat(int y)
{
	History *h = &term.hist;
	if (y >= 0) return term.line[y];
	HistoryRow *r = &h->slots[(h->next + y + historyrows) % historyrows];
	if (r->capacity < term.col) {
		r->cells = xrealloc(r->cells, term.col * sizeof(Glyph));
		for (int x = r->capacity; x < term.col; ++x)
			r->cells[x] = (Glyph){.u=' ', .fg=defaultfg, .bg=defaultbg};
		r->capacity = term.col;
	}
	return r->cells;
}

/* Use screen coordinates: a neighbor can be in scrollback, but not off-screen. */
int
tbrailleneighbor(int x, int y)
{
	int row = y - viewoffset();
	Line line = lineat(row);
	return (x > 0 && ISBRAILLE(line[x-1].u)) ||
	       (x+1 < term.col && ISBRAILLE(line[x+1].u)) ||
	       (y > 0 && ISBRAILLE(lineat(row-1)[x].u)) ||
	       (y+1 < term.row && ISBRAILLE(lineat(row+1)[x].u));
}

/* Transfer ownership, recycling the evicted row as the new blank live row. */
static Line
archive(Line line)
{
	History *h = &term.hist;
	if (!h->slots) {
		h->slots = xmalloc(historyrows * sizeof(*h->slots));
		memset(h->slots, 0, historyrows * sizeof(*h->slots));
	}
	HistoryRow old = h->slots[h->next];
	h->slots[h->next] = (HistoryRow){line, term.col, term.col, rowused(line,term.col)};
	h->next = (h->next + 1) % historyrows;
	h->len = MIN(historyrows, h->len + 1);
	return old.capacity == term.col ? old.cells : xrealloc(old.cells, term.col * sizeof(Glyph));
}

static void
clearhistory(void)
{
	History *h = &term.hist;
	for (int i = 0; i < h->len; ++i) free(h->slots[i].cells);
	free(h->slots);
	*h = (History){0};
	selclear();
	tfulldirt();
}

int
thistoryscroll(int lines)
{
	if (IS_SET(MODE_ALTSCREEN)) return 0;
	int y = term.hist.offset + lines;
	LIMIT(y, 0, term.hist.len);
	if (y != term.hist.offset) {
		term.hist.offset = y;
		tfulldirt();
		xrequestframe();
	}
	return 1;
}

int
thistorypage(int dir)
{
	return historyrows > 0 && thistoryscroll(dir * MAX(term.row-1, 1));
}

void
thistorybottom(void)
{
	if (viewoffset()) thistoryscroll(-term.hist.offset);
}

/* Visible ASCII URI text can cross a soft wrap, but never an explicit newline. */
static int
urlchar(int64_t p, int saved)
{
	Glyph g = lineat(p / term.col - saved)[p % term.col];
	if (g.u >= 128 && !(g.mode & ATTR_INVISIBLE)) return -1; /* do not open a truncated URI */
	return g.u > ' ' && g.u < 127 && !(g.mode & ATTR_INVISIBLE) &&
	       !strchr("\"'<>`\\^{}|", g.u) ? g.u : 0;
}

static int
urlwrap(int64_t p, int saved)
{
	return lineat(p / term.col - saved)[term.col-1].mode & ATTR_WRAP;
}

int
turlat(int x, int y, char s[URL_MAX])
{
	int saved = IS_SET(MODE_ALTSCREEN) ? 0 : term.hist.len;
	int64_t hit = (int64_t)(y + saved - viewoffset()) * term.col + x;
	int64_t first = hit, end = (int64_t)(saved + term.row) * term.col;
	int n = 0;

	if (!BETWEEN(x, 0, term.col-1) || !BETWEEN(y, 0, term.row-1) || urlchar(hit, saved) <= 0) return 0;
	while (first && (first % term.col || urlwrap(first-1, saved)) && urlchar(first-1, saved) > 0) {
		if (hit - --first >= URL_MAX) return 0;
	}
	for (int64_t p = first; p < end && (p == first || p % term.col || urlwrap(p-1, saved)); ++p) {
		int c = urlchar(p, saved);
		if (c < 0) return 0;
		if (!c) break;
		if (n + 1 == URL_MAX) return 0;
		s[n++] = c;
	}
	s[n] = '\0';
	for (int i = 0; i < n && first+i <= hit; ++i) {
		if (i && !strchr("([=:,;", s[i-1])) continue;
		int scheme = !strncmp(s+i, "https://", 8) ? 8 : !strncmp(s+i, "http://", 7) ? 7 : 0;
		if (!scheme) continue;
		int last = i+scheme, round = 0, square = 0;
		for (; last < n; ++last) {
			int c = s[last];
			if ((c == ')' && --round < 0) || (c == ']' && --square < 0)) break;
			round += c == '(';
			square += c == '[';
		}
		while (last > i+scheme && strchr(".,:;!?", s[last-1])) --last;
		if (last <= i+scheme || first+last <= hit || strchr("/?#", s[i+scheme])) return 0;
		memmove(s, s+i, last-i);
		s[last-i] = '\0';
		return 1;
	}
	return 0;
}

int
tlinelen(int y)
{
	int i = term.col;
	Line line = lineat(y);

	if (line[i - 1].mode & ATTR_WRAP)
		return i;

	while (i > 0 && line[i - 1].u == ' ')
		--i;

	return i;
}

void
selstart(int col, int row, int snap)
{
	selclear();
	sel.mode = SEL_EMPTY;
	sel.type = SEL_REGULAR;
	sel.alt = IS_SET(MODE_ALTSCREEN);
	sel.snap = snap;
	sel.oe.x = sel.ob.x = col;
	sel.oe.y = sel.ob.y = row - viewoffset();
	selnormalize();

	if (sel.snap != 0)
		sel.mode = SEL_READY;
	tsetdirt(sel.nb.y, sel.ne.y);
}

void
selextend(int col, int row, int type, int done)
{
	int oldey, oldex, oldsby, oldsey, oldtype;

	if (sel.mode == SEL_IDLE)
		return;
	if (done && sel.mode == SEL_EMPTY) {
		selclear();
		return;
	}

	oldey = sel.oe.y;
	oldex = sel.oe.x;
	oldsby = sel.nb.y;
	oldsey = sel.ne.y;
	oldtype = sel.type;

	sel.oe.x = col;
	sel.oe.y = row - viewoffset();
	selnormalize();
	sel.type = type;

	if (oldey != sel.oe.y || oldex != sel.oe.x || oldtype != sel.type || sel.mode == SEL_EMPTY)
		tsetdirt(MIN(sel.nb.y, oldsby), MAX(sel.ne.y, oldsey));

	sel.mode = done ? SEL_IDLE : SEL_READY;
}

void
selnormalize(void)
{
	int i;

	if (sel.type == SEL_REGULAR && sel.ob.y != sel.oe.y) {
		sel.nb.x = sel.ob.y < sel.oe.y ? sel.ob.x : sel.oe.x;
		sel.ne.x = sel.ob.y < sel.oe.y ? sel.oe.x : sel.ob.x;
	} else {
		sel.nb.x = MIN(sel.ob.x, sel.oe.x);
		sel.ne.x = MAX(sel.ob.x, sel.oe.x);
	}
	sel.nb.y = MIN(sel.ob.y, sel.oe.y);
	sel.ne.y = MAX(sel.ob.y, sel.oe.y);

	selsnap(&sel.nb.x, &sel.nb.y, -1);
	selsnap(&sel.ne.x, &sel.ne.y, +1);

	/* expand selection over line breaks */
	if (sel.type == SEL_RECTANGULAR)
		return;
	i = tlinelen(sel.nb.y);
	if (i < sel.nb.x)
		sel.nb.x = i;
	if (tlinelen(sel.ne.y) <= sel.ne.x)
		sel.ne.x = term.col - 1;
}

static int
selectedat(int x, int y)
{
	if (sel.mode == SEL_EMPTY || sel.ob.x == -1 ||
			sel.alt != IS_SET(MODE_ALTSCREEN))
		return 0;

	if (sel.type == SEL_RECTANGULAR)
		return BETWEEN(y, sel.nb.y, sel.ne.y)
		    && BETWEEN(x, sel.nb.x, sel.ne.x);

	return BETWEEN(y, sel.nb.y, sel.ne.y)
	    && (y != sel.nb.y || x >= sel.nb.x)
	    && (y != sel.ne.y || x <= sel.ne.x);
}

int
selected(int x, int y)
{
	return selectedat(x, y - viewoffset());
}

void
selsnap(int *x, int *y, int direction)
{
	int newx, newy, xt, yt;
	int delim, prevdelim;
	const Glyph *gp, *prevgp;

	switch (sel.snap) {
	case SNAP_WORD:
		/*
		 * Snap around if the word wraps around at the end or
		 * beginning of a line.
		 */
		prevgp = &lineat(*y)[*x];
		prevdelim = ISDELIM(prevgp->u);
		for (;;) {
			newx = *x + direction;
			newy = *y;
			if (!BETWEEN(newx, 0, term.col - 1)) {
				newy += direction;
				newx = (newx + term.col) % term.col;
				if (!BETWEEN(newy, sel.alt ? 0 : -term.hist.len, term.row - 1))
					break;

				if (direction > 0)
					yt = *y, xt = *x;
				else
					yt = newy, xt = newx;
				if (!(lineat(yt)[xt].mode & ATTR_WRAP))
					break;
			}

			if (newx >= tlinelen(newy))
				break;

			gp = &lineat(newy)[newx];
			delim = ISDELIM(gp->u);
			if (!(gp->mode & ATTR_WDUMMY) && (delim != prevdelim
					|| (delim && gp->u != prevgp->u)))
				break;

			*x = newx;
			*y = newy;
			prevgp = gp;
			prevdelim = delim;
		}
		break;
	case SNAP_LINE:
		/*
		 * Snap around if the the previous line or the current one
		 * has set ATTR_WRAP at its end. Then the whole next or
		 * previous line will be selected.
		 */
		*x = (direction < 0) ? 0 : term.col - 1;
		if (direction < 0) {
			for (; *y > (sel.alt ? 0 : -term.hist.len); *y += direction) {
				if (!(lineat(*y-1)[term.col-1].mode
						& ATTR_WRAP)) {
					break;
				}
			}
		} else if (direction > 0) {
			for (; *y < term.row-1; *y += direction) {
				if (!(lineat(*y)[term.col-1].mode
						& ATTR_WRAP)) {
					break;
				}
			}
		}
		break;
	}
}

char *
getsel(void)
{
	char *str, *ptr;
	int y, bufsize, lastx, linelen;
	const Glyph *gp, *last;

	if (sel.mode == SEL_EMPTY || sel.ob.x == -1 || sel.alt != IS_SET(MODE_ALTSCREEN))
		return NULL;

	bufsize = (term.col+1) * (sel.ne.y-sel.nb.y+1) * UTF_SIZ;
	ptr = str = xmalloc(bufsize);

	/* append every set & selected glyph to the selection */
	for (y = sel.nb.y; y <= sel.ne.y; y++) {
		if ((linelen = tlinelen(y)) == 0) {
			*ptr++ = '\n';
			continue;
		}

		if (sel.type == SEL_RECTANGULAR) {
			gp = &lineat(y)[sel.nb.x];
			lastx = sel.ne.x;
		} else {
			gp = &lineat(y)[sel.nb.y == y ? sel.nb.x : 0];
			lastx = (sel.ne.y == y) ? sel.ne.x : term.col-1;
		}
		last = lineat(y) + MIN(lastx+1, linelen);
		int wrapped = lineat(y)[term.col-1].mode & ATTR_WRAP;
		while (!wrapped && last > gp && last[-1].u == ' ')
			--last;

		for (; gp < last; ++gp) {
			if (gp->mode & (ATTR_WDUMMY|ATTR_WPAD))
				continue;

			ptr += utf8encode(gp->u, ptr);
		}

		/*
		 * Copy and pasting of line endings is inconsistent
		 * in the inconsistent terminal and GUI world.
		 * The best solution seems like to produce '\n' when
		 * something is copied from st and convert '\n' to
		 * '\r', when something to be pasted is received by
		 * st.
		 * FIXME: Fix the computer world.
		 */
		if ((y < sel.ne.y || lastx >= linelen) &&
		    (!wrapped || sel.type == SEL_RECTANGULAR))
			*ptr++ = '\n';
	}
	*ptr = 0;
	return str;
}

void
selclear(void)
{
	if (sel.ob.x == -1)
		return;
	sel.mode = SEL_IDLE;
	sel.ob.x = -1;
	tsetdirt(sel.nb.y, sel.ne.y);
}

void
die(const char *errstr, ...)
{
	va_list ap;

	va_start(ap, errstr);
	vfprintf(stderr, errstr, ap);
	va_end(ap);
	exit(1);
}

void
execsh(char *cmd, char **args)
{
	const struct passwd *pw;

	errno = 0;
	if ((pw = getpwuid(getuid())) == NULL) {
		if (errno)
			die("getpwuid: %s\n", strerror(errno));
		else
			die("who are you?\n");
	}

	unsetenv("COLUMNS");
	unsetenv("LINES");
	unsetenv("TERMCAP");
	setenv("LOGNAME", pw->pw_name, 1);
	setenv("USER", pw->pw_name, 1);
	if (setenv("SHELL", pw->pw_shell[0] ? pw->pw_shell : cmd, 0) < 0)
		die("setenv SHELL: %s\n", strerror(errno));
	setenv("HOME", pw->pw_dir, 1);
	setenv("TERM", termname, 1);
	setenv("COLORTERM", "truecolor", 1);

	signal(SIGCHLD, SIG_DFL);
	signal(SIGHUP, SIG_DFL);
	signal(SIGINT, SIG_DFL);
	signal(SIGQUIT, SIG_DFL);
	signal(SIGTERM, SIG_DFL);
	signal(SIGALRM, SIG_DFL);

	char *fallback[] = {utmp ? utmp : getenv("SHELL"), NULL};
	if (!args) args = fallback;
	execvp(args[0], args);
	_exit(1);
}

#ifdef __linux__
void
newterm(const Arg *unused)
{
	char path[64];
	snprintf(path, sizeof path, "/proc/%ld/cwd", (long)pid);
	int dir = open(path, O_DIRECTORY|O_PATH|O_CLOEXEC);
	if (dir < 0) {
		perror("st: opening terminal working directory");
		return;
	}
	switch (fork()) {
	case -1:
		perror("st: forking terminal");
		break;
	case 0:
		close(cmdfd);
		if (iofd > 2) close(iofd);
		if (setsid() >= 0 && fchdir(dir) == 0)
			execl("/proc/self/exe", "st", (char *)NULL);
		perror("st: starting terminal");
		_exit(1);
	}
	close(dir);
}
#endif

void
turlopen(const char *uri, int xfd)
{
	switch (fork()) {
	case -1:
		perror("st: forking xdg-open");
		break;
	case 0:
		close(xfd);
		close(cmdfd);
		if (iofd > 2) close(iofd);
		if (setsid() >= 0) execlp("xdg-open", "xdg-open", uri, (char *)NULL);
		perror("st: starting xdg-open");
		_exit(1);
	}
}

void
sigchld(int a)
{
	int stat, olderrno = errno;
	pid_t p;

	/* Reap independent windows too, but only our PTY child ends this one. */
	while ((p = waitpid(-1, &stat, WNOHANG)) > 0 || (p < 0 && errno == EINTR))
		if (p == pid)
			_exit(WIFEXITED(stat) && WEXITSTATUS(stat) == 0 ? 0 : 1);
	errno = olderrno;
}

int
ttynew(char *cmd, const char *out, char **args)
{
	int m, s;

	if (out) {
		term.mode |= MODE_PRINT;
		iofd = (!strcmp(out, "-")) ?
			  1 : open(out, O_WRONLY | O_CREAT, 0666);
		if (iofd < 0) {
			fprintf(stderr, "Error opening %s:%s\n",
				out, strerror(errno));
		}
	}

	/* seems to work fine on linux, openbsd and freebsd */
	struct winsize initial = {.ws_row = term.row, .ws_col = term.col};
	if (openpty(&m, &s, NULL, NULL, &initial) < 0)
		die("openpty failed: %s\n", strerror(errno));

	switch (pid = fork()) {
	case -1:
		die("fork failed: %s\n", strerror(errno));
		break;
	case 0:
		close(iofd);
		close(m);
		setsid(); /* create a new process group */
		dup2(s, 0);
		dup2(s, 1);
		dup2(s, 2);
		if (ioctl(s, TIOCSCTTY, NULL) < 0)
			die("ioctl TIOCSCTTY failed: %s\n", strerror(errno));
		if (s > 2)
			close(s);
#ifdef __OpenBSD__
		if (pledge("stdio getpw proc exec", NULL) == -1)
			die("pledge\n");
#endif
		execsh(cmd, args);
		break;
	default:
		close(s);
		cmdfd = m;
		signal(SIGCHLD, sigchld);
		break;
	}
	return cmdfd;
}

size_t
ttyread(void)
{
	static char buf[BUFSIZ];
	static int buflen = 0;
	int ret, written;

	/* append read bytes to unprocessed bytes */
	ret = read(cmdfd, buf+buflen, LEN(buf)-buflen);

	switch (ret) {
	case 0:
		exit(0);
	case -1:
		die("couldn't read from shell: %s\n", strerror(errno));
	default:
		buflen += ret;
		written = twrite(buf, buflen, 0);
		buflen -= written;
		/* keep any incomplete UTF-8 byte sequence for the next call */
		if (buflen > 0)
			memmove(buf, buf + written, buflen);
		return ret;
	}
}

void
ttywrite(const char *s, size_t n, int may_echo)
{
	const char *next;

	if (may_echo && IS_SET(MODE_ECHO))
		twrite(s, n, 1);

	if (!IS_SET(MODE_CRLF)) {
		ttywriteraw(s, n);
		return;
	}

	/* This is similar to how the kernel handles ONLCR for ttys */
	while (n > 0) {
		if (*s == '\r') {
			next = s + 1;
			ttywriteraw("\r\n", 2);
		} else {
			next = memchr(s, '\r', n);
			DEFAULT(next, s + n);
			ttywriteraw(s, next - s);
		}
		n -= next - s;
		s = next;
	}
}

void
ttywriteraw(const char *s, size_t n)
{
	fd_set wfd, rfd;
	ssize_t r;
	size_t lim = 256;

	/*
	 * Remember that we are using a pty, which might be a modem line.
	 * Writing too much will clog the line. That's why we are doing this
	 * dance.
	 * FIXME: Migrate the world to Plan 9.
	 */
	while (n > 0) {
		FD_ZERO(&wfd);
		FD_ZERO(&rfd);
		FD_SET(cmdfd, &wfd);
		FD_SET(cmdfd, &rfd);

		/* Check if we can write. */
		if (pselect(cmdfd+1, &rfd, &wfd, NULL, NULL, NULL) < 0) {
			if (errno == EINTR)
				continue;
			die("select failed: %s\n", strerror(errno));
		}
		if (FD_ISSET(cmdfd, &wfd)) {
			/* Bound each write so the PTY can be drained between chunks. */
			if ((r = write(cmdfd, s, (n < lim)? n : lim)) < 0)
				goto write_error;
			if (r < n) {
				/*
				 * We weren't able to write out everything.
				 * This means the buffer is getting full
				 * again. Empty it.
				 */
				if (n < lim)
					lim = ttyread();
				n -= r;
				s += r;
			} else {
				/* All bytes have been written. */
				break;
			}
		}
		if (FD_ISSET(cmdfd, &rfd))
			lim = ttyread();
	}
	return;

write_error:
	die("write error on tty: %s\n", strerror(errno));
}

void
ttyresize(int tw, int th)
{
	struct winsize w;

	w.ws_row = term.row;
	w.ws_col = term.col;
	w.ws_xpixel = tw;
	w.ws_ypixel = th;
	if (ioctl(cmdfd, TIOCSWINSZ, &w) < 0)
		fprintf(stderr, "Couldn't set window size: %s\n", strerror(errno));
}

void
ttyhangup(void)
{
	/* Send SIGHUP to shell */
	kill(pid, SIGHUP);
}

int
tattrset(int attr)
{
	int i, j;

	for (i = 0; i < term.row; i++) {
		Line line = lineat(i - viewoffset());
		for (j = 0; j < term.col; j++) {
			if (line[j].mode & attr)
				return 1;
		}
	}

	return 0;
}

void
tsetdirt(int top, int bot)
{
	int i;
	top += viewoffset(); bot += viewoffset();
	if (bot < 0 || top >= term.row) return;

	if (term.row <= 0)
		return;

	LIMIT(top, 0, term.row-1);
	LIMIT(bot, 0, term.row-1);

	for (i = top; i <= bot; i++)
		term.dirty[i] = 1;
}

void
tsetdirtattr(int attr)
{
	int i, j;

	for (i = 0; i < term.row; i++) {
		Line line = lineat(i-viewoffset());
		for (j = 0; j < term.col; j++) {
			if (line[j].mode & attr) {
				term.dirty[i] = 1;
				break;
			}
		}
	}
}

void
tfulldirt(void)
{
	tsetdirt(-viewoffset(), term.row-1);
}

void
tcursor(int mode)
{
	TCursor *c = term.saved;
	int alt = IS_SET(MODE_ALTSCREEN);

	if (mode == CURSOR_SAVE) {
		c[alt] = term.c;
	} else if (mode == CURSOR_LOAD) {
		term.c = c[alt];
		tmoveto(c[alt].x, c[alt].y);
		term.c.state |= c[alt].state & CURSOR_WRAPNEXT;
	}
}

void
treset(void)
{
	uint i;

	term.c = (TCursor){{
		.mode = ATTR_NULL,
		.fg = defaultfg,
		.bg = defaultbg
	}, .x = 0, .y = 0, .state = CURSOR_DEFAULT};

	memset(term.tabs, 0, term.col * sizeof(*term.tabs));
	for (i = tabspaces; i < term.col; i += tabspaces)
		term.tabs[i] = 1;
	term.top = 0;
	term.bot = term.row - 1;
	imgclear(&term.graphics[0],1);
	imgclear(&term.graphics[1],1);
	term.mode = MODE_WRAP|MODE_UTF8;
	memset(term.keys, 0, sizeof term.keys);
	memset(term.trantbl, CS_USA, sizeof(term.trantbl));
	term.charset = 0;

	for (i = 0; i < 2; i++) {
		tmoveto(0, 0);
		tcursor(CURSOR_SAVE);
		tclearregion(0, 0, term.col-1, term.row-1);
		tswapscreen();
	}
}

void
tnew(int col, int row)
{
	term = (Term){ .c = { .attr = { .fg = defaultfg, .bg = defaultbg } } };
	tresize(col, row);
	treset();
}

void
tswapscreen(void)
{
	Line *tmp = term.line;

	imgabort(&term.graphics[IS_SET(MODE_ALTSCREEN)]);
	term.line = term.alt;
	term.alt = tmp;
	term.mode ^= MODE_ALTSCREEN;
	if (sel.ob.x >= 0 && sel.alt == !!IS_SET(MODE_ALTSCREEN)) selnormalize();
	tfulldirt();
}

/* Per visible row: 0 = unchanged, 1 = repaint, 2+y = copy row y from
 * the last presented pixmap. Compose scrolls until draw(), never mutate
 * the published image while a synchronized update is open. */
static void
scrollrows(int top, int bottom, int n, int reuse)
{
	if (!n) return;
	imgscroll(&term.graphics[IS_SET(MODE_ALTSCREEN)],top,bottom+1,n);
	if (!reuse) {
		tsetdirt(top, bottom);
		return;
	}
	int step = n > 0 ? -1 : 1;
	for (int y = n > 0 ? bottom : top; BETWEEN(y, top, bottom); y += step) {
		int src = y - n;
		if (!BETWEEN(src, top, bottom) || term.dirty[src] == 1) {
			term.dirty[y] = 1;
		} else {
			int old = term.dirty[src] ? term.dirty[src]-2 : src;
			/* The old cursor is an overlay in the source pixels. */
			term.dirty[y] = old == y ? 0 : old == term.ocy ? 1 : 2+old;
		}
	}
}

void
tscrolldown(int orig, int n)
{
	int i, reuse = !viewoffset() && sel.ob.x == -1;
	Line temp;

	LIMIT(n, 0, term.bot-orig+1);

	tclearregion(0, term.bot-n+1, term.col-1, term.bot);
	scrollrows(orig, term.bot, n, reuse);

	for (i = term.bot; i >= orig+n; i--) {
		temp = term.line[i];
		term.line[i] = term.line[i-n];
		term.line[i-n] = temp;
	}

	selscroll(orig, n);
}

void
tscrollup(int orig, int n, int save)
{
	int i, pinned = viewoffset(), reuse = !pinned && sel.ob.x == -1;
	Line temp;

	LIMIT(n, 0, term.bot-orig+1);
	save = save && historyrows > 0 && !IS_SET(MODE_ALTSCREEN) &&
	       orig == 0 && term.bot == term.row-1;
	if (save) {
		for (i = 0; i < n; ++i)
			term.line[i] = archive(term.line[i]);
		if (pinned) term.hist.offset = MIN(pinned+n, term.hist.len);
		if (!sel.alt && sel.ob.x != -1) {
			sel.ob.y -= n; sel.oe.y -= n; sel.nb.y -= n; sel.ne.y -= n;
			if (sel.nb.y < -term.hist.len) selclear();
		}
	} else {
		tclearregion(0, orig, term.col-1, orig+n-1);
	}
	scrollrows(orig, term.bot, -n, reuse);

	for (i = orig; i <= term.bot-n; i++) {
		temp = term.line[i];
		term.line[i] = term.line[i+n];
		term.line[i+n] = temp;
	}

	if (save) {
		tclearregion(0, term.bot-n+1, term.col-1, term.bot);
		if (pinned && pinned+n > term.hist.len) tfulldirt();
	} else {
		selscroll(orig, -n);
	}
}

void
selscroll(int orig, int n)
{
	if (sel.ob.x == -1 || sel.alt != IS_SET(MODE_ALTSCREEN))
		return;

	if (BETWEEN(sel.nb.y, orig, term.bot) != BETWEEN(sel.ne.y, orig, term.bot)) {
		selclear();
	} else if (BETWEEN(sel.nb.y, orig, term.bot)) {
		sel.ob.y += n;
		sel.oe.y += n;
		if (sel.ob.y < term.top || sel.ob.y > term.bot ||
		    sel.oe.y < term.top || sel.oe.y > term.bot) {
			selclear();
		} else {
			selnormalize();
		}
	}
}

void
tnewline(int first_col)
{
	int y = term.c.y;

	if (y == term.bot) {
		tscrollup(term.top, 1, 1);
	} else {
		y++;
	}
	tmoveto(first_col ? 0 : term.c.x, y);
}

void
csiparse(void)
{
	char *p = csiescseq.buf, *np;
	long int v;
	int sgr = csiescseq.len && csiescseq.buf[csiescseq.len-1] == 'm';
	int sep = ';';

	csiescseq.narg = 0;
	if (*p == '?') {
		csiescseq.priv = 1;
		p++;
	} else if (csiescseq.len > 1 && csiescseq.buf[csiescseq.len-1] == 'u' &&
	           (*p == '>' || *p == '<' || *p == '=')) {
		csiescseq.priv = *p++;
	}

	csiescseq.buf[csiescseq.len] = '\0';
	while (p < csiescseq.buf+csiescseq.len) {
		np = NULL;
		v = strtol(p, &np, 10);
		if (np == p)
			v = sgr && csiescseq.narg && csiescseq.sub[csiescseq.narg-1] ? -1 : 0;
		if (v > INT_MAX || v < INT_MIN || v == LONG_MAX || v == LONG_MIN)
			v = -1;
		csiescseq.sub[csiescseq.narg] = sgr && *np == ':';
		csiescseq.arg[csiescseq.narg++] = v;
		p = np;
		if (*p == ':' || (sgr && *p == ';')) sep = *p;
		if (*p != sep || csiescseq.narg == ESC_ARG_SIZ)
			break;
		p++;
	}
	csiescseq.mode[0] = *p++;
	csiescseq.mode[1] = (p < csiescseq.buf+csiescseq.len) ? *p : '\0';
}

/* for absolute user moves, when decom is set */
void
tmoveato(int x, int y)
{
	tmoveto(x, y + ((term.c.state & CURSOR_ORIGIN) ? term.top: 0));
}

void
tmoveto(int x, int y)
{
	int miny, maxy;

	if (term.c.state & CURSOR_ORIGIN) {
		miny = term.top;
		maxy = term.bot;
	} else {
		miny = 0;
		maxy = term.row - 1;
	}
	term.c.state &= ~CURSOR_WRAPNEXT;
	term.c.x = LIMIT(x, 0, term.col-1);
	term.c.y = LIMIT(y, miny, maxy);
}

void
tsetchar(Rune u, const Glyph *attr, int x, int y)
{
	static const char *vt100_0[62] = { /* 0x41 - 0x7e */
		"↑", "↓", "→", "←", "█", "▚", "☃", /* A - G */
		0, 0, 0, 0, 0, 0, 0, 0, /* H - O */
		0, 0, 0, 0, 0, 0, 0, 0, /* P - W */
		0, 0, 0, 0, 0, 0, 0, " ", /* X - _ */
		"◆", "▒", "␉", "␌", "␍", "␊", "°", "±", /* ` - g */
		"␤", "␋", "┘", "┐", "┌", "└", "┼", "⎺", /* h - o */
		"⎻", "─", "⎼", "⎽", "├", "┤", "┴", "┬", /* p - w */
		"│", "≤", "≥", "π", "≠", "£", "·", /* x - ~ */
	};

	/*
	 * The table is proudly stolen from rxvt.
	 */
	if (term.trantbl[term.charset] == CS_GRAPHIC0 &&
	   BETWEEN(u, 0x41, 0x7e) && vt100_0[u - 0x41])
		utf8decode(vt100_0[u - 0x41], &u, UTF_SIZ);

	if (term.line[y][x].mode & ATTR_WIDE) {
		if (x+1 < term.col) {
			term.line[y][x+1].u = ' ';
			term.line[y][x+1].mode &= ~ATTR_WDUMMY;
		}
	} else if (term.line[y][x].mode & ATTR_WDUMMY) {
		if (x > 0) {
			term.line[y][x-1].u = ' ';
			term.line[y][x-1].mode &= ~ATTR_WIDE;
		}
	}
	int vy = y + viewoffset();
	if (vy < term.row) term.dirty[vy] = 1;
	term.line[y][x] = *attr;
	if (!(attr->mode & ATTR_ULMASK)) term.line[y][x].ul = 0;
	term.line[y][x].u = u;
}

void
tclearregion(int x1, int y1, int x2, int y2)
{
	int x, y, temp;
	Glyph *gp;

	if (x1 > x2)
		temp = x1, x1 = x2, x2 = temp;
	if (y1 > y2)
		temp = y1, y1 = y2, y2 = temp;

	LIMIT(x1, 0, term.col-1);
	LIMIT(x2, 0, term.col-1);
	LIMIT(y1, 0, term.row-1);
	LIMIT(y2, 0, term.row-1);

	tsetdirt(y1,y2);
	for (y = y1; y <= y2; y++) {
		for (x = x1; x <= x2; x++) {
			gp = &term.line[y][x];
			if (selectedat(x, y))
				selclear();
			gp->fg = term.c.attr.fg;
			gp->bg = term.c.attr.bg;
			gp->mode = 0;
			gp->ul = 0;
			gp->u = ' ';
		}
	}
}

void
tdeletechar(int n)
{
	int dst, src, size;
	Glyph *line;

	LIMIT(n, 0, term.col - term.c.x);

	dst = term.c.x;
	src = term.c.x + n;
	size = term.col - src;
	line = term.line[term.c.y];

	memmove(&line[dst], &line[src], size * sizeof(Glyph));
	tclearregion(term.col-n, term.c.y, term.col-1, term.c.y);
}

void
tinsertblank(int n)
{
	int dst, src, size;
	Glyph *line;

	LIMIT(n, 0, term.col - term.c.x);

	dst = term.c.x + n;
	src = term.c.x;
	size = term.col - dst;
	line = term.line[term.c.y];

	memmove(&line[dst], &line[src], size * sizeof(Glyph));
	tclearregion(src, term.c.y, dst - 1, term.c.y);
}

void
tinsertblankline(int n)
{
	if (BETWEEN(term.c.y, term.top, term.bot))
		tscrolldown(term.c.y, n);
}

void
tdeleteline(int n)
{
	if (BETWEEN(term.c.y, term.top, term.bot))
		tscrollup(term.c.y, n, 0);
}

int32_t
sgrcolor(const int *p, int n)
{
	if (n == 2 && p[0] == 5 && BETWEEN(p[1], 0, 255)) return p[1];
	if (n < 4 || p[0] != 2) return -1;
	/* Colon RGB can include an empty or zero color-space ID. */
	if (n == 5 && (p[1] == -1 || p[1] == 0)) { ++p; --n; }
	if (n != 4 || !BETWEEN(p[1], 0, 255) || !BETWEEN(p[2], 0, 255) || !BETWEEN(p[3], 0, 255))
		return -1;
	return TRUECOLOR(p[1], p[2], p[3]);
}

void
tsetattr(void)
{
	const int *attr = csiescseq.arg;
	int l = csiescseq.narg;
	for (int i = 0; i < l; ++i) {
		int first = i, op = attr[i];
		while (i+1 < l && csiescseq.sub[i]) ++i;
		if (op == 38 || op == 48 || op == 58) {
			if (i == first && i+1 < l) {
				/* Semicolon colors consume the mode and its components. */
				int n = attr[i+1] == 2 ? 4 : attr[i+1] == 5 ? 2 : 1;
				i += MIN(n, l-i-1);
			}
			int32_t idx = sgrcolor(attr+first+1, i-first);
			if (idx >= 0) {
				if (op == 38) term.c.attr.fg = idx;
				else if (op == 48) term.c.attr.bg = idx;
				else term.c.attr.ul = idx + 1;
			}
			continue;
		}
		if (i != first && op != 4) continue;
		switch (op) {
		case 0:
			term.c.attr.mode &= ~(
				ATTR_BOLD       |
				ATTR_FAINT      |
				ATTR_ITALIC     |
				ATTR_ULMASK     |
				ATTR_BLINK      |
				ATTR_REVERSE    |
				ATTR_INVISIBLE  |
				ATTR_STRUCK     );
			term.c.attr.fg = defaultfg;
			term.c.attr.bg = defaultbg;
			term.c.attr.ul = 0;
			break;
		case 1:
			term.c.attr.mode |= ATTR_BOLD;
			break;
		case 2:
			term.c.attr.mode |= ATTR_FAINT;
			break;
		case 3:
			term.c.attr.mode |= ATTR_ITALIC;
			break;
		case 4:
		case 21: {
			int style = op == 21 ? 2 : first == i ? 1 : attr[first+1];
			if (BETWEEN(style, 0, 5))
				term.c.attr.mode = (term.c.attr.mode & ~ATTR_ULMASK) | (style * ATTR_UNDERLINE);
			break;
		}
		case 5: /* slow blink */
			/* FALLTHROUGH */
		case 6: /* rapid blink */
			term.c.attr.mode |= ATTR_BLINK;
			break;
		case 7:
			term.c.attr.mode |= ATTR_REVERSE;
			break;
		case 8:
			term.c.attr.mode |= ATTR_INVISIBLE;
			break;
		case 9:
			term.c.attr.mode |= ATTR_STRUCK;
			break;
		case 22:
			term.c.attr.mode &= ~(ATTR_BOLD | ATTR_FAINT);
			break;
		case 23:
			term.c.attr.mode &= ~ATTR_ITALIC;
			break;
		case 24:
			term.c.attr.mode &= ~ATTR_ULMASK;
			break;
		case 25:
			term.c.attr.mode &= ~ATTR_BLINK;
			break;
		case 27:
			term.c.attr.mode &= ~ATTR_REVERSE;
			break;
		case 28:
			term.c.attr.mode &= ~ATTR_INVISIBLE;
			break;
		case 29:
			term.c.attr.mode &= ~ATTR_STRUCK;
			break;
		case 39: /* set foreground color to default */
			term.c.attr.fg = defaultfg;
			break;
		case 49: /* set background color to default */
			term.c.attr.bg = defaultbg;
			break;
		case 59:
			term.c.attr.ul = 0;
			break;
		default:
			if (BETWEEN(attr[i], 30, 37)) {
				term.c.attr.fg = attr[i] - 30;
			} else if (BETWEEN(attr[i], 40, 47)) {
				term.c.attr.bg = attr[i] - 40;
			} else if (BETWEEN(attr[i], 90, 97)) {
				term.c.attr.fg = attr[i] - 90 + 8;
			} else if (BETWEEN(attr[i], 100, 107)) {
				term.c.attr.bg = attr[i] - 100 + 8;
			} else {
				fprintf(stderr,
					"erresc(default): gfx attr %d unknown\n",
					attr[i]);
				csidump();
			}
			break;
		}
	}
}

void
tsetscroll(int t, int b)
{
	int temp;

	LIMIT(t, 0, term.row-1);
	LIMIT(b, 0, term.row-1);
	if (t > b) {
		temp = t;
		t = b;
		b = temp;
	}
	term.top = t;
	term.bot = b;
}

void
tsetmode(int priv, int set, const int *args, int narg)
{
	int alt; const int *lim;

	for (lim = args + narg; args < lim; ++args) {
		if (priv) {
			switch (*args) {
			case 1: /* DECCKM -- Cursor key */
				xsetmode(set, MODE_APPCURSOR);
				break;
			case 5: /* DECSCNM -- Reverse video */
				xsetmode(set, MODE_REVERSE);
				break;
			case 6: /* DECOM -- Origin */
				MODBIT(term.c.state, set, CURSOR_ORIGIN);
				tmoveato(0, 0);
				break;
			case 7: /* DECAWM -- Auto wrap */
				MODBIT(term.mode, set, MODE_WRAP);
				break;
			case 0:  /* Error (IGNORED) */
			case 2:  /* DECANM -- ANSI/VT52 (IGNORED) */
			case 3:  /* DECCOLM -- Column  (IGNORED) */
			case 4:  /* DECSCLM -- Scroll (IGNORED) */
			case 8:  /* DECARM -- Auto repeat (IGNORED) */
			case 18: /* DECPFF -- Printer feed (IGNORED) */
			case 19: /* DECPEX -- Printer extent (IGNORED) */
			case 42: /* DECNRCM -- National characters (IGNORED) */
			case 12: /* att610 -- Start blinking cursor (IGNORED) */
				break;
			case 25: /* DECTCEM -- Text Cursor Enable Mode */
				xsetmode(!set, MODE_HIDE);
				break;
			case 9:    /* X10 mouse compatibility mode */
				xsetmode(0, MODE_MOUSE);
				xsetmode(set, MODE_MOUSEX10);
				break;
			case 1000: /* 1000: report button press */
				xsetmode(0, MODE_MOUSE);
				xsetmode(set, MODE_MOUSEBTN);
				break;
			case 1002: /* 1002: report motion on button press */
				xsetmode(0, MODE_MOUSE);
				xsetmode(set, MODE_MOUSEMOTION);
				break;
			case 1003: /* 1003: enable all mouse motions */
				xsetmode(0, MODE_MOUSE);
				xsetmode(set, MODE_MOUSEMANY);
				break;
			case 1004: /* 1004: send focus events to tty */
				xsetmode(set, MODE_FOCUS);
				break;
			case 1006: /* 1006: extended reporting mode */
				xsetmode(set, MODE_MOUSESGR);
				break;
			case 1034: /* 1034: enable 8-bit mode for keyboard input */
				xsetmode(set, MODE_8BIT);
				break;
			case 1049: /* swap screen & set/restore cursor as xterm */
				if (!allowaltscreen)
					break;
				tcursor((set) ? CURSOR_SAVE : CURSOR_LOAD);
				/* FALLTHROUGH */
			case 47: /* swap screen buffer */
			case 1047: /* swap screen buffer */
				if (!allowaltscreen)
					break;
				alt = IS_SET(MODE_ALTSCREEN);
				if (alt) {
					imgclear(&term.graphics[1],1);
					tclearregion(0, 0, term.col-1,
							term.row-1);
				}
				if (set ^ alt) /* set is always 1 or 0 */
					tswapscreen();
				if (*args != 1049)
					break;
				/* FALLTHROUGH */
			case 1048: /* save/restore cursor (like DECSC/DECRC) */
				tcursor((set) ? CURSOR_SAVE : CURSOR_LOAD);
				break;
			case 2031: /* color palette update notifications */
				MODBIT(term.mode, set, MODE_THEME);
				break;
			case 2026: /* synchronized output */
				xsyncupdate(set);
				break;
			case 2004: /* 2004: bracketed paste mode */
				xsetmode(set, MODE_BRCKTPASTE);
				break;
			/* Not implemented mouse modes. See comments there. */
			case 1001: /* mouse highlight mode; can hang the
				      terminal by design when implemented. */
			case 1005: /* UTF-8 mouse mode; will confuse
				      applications not supporting UTF-8
				      and luit. */
			case 1015: /* urxvt mangled mouse mode; incompatible
				      and can be mistaken for other control
				      codes. */
				break;
			default:
				fprintf(stderr,
					"erresc: unknown private set/reset mode %d\n",
					*args);
				break;
			}
		} else {
			switch (*args) {
			case 0:  /* Error (IGNORED) */
				break;
			case 2:
				xsetmode(set, MODE_KBDLOCK);
				break;
			case 4:  /* IRM -- Insertion-replacement */
				MODBIT(term.mode, set, MODE_INSERT);
				break;
			case 12: /* SRM -- Send/Receive */
				MODBIT(term.mode, !set, MODE_ECHO);
				break;
			case 20: /* LNM -- Linefeed/new line */
				MODBIT(term.mode, set, MODE_CRLF);
				break;
			default:
				fprintf(stderr,
					"erresc: unknown set/reset mode %d\n",
					*args);
				break;
			}
		}
	}
}

int
tkeyflags(void)
{
	KeyStack *s = &term.keys[!!IS_SET(MODE_ALTSCREEN)];
	return s->flags[s->top];
}

static void
keymode(void)
{
	KeyStack *s = &term.keys[!!IS_SET(MODE_ALTSCREEN)];
	int arg = csiescseq.arg[0], flags = MAX(arg, 0) & KEY_FLAGS;
	switch (csiescseq.priv) {
	case 1: {
		char reply[16];
		int n = snprintf(reply, sizeof reply, "\033[?%du", tkeyflags());
		ttywrite(reply, n, 0);
		break;
	}
	case '>':
		if (s->top == LEN(s->flags)-1)
			memmove(s->flags, s->flags+1, s->top);
		else
			++s->top;
		s->flags[s->top] = flags;
		break;
	case '<':
		arg = MAX(1, arg);
		if (arg > s->top)
			s->flags[s->top = 0] = 0;
		else
			s->top -= arg;
		break;
	case '=':
		switch (csiescseq.narg < 2 ? 1 : csiescseq.arg[1]) {
		case 1: s->flags[s->top] = flags; break;
		case 2: s->flags[s->top] |= flags; break;
		case 3: s->flags[s->top] &= ~flags; break;
		}
		break;
	}
}

void
treporttheme(int query)
{
	if (query || IS_SET(MODE_THEME))
		ttywrite(xpreferdark() ? "\033[?997;1n" : "\033[?997;2n", 9, 0);
}

void
csihandle(void)
{
	char buf[40];
	int len;

	switch (csiescseq.mode[0]) {
	default:
	unknown:
		fprintf(stderr, "erresc: unknown csi ");
		csidump();
		/* die(""); */
		break;
	case '$': /* DECRQM */
		if (!csiescseq.priv || csiescseq.mode[1] != 'p' || csiescseq.narg != 1)
			goto unknown;
		int mode = csiescseq.arg[0], active;
		if (mode == 2026) active = xsyncactive();
		else if (mode == 2031) active = IS_SET(MODE_THEME);
		else goto unknown;
		len = snprintf(buf, sizeof(buf), "\033[?%d;%d$y", mode, active ? 1 : 2);
		ttywrite(buf, len, 0);
		break;
	case '@': /* ICH -- Insert <n> blank char */
		DEFAULT(csiescseq.arg[0], 1);
		tinsertblank(csiescseq.arg[0]);
		break;
	case 'A': /* CUU -- Cursor <n> Up */
		DEFAULT(csiescseq.arg[0], 1);
		tmoveto(term.c.x, term.c.y-csiescseq.arg[0]);
		break;
	case 'B': /* CUD -- Cursor <n> Down */
	case 'e': /* VPR --Cursor <n> Down */
		DEFAULT(csiescseq.arg[0], 1);
		tmoveto(term.c.x, term.c.y+csiescseq.arg[0]);
		break;
	case 'i': /* MC -- Media Copy */
		switch (csiescseq.arg[0]) {
		case 0:
			tdump();
			break;
		case 1:
			tdumpline(term.c.y);
			break;
		case 2:
			tdumpsel();
			break;
		case 4:
			term.mode &= ~MODE_PRINT;
			break;
		case 5:
			term.mode |= MODE_PRINT;
			break;
		}
		break;
	case 'c': /* DA -- Device Attributes */
		if (csiescseq.arg[0] == 0)
			ttywrite(vtiden, strlen(vtiden), 0);
		break;
	case 'b': /* REP -- if last char is printable print it <n> more times */
		LIMIT(csiescseq.arg[0], 1, 65535);
		if (term.lastc)
			while (csiescseq.arg[0]-- > 0)
				tputc(term.lastc);
		break;
	case 'C': /* CUF -- Cursor <n> Forward */
	case 'a': /* HPR -- Cursor <n> Forward */
		DEFAULT(csiescseq.arg[0], 1);
		tmoveto(term.c.x+csiescseq.arg[0], term.c.y);
		break;
	case 'D': /* CUB -- Cursor <n> Backward */
		DEFAULT(csiescseq.arg[0], 1);
		tmoveto(term.c.x-csiescseq.arg[0], term.c.y);
		break;
	case 'E': /* CNL -- Cursor <n> Down and first col */
		DEFAULT(csiescseq.arg[0], 1);
		tmoveto(0, term.c.y+csiescseq.arg[0]);
		break;
	case 'F': /* CPL -- Cursor <n> Up and first col */
		DEFAULT(csiescseq.arg[0], 1);
		tmoveto(0, term.c.y-csiescseq.arg[0]);
		break;
	case 'g': /* TBC -- Tabulation clear */
		switch (csiescseq.arg[0]) {
		case 0: /* clear current tab stop */
			term.tabs[term.c.x] = 0;
			break;
		case 3: /* clear all the tabs */
			memset(term.tabs, 0, term.col * sizeof(*term.tabs));
			break;
		default:
			goto unknown;
		}
		break;
	case 'G': /* CHA -- Move to <col> */
	case '`': /* HPA */
		DEFAULT(csiescseq.arg[0], 1);
		tmoveto(csiescseq.arg[0]-1, term.c.y);
		break;
	case 'H': /* CUP -- Move to <row> <col> */
	case 'f': /* HVP */
		DEFAULT(csiescseq.arg[0], 1);
		DEFAULT(csiescseq.arg[1], 1);
		tmoveato(csiescseq.arg[1]-1, csiescseq.arg[0]-1);
		break;
	case 'I': /* CHT -- Cursor Forward Tabulation <n> tab stops */
		DEFAULT(csiescseq.arg[0], 1);
		tputtab(csiescseq.arg[0]);
		break;
	case 'J': /* ED -- Clear screen */
		switch (csiescseq.arg[0]) {
		case 0: /* below */
			tclearregion(term.c.x, term.c.y, term.col-1, term.c.y);
			if (term.c.y < term.row-1) {
				tclearregion(0, term.c.y+1, term.col-1,
						term.row-1);
			}
			break;
		case 1: /* above */
			if (term.c.y > 0)
				tclearregion(0, 0, term.col-1, term.c.y-1);
			tclearregion(0, term.c.y, term.c.x, term.c.y);
			break;
		case 3: /* ED 3: erase saved lines, not the live screen */
			if (!IS_SET(MODE_ALTSCREEN)) clearhistory();
			break;
		case 2: /* all */
			imgclear(&term.graphics[IS_SET(MODE_ALTSCREEN)],0);
			tclearregion(0, 0, term.col-1, term.row-1);
			break;
		default:
			goto unknown;
		}
		break;
	case 'K': /* EL -- Clear line */
		switch (csiescseq.arg[0]) {
		case 0: /* right */
			tclearregion(term.c.x, term.c.y, term.col-1,
					term.c.y);
			break;
		case 1: /* left */
			tclearregion(0, term.c.y, term.c.x, term.c.y);
			break;
		case 2: /* all */
			tclearregion(0, term.c.y, term.col-1, term.c.y);
			break;
		}
		break;
	case 'S': /* SU -- Scroll <n> line up */
		if (csiescseq.priv) break;
		DEFAULT(csiescseq.arg[0], 1);
		tscrollup(term.top, csiescseq.arg[0], 1);
		break;
	case 'T': /* SD -- Scroll <n> line down */
		DEFAULT(csiescseq.arg[0], 1);
		tscrolldown(term.top, csiescseq.arg[0]);
		break;
	case 'L': /* IL -- Insert <n> blank lines */
		DEFAULT(csiescseq.arg[0], 1);
		tinsertblankline(csiescseq.arg[0]);
		break;
	case 'l': /* RM -- Reset Mode */
		tsetmode(csiescseq.priv, 0, csiescseq.arg, csiescseq.narg);
		break;
	case 'M': /* DL -- Delete <n> lines */
		DEFAULT(csiescseq.arg[0], 1);
		tdeleteline(csiescseq.arg[0]);
		break;
	case 'X': /* ECH -- Erase <n> char */
		DEFAULT(csiescseq.arg[0], 1);
		tclearregion(term.c.x, term.c.y,
				term.c.x + csiescseq.arg[0] - 1, term.c.y);
		break;
	case 'P': /* DCH -- Delete <n> char */
		DEFAULT(csiescseq.arg[0], 1);
		tdeletechar(csiescseq.arg[0]);
		break;
	case 'Z': /* CBT -- Cursor Backward Tabulation <n> tab stops */
		DEFAULT(csiescseq.arg[0], 1);
		tputtab(-csiescseq.arg[0]);
		break;
	case 'd': /* VPA -- Move to <row> */
		DEFAULT(csiescseq.arg[0], 1);
		tmoveato(term.c.x, csiescseq.arg[0]-1);
		break;
	case 'h': /* SM -- Set terminal mode */
		tsetmode(csiescseq.priv, 1, csiescseq.arg, csiescseq.narg);
		break;
	case 'm': /* SGR -- Terminal attribute (color) */
		tsetattr();
		break;
	case 'n': /* DSR -- Device Status Report */
		if (csiescseq.priv && csiescseq.arg[0] == 996 && csiescseq.narg == 1) {
			treporttheme(1);
			break;
		}
		switch (csiescseq.arg[0]) {
		case 5: /* Status Report "OK" `0n` */
			ttywrite("\033[0n", sizeof("\033[0n") - 1, 0);
			break;
		case 6: /* Report Cursor Position (CPR) "<row>;<column>R" */
			len = snprintf(buf, sizeof(buf), "\033[%i;%iR",
			               term.c.y+1, term.c.x+1);
			ttywrite(buf, len, 0);
			break;
		default:
			goto unknown;
		}
		break;
	case 'r': /* DECSTBM -- Set Scrolling Region */
		if (csiescseq.priv) {
			goto unknown;
		} else {
			DEFAULT(csiescseq.arg[0], 1);
			DEFAULT(csiescseq.arg[1], term.row);
			tsetscroll(csiescseq.arg[0]-1, csiescseq.arg[1]-1);
			tmoveato(0, 0);
		}
		break;
	case 's': /* DECSC -- Save cursor position (ANSI.SYS) */
		tcursor(CURSOR_SAVE);
		break;
	case 't': /* XTWINOPS */
		if (csiescseq.priv || csiescseq.mode[1])
			goto unknown;
		switch (csiescseq.arg[0]) {
		case 22:
		case 23:
			if (csiescseq.narg > 3 || !BETWEEN(csiescseq.arg[1], 0, 2) || csiescseq.arg[2])
				goto unknown;
			xstacktitle(csiescseq.arg[0] == 22, csiescseq.arg[1]);
			break;
		case 14:
		case 16:
			if (csiescseq.narg != 1)
				goto unknown;
			xreportpixels(csiescseq.arg[0] == 16);
			break;
		case 18:
			if (csiescseq.narg != 1)
				goto unknown;
			len = snprintf(buf, sizeof buf, "\033[8;%d;%dt", term.row, term.col);
			ttywrite(buf, len, 0);
			break;
		default:
			goto unknown;
		}
		break;
	case 'u':
		if (csiescseq.priv)
			keymode();
		else /* DECRC -- Restore cursor position (ANSI.SYS) */
			tcursor(CURSOR_LOAD);
		break;
	case ' ':
		switch (csiescseq.mode[1]) {
		case 'q': /* DECSCUSR -- Set Cursor Style */
			if (xsetcursor(csiescseq.arg[0]))
				goto unknown;
			break;
		default:
			goto unknown;
		}
		break;
	}
}

void
csidump(void)
{
	size_t i;
	uint c;

	fprintf(stderr, "ESC[");
	for (i = 0; i < csiescseq.len; i++) {
		c = csiescseq.buf[i] & 0xff;
		if (isprint(c)) {
			putc(c, stderr);
		} else if (c == '\n') {
			fprintf(stderr, "(\\n)");
		} else if (c == '\r') {
			fprintf(stderr, "(\\r)");
		} else if (c == 0x1b) {
			fprintf(stderr, "(\\e)");
		} else {
			fprintf(stderr, "(%02x)", c);
		}
	}
	putc('\n', stderr);
}

void
csireset(void)
{
	memset(&csiescseq, 0, sizeof(csiescseq));
}

void
osc_color_response(int num, int index, int is_osc4)
{
	int n;
	char buf[32];
	unsigned char r, g, b;

	if (xgetcolor(is_osc4 ? num : index, &r, &g, &b)) {
		fprintf(stderr, "erresc: failed to fetch %s color %d\n",
		        is_osc4 ? "osc4" : "osc",
		        is_osc4 ? num : index);
		return;
	}

	n = snprintf(buf, sizeof buf, "\033]%s%d;rgb:%02x%02x/%02x%02x/%02x%02x\007",
	             is_osc4 ? "4;" : "", num, r, r, g, g, b, b);
	if (n < 0 || n >= sizeof(buf)) {
		fprintf(stderr, "error: %s while printing %s response\n",
		        n < 0 ? "snprintf failed" : "truncation occurred",
		        is_osc4 ? "osc4" : "osc");
	} else {
		ttywrite(buf, n, 1);
	}
}

static int
sgrreportcolor(char *p, int op, uint32_t c)
{
	if (IS_TRUECOL(c))
		return sprintf(p, ";%d:2::%u:%u:%u", op, (c >> 16) & 255, (c >> 8) & 255, c & 255);
	return sprintf(p, ";%d:5:%u", op, c);
}

static void
sgrreport(void)
{
	const Glyph *g = &term.c.attr;
	/* Fixed flags and three colors of at most 18 bytes each. */
	char buf[96] = "\033P1$r0", *p = buf + strlen(buf);
	static const ushort flags[] = {ATTR_BOLD, ATTR_FAINT, ATTR_ITALIC, 0,
	                              ATTR_BLINK, 0, ATTR_REVERSE, ATTR_INVISIBLE, ATTR_STRUCK};
	for (size_t i = 0; i < LEN(flags); ++i)
		if (g->mode & flags[i]) p += sprintf(p, ";%zu", i+1);
	if (g->mode & ATTR_ULMASK) p += sprintf(p, ";4:%d", (g->mode & ATTR_ULMASK) / ATTR_UNDERLINE);
	if (g->fg != defaultfg) p += sgrreportcolor(p, 38, g->fg);
	if (g->bg != defaultbg) p += sgrreportcolor(p, 48, g->bg);
	if (g->ul) p += sgrreportcolor(p, 58, g->ul-1);
	memcpy(p, "m\033\\", 3);
	ttywrite(buf, p-buf+3, 0);
}

void
strhandle(void)
{
	char *p = NULL, *dec;
	int j, narg, par;
	const struct { int idx; char *str; } osc_table[] = {
		{ defaultfg, "foreground" },
		{ defaultbg, "background" },
		{ defaultcs, "cursor" }
	};

	term.esc &= ~(ESC_STR_END|ESC_STR);
	/* Inspect the complete request before strparse splits it at semicolons. */
	if (strescseq.type == 'P') {
		if (strescseq.len >= 2 && !memcmp(strescseq.buf, "$q", 2)) {
			if (strescseq.len == 3 && strescseq.buf[2] == 'm') sgrreport();
			else ttywrite("\033P0$r\033\\", 7, 0);
		}
		return;
	}
	strescseq.buf[strescseq.len] = '\0';
	if (strescseq.type == '_') {
		Graphics *g = &term.graphics[IS_SET(MODE_ALTSCREEN)];
		if (strescseq.discarded) imgabort(g);
		else if (strescseq.buf[0] == 'G') {
			int x = term.c.x, y = term.c.y;
			imgcommand(g,strescseq.buf+1,&x,&y,term.row);
			if (x!=term.c.x || y!=term.c.y) tmoveto(x,y);
		}
		return;
	}
	switch (strescseq.type) {
	case ']': /* OSC -- Operating System Command */
		par = atoi(strescseq.buf);
		if (BETWEEN(par, 0, 2)) {
			/* Everything after the first separator is literal title text. */
			if ((p = strchr(strescseq.buf, ';'))) {
				if (par != 1) xsettitle(p + 1);
				if (par != 2) xseticontitle(p + 1);
			}
			return;
		}
		strparse();
		narg = strescseq.narg;
		switch (par) {
		case 52: /* Write CLIPBOARD only; never answer read requests. */
			if (narg == 3 && (!*strescseq.args[1] || strchr(strescseq.args[1], 'c')) &&
			    strcmp(strescseq.args[2], "?") && (dec = base64dec(strescseq.args[2])))
				xsetclipboard(dec);
			return;
		case 10: /* set dynamic VT100 text foreground color */
		case 11: /* set dynamic VT100 text background color */
		case 12: /* set dynamic text cursor color */
			if (narg < 2)
				break;
			p = strescseq.args[1];
			if ((j = par - 10) < 0 || j >= LEN(osc_table))
				break; /* shouldn't be possible */

			if (!strcmp(p, "?")) {
				osc_color_response(par, osc_table[j].idx, 0);
			} else if (xsetcolorname(osc_table[j].idx, p)) {
				fprintf(stderr, "erresc: invalid %s color: %s\n",
				        osc_table[j].str, p);
			} else {
				tfulldirt();
			}
			return;
		case 4: /* color set */
			if (narg < 3)
				break;
			p = strescseq.args[2];
			/* FALLTHROUGH */
		case 104: /* color reset */
			j = (narg > 1) ? atoi(strescseq.args[1]) : -1;

			if (p && !strcmp(p, "?")) {
				osc_color_response(j, 0, 1);
			} else if (xsetcolorname(j, p)) {
				if (par == 104 && narg <= 1) {
					xloadcols();
					tfulldirt();
					return; /* color reset without parameter */
				}
				fprintf(stderr, "erresc: invalid color j=%d, p=%s\n",
				        j, p ? p : "(null)");
			} else {
				/*
				 * TODO if defaultbg color is changed, borders
				 * are dirty
				 */
				tfulldirt();
			}
			return;
		case 110: /* reset dynamic VT100 text foreground color */
		case 111: /* reset dynamic VT100 text background color */
		case 112: /* reset dynamic text cursor color */
			if (narg != 1)
				break;
			if ((j = par - 110) < 0 || j >= LEN(osc_table))
				break; /* shouldn't be possible */
			if (xsetcolorname(osc_table[j].idx, NULL)) {
				fprintf(stderr, "erresc: %s color not found\n", osc_table[j].str);
			} else {
				tfulldirt();
			}
			return;
		}
		break;
	case 'k': /* old title set compatibility */
		xsettitle(strescseq.buf);
		return;
	case '^': /* PM -- Privacy Message */
		return;
	}

	fprintf(stderr, "erresc: unknown str ");
	strdump();
}

void
strparse(void)
{
	int c;
	char *p = strescseq.buf;

	strescseq.narg = 0;

	if (*p == '\0')
		return;

	while (strescseq.narg < STR_ARG_SIZ) {
		strescseq.args[strescseq.narg++] = p;
		while ((c = *p) != ';' && c != '\0')
			++p;
		if (c == '\0')
			return;
		*p++ = '\0';
	}
}

void
strdump(void)
{
	size_t i;
	uint c;

	fprintf(stderr, "ESC%c", strescseq.type);
	for (i = 0; i < strescseq.len; i++) {
		c = strescseq.buf[i] & 0xff;
		if (c == '\0') {
			putc('\n', stderr);
			return;
		} else if (isprint(c)) {
			putc(c, stderr);
		} else if (c == '\n') {
			fprintf(stderr, "(\\n)");
		} else if (c == '\r') {
			fprintf(stderr, "(\\r)");
		} else if (c == 0x1b) {
			fprintf(stderr, "(\\e)");
		} else {
			fprintf(stderr, "(%02x)", c);
		}
	}
	fprintf(stderr, "ESC\\\n");
}

void
strreset(void)
{
	strescseq = (STREscape){
		.buf = xrealloc(strescseq.buf, STR_BUF_SIZ),
		.siz = STR_BUF_SIZ,
	};
}

void
tprinter(char *s, size_t len)
{
	if (iofd != -1 && xwrite(iofd, s, len) < 0) {
		perror("Error writing to output file");
		close(iofd);
		iofd = -1;
	}
}

void
toggleprinter(const Arg *arg)
{
	term.mode ^= MODE_PRINT;
}

void
printscreen(const Arg *arg)
{
	tdump();
}

void
printsel(const Arg *arg)
{
	tdumpsel();
}

void
tdumpsel(void)
{
	char *ptr;

	if ((ptr = getsel())) {
		tprinter(ptr, strlen(ptr));
		free(ptr);
	}
}

void
tdumpline(int n)
{
	char buf[UTF_SIZ];
	const Glyph *bp, *end;

	bp = &term.line[n][0];
	end = &bp[MIN(tlinelen(n), term.col) - 1];
	if (bp != end || bp->u != ' ') {
		for ( ; bp <= end; ++bp)
			tprinter(buf, utf8encode(bp->u, buf));
	}
	tprinter("\n", 1);
}

void
tdump(void)
{
	int i;

	for (i = 0; i < term.row; ++i)
		tdumpline(i);
}

void
tputtab(int n)
{
	uint x = term.c.x;

	if (n > 0) {
		while (x < term.col && n--)
			for (++x; x < term.col && !term.tabs[x]; ++x)
				/* nothing */ ;
	} else if (n < 0) {
		while (x > 0 && n++)
			for (--x; x > 0 && !term.tabs[x]; --x)
				/* nothing */ ;
	}
	term.c.x = LIMIT(x, 0, term.col-1);
}

void
tdefutf8(char ascii)
{
	if (ascii == 'G')
		term.mode |= MODE_UTF8;
	else if (ascii == '@')
		term.mode &= ~MODE_UTF8;
}

void
tdeftran(char ascii)
{
	static char cs[] = "0B";
	static int vcs[] = {CS_GRAPHIC0, CS_USA};
	char *p;

	if ((p = strchr(cs, ascii)) == NULL) {
		fprintf(stderr, "esc unhandled charset: ESC ( %c\n", ascii);
	} else {
		term.trantbl[term.icharset] = vcs[p - cs];
	}
}

void
tdectest(char c)
{
	int x, y;

	if (c == '8') { /* DEC screen alignment test. */
		for (x = 0; x < term.col; ++x) {
			for (y = 0; y < term.row; ++y)
				tsetchar('E', &term.c.attr, x, y);
		}
	}
}

void
tstrsequence(uchar c)
{
	switch (c) {
	case 0x90:   /* DCS -- Device Control String */
		c = 'P';
		break;
	case 0x9f:   /* APC -- Application Program Command */
		c = '_';
		break;
	case 0x9e:   /* PM -- Privacy Message */
		c = '^';
		break;
	case 0x9d:   /* OSC -- Operating System Command */
		c = ']';
		break;
	}
	strreset();
	strescseq.type = c;
	term.esc |= ESC_STR;
}

void
tcontrolcode(uchar ascii)
{
	switch (ascii) {
	case '\t':   /* HT */
		tputtab(1);
		return;
	case '\b':   /* BS */
		tmoveto(term.c.x-1, term.c.y);
		return;
	case '\r':   /* CR */
		tmoveto(0, term.c.y);
		return;
	case '\f':   /* LF */
	case '\v':   /* VT */
	case '\n':   /* LF */
		/* go to first col if the mode is set */
		tnewline(IS_SET(MODE_CRLF));
		return;
	case '\a':   /* BEL */
		if (term.esc & ESC_STR_END) {
			/* backwards compatibility to xterm */
			strhandle();
		} else {
			xbell();
		}
		break;
	case '\033': /* ESC */
		csireset();
		term.esc &= ~(ESC_CSI|ESC_ALTCHARSET|ESC_TEST);
		term.esc |= ESC_START;
		return;
	case '\016': /* SO (LS1 -- Locking shift 1) */
	case '\017': /* SI (LS0 -- Locking shift 0) */
		term.charset = 1 - (ascii - '\016');
		return;
	case '\032': /* SUB */
		tsetchar('?', &term.c.attr, term.c.x, term.c.y);
		/* FALLTHROUGH */
	case '\030': /* CAN */
		csireset();
		break;
	case '\005': /* ENQ (IGNORED) */
	case '\000': /* NUL (IGNORED) */
	case '\021': /* XON (IGNORED) */
	case '\023': /* XOFF (IGNORED) */
	case 0177:   /* DEL (IGNORED) */
		return;
	case 0x80:   /* TODO: PAD */
	case 0x81:   /* TODO: HOP */
	case 0x82:   /* TODO: BPH */
	case 0x83:   /* TODO: NBH */
	case 0x84:   /* TODO: IND */
		break;
	case 0x85:   /* NEL -- Next line */
		tnewline(1); /* always go to first col */
		break;
	case 0x86:   /* TODO: SSA */
	case 0x87:   /* TODO: ESA */
		break;
	case 0x88:   /* HTS -- Horizontal tab stop */
		term.tabs[term.c.x] = 1;
		break;
	case 0x89:   /* TODO: HTJ */
	case 0x8a:   /* TODO: VTS */
	case 0x8b:   /* TODO: PLD */
	case 0x8c:   /* TODO: PLU */
	case 0x8d:   /* TODO: RI */
	case 0x8e:   /* TODO: SS2 */
	case 0x8f:   /* TODO: SS3 */
	case 0x91:   /* TODO: PU1 */
	case 0x92:   /* TODO: PU2 */
	case 0x93:   /* TODO: STS */
	case 0x94:   /* TODO: CCH */
	case 0x95:   /* TODO: MW */
	case 0x96:   /* TODO: SPA */
	case 0x97:   /* TODO: EPA */
	case 0x98:   /* TODO: SOS */
	case 0x99:   /* TODO: SGCI */
		break;
	case 0x9a:   /* DECID -- Identify Terminal */
		ttywrite(vtiden, strlen(vtiden), 0);
		break;
	case 0x9b:   /* TODO: CSI */
	case 0x9c:   /* TODO: ST */
		break;
	case 0x90:   /* DCS -- Device Control String */
	case 0x9d:   /* OSC -- Operating System Command */
	case 0x9e:   /* PM -- Privacy Message */
	case 0x9f:   /* APC -- Application Program Command */
		tstrsequence(ascii);
		return;
	}
	/* only CAN, SUB, \a and C1 chars interrupt a sequence */
	term.esc &= ~(ESC_STR_END|ESC_STR);
}

/*
 * returns 1 when the sequence is finished and it hasn't to read
 * more characters for this sequence, otherwise 0
 */
int
eschandle(uchar ascii)
{
	switch (ascii) {
	case '[':
		term.esc |= ESC_CSI;
		return 0;
	case '#':
		term.esc |= ESC_TEST;
		return 0;
	case '%':
		term.esc |= ESC_UTF8;
		return 0;
	case 'P': /* DCS -- Device Control String */
	case '_': /* APC -- Application Program Command */
	case '^': /* PM -- Privacy Message */
	case ']': /* OSC -- Operating System Command */
	case 'k': /* old title set compatibility */
		tstrsequence(ascii);
		return 0;
	case 'n': /* LS2 -- Locking shift 2 */
	case 'o': /* LS3 -- Locking shift 3 */
		term.charset = 2 + (ascii - 'n');
		break;
	case '(': /* GZD4 -- set primary charset G0 */
	case ')': /* G1D4 -- set secondary charset G1 */
	case '*': /* G2D4 -- set tertiary charset G2 */
	case '+': /* G3D4 -- set quaternary charset G3 */
		term.icharset = ascii - '(';
		term.esc |= ESC_ALTCHARSET;
		return 0;
	case 'D': /* IND -- Linefeed */
		if (term.c.y == term.bot) {
			tscrollup(term.top, 1, 1);
		} else {
			tmoveto(term.c.x, term.c.y+1);
		}
		break;
	case 'E': /* NEL -- Next line */
		tnewline(1); /* always go to first col */
		break;
	case 'H': /* HTS -- Horizontal tab stop */
		term.tabs[term.c.x] = 1;
		break;
	case 'M': /* RI -- Reverse index */
		if (term.c.y == term.top) {
			tscrolldown(term.top, 1);
		} else {
			tmoveto(term.c.x, term.c.y-1);
		}
		break;
	case 'Z': /* DECID -- Identify Terminal */
		ttywrite(vtiden, strlen(vtiden), 0);
		break;
	case 'c': /* RIS -- Reset to initial state */
		clearhistory();
		xsyncupdate(0);
		treset();
		xresettitle();
		xloadcols();
		xresetcursor();
		xsetmode(0, MODE_HIDE);
		xsetmode(0, MODE_BRCKTPASTE);
		break;
	case '=': /* DECPAM -- Application keypad */
		xsetmode(1, MODE_APPKEYPAD);
		break;
	case '>': /* DECPNM -- Normal keypad */
		xsetmode(0, MODE_APPKEYPAD);
		break;
	case '7': /* DECSC -- Save Cursor */
		tcursor(CURSOR_SAVE);
		break;
	case '8': /* DECRC -- Restore Cursor */
		tcursor(CURSOR_LOAD);
		break;
	case '\\': /* ST -- String Terminator */
		if (term.esc & ESC_STR_END)
			strhandle();
		break;
	default:
		fprintf(stderr, "erresc: unknown sequence ESC 0x%02X '%c'\n",
			(uchar) ascii, isprint(ascii)? ascii:'.');
		break;
	}
	return 1;
}

void
tputc(Rune u)
{
	char c[UTF_SIZ];
	int control;
	int width, len;
	Glyph *gp;

	control = ISCONTROL(u);
	if (u < 127 || !IS_SET(MODE_UTF8)) {
		c[0] = u;
		width = len = 1;
	} else {
		len = utf8encode(u, c);
		if (!control && (width = wcwidth(u)) == -1)
			width = 1;
	}

	if (IS_SET(MODE_PRINT))
		tprinter(c, len);

	/*
	 * STR sequence must be checked before anything else
	 * because it uses all following characters until it
	 * receives a ESC, a SUB, a ST or any other C1 control
	 * character.
	 */
	if (term.esc & ESC_STR) {
		if (u == '\a' || u == 030 || u == 032 || u == 033 ||
		   ISCONTROLC1(u)) {
			if (strescseq.type=='_' && (u==030 || u==032))
				imgabort(&term.graphics[IS_SET(MODE_ALTSCREEN)]);
			term.esc &= ~(ESC_START|ESC_STR);
			term.esc |= ESC_STR_END;
			goto check_control_code;
		}

		if (strescseq.type == '_' && (strescseq.discarded ||
		    strescseq.len+len > GRAPHICS_APC_MAX || u == 0)) {
			strescseq.discarded = 1;
			return;
		}
		if (strescseq.len+len >= strescseq.siz) {
			/*
			 * Here is a bug in terminals. If the user never sends
			 * some code to stop the str or esc command, then st
			 * will stop responding. But this is better than
			 * silently failing with unknown characters. At least
			 * then users will report back.
			 *
			 * In the case users ever get fixed, here is the code:
			 */
			/*
			 * term.esc = 0;
			 * strhandle();
			 */
			if (strescseq.siz > (SIZE_MAX - UTF_SIZ) / 2)
				return;
			strescseq.siz *= 2;
			strescseq.buf = xrealloc(strescseq.buf, strescseq.siz);
		}

		memmove(&strescseq.buf[strescseq.len], c, len);
		strescseq.len += len;
		return;
	}

check_control_code:
	/*
	 * Actions of control codes must be performed as soon they arrive
	 * because they can be embedded inside a control sequence, and
	 * they must not cause conflicts with sequences.
	 */
	if (control) {
		/* in UTF-8 mode ignore handling C1 control characters */
		if (IS_SET(MODE_UTF8) && ISCONTROLC1(u))
			return;
		tcontrolcode(u);
		/*
		 * control codes are not shown ever
		 */
		if (!term.esc)
			term.lastc = 0;
		return;
	} else if (term.esc & ESC_START) {
		if (term.esc & ESC_CSI) {
			csiescseq.buf[csiescseq.len++] = u;
			if (BETWEEN(u, 0x40, 0x7E)
					|| csiescseq.len >= \
					sizeof(csiescseq.buf)-1) {
				term.esc = 0;
				csiparse();
				csihandle();
			}
			return;
		} else if (term.esc & ESC_UTF8) {
			tdefutf8(u);
		} else if (term.esc & ESC_ALTCHARSET) {
			tdeftran(u);
		} else if (term.esc & ESC_TEST) {
			tdectest(u);
		} else {
			if (!eschandle(u))
				return;
			/* sequence already finished */
		}
		term.esc = 0;
		/*
		 * All characters which form part of a sequence are not
		 * printed
		 */
		return;
	}
	if (selectedat(term.c.x, term.c.y))
		selclear();

	gp = &term.line[term.c.y][term.c.x];
	if (IS_SET(MODE_WRAP) && (term.c.state & CURSOR_WRAPNEXT)) {
		term.line[term.c.y][term.col-1].mode |= ATTR_WRAP;
		tnewline(1);
		gp = &term.line[term.c.y][term.c.x];
	}

	if (IS_SET(MODE_INSERT) && term.c.x+width < term.col) {
		memmove(gp+width, gp, (term.col - term.c.x - width) * sizeof(Glyph));
		gp->mode &= ~ATTR_WIDE;
	}

	if (term.c.x+width > term.col && term.col > 1) {
		if (IS_SET(MODE_WRAP)) {
			if (gp->u==' ' && !gp->mode) gp->mode |= ATTR_WPAD;
			gp->mode |= ATTR_WRAP;
			tsetdirt(term.c.y,term.c.y);
			tnewline(1);
		} else
			tmoveto(term.col - width, term.c.y);
		gp = &term.line[term.c.y][term.c.x];
	}

	tsetchar(u, &term.c.attr, term.c.x, term.c.y);
	term.lastc = u;

	if (width == 2) {
		gp->mode |= ATTR_WIDE;
		if (term.c.x+1 < term.col) {
			if (gp[1].mode == ATTR_WIDE && term.c.x+2 < term.col) {
				gp[2].u = ' ';
				gp[2].mode &= ~ATTR_WDUMMY;
			}
			gp[1].u = '\0';
			gp[1].mode = ATTR_WDUMMY;
		}
	}
	if (term.c.x+width < term.col) {
		tmoveto(term.c.x+width, term.c.y);
	} else {
		term.c.state |= CURSOR_WRAPNEXT;
	}
}

int
twrite(const char *buf, int buflen, int show_ctrl)
{
	int charsize;
	Rune u;
	int n;

	for (n = 0; n < buflen; n += charsize) {
		if ((uchar)buf[n] >= 0x80 && IS_SET(MODE_UTF8)) {
			/* process a complete multibyte UTF-8 character */
			charsize = utf8decode(buf + n, &u, buflen - n);
			if (charsize == 0)
				break;
		} else {
			u = buf[n] & 0xFF;
			charsize = 1;
		}
		if (show_ctrl && ISCONTROL(u)) {
			if (u & 0x80) {
				u &= 0x7f;
				tputc('^');
				tputc('[');
			} else if (u != '\n' && u != '\r' && u != '\t') {
				u ^= 0x40;
				tputc('^');
			}
		}
		tputc(u);
	}
	if (n)
		xrequestframe();
	return n;
}

static Line
fitline(Line p, int old, int col)
{
	if (old != col) p = xrealloc(p, col*sizeof(Glyph));
	for (int x=old; x<col; ++x) p[x] = emptycell();
	return p;
}

static Line *
rectresize(Line *lines, int col, int row, int shift)
{
	Line *out = xmalloc(row*sizeof(*out));
	for (int i=0; i<shift; ++i) free(lines[i]);
	int n = MIN(row,term.row-shift);
	for (int i=0; i<n; ++i) {
		out[i] = fitline(lines[i+shift],term.col,col);
		if (col<term.col && (out[i][col-1].mode & ATTR_WIDE)) out[i][col-1] = emptycell();
	}
	for (int i=n+shift; i<term.row; ++i) free(lines[i]);
	for (int i=n; i<row; ++i) out[i] = fitline(NULL,0,col);
	free(lines);
	return out;
}

static void
restoremark(TCursor *c, FlowMark m, int top, int row)
{
	c->x = m.nx;
	c->y = m.ny-top; LIMIT(c->y,0,row-1);
	MODBIT(c->state,m.pending,CURSOR_WRAPNEXT);
}

static Line *
mainresize(Line *main, int col, int rows, TCursor *cursor)
{
	History *h = &term.hist;
	int oldlen = h->len, limit = MAX(0,historyrows);
	int selected = sel.ob.x >= 0 && !sel.alt && sel.type == SEL_REGULAR;
	TCursor *saved = &term.saved[0];
	enum { LIVE, SAVED, TOP, VIEW, START, END, NMARKS };
	FlowMark m[NMARKS] = {
		[LIVE]={cursor->x,oldlen+cursor->y,!!(cursor->state & CURSOR_WRAPNEXT)},
		[SAVED]={saved->x,oldlen+saved->y,!!(saved->state & CURSOR_WRAPNEXT)},
		[TOP]={0,oldlen}, [VIEW]={0,oldlen-h->offset},
		[START]={sel.ob.x,selected ? oldlen+sel.ob.y : -1},
		[END]={sel.oe.x,selected ? oldlen+sel.oe.y : -1}
	};
	Flow f = {.col=col,.cap=limit+rows,.stop=INT_MAX};
	f.rows = xmalloc(f.cap*sizeof(*f.rows));
	memset(f.rows,0,f.cap*sizeof(*f.rows));
	int last = MAX(cursor->y,saved->y);
	if (selected) last = MAX(last,MAX(sel.ob.y,sel.oe.y));
	for (int y=term.row-1; y>last; --y) {
		if (rowused(main[y],term.col)) { last=y; break; }
		free(main[y]);
	}
	for (int y=0; y<oldlen; ++y)
		flowrow(&f,h->slots[(h->next-oldlen+y+limit)%limit],y,m,NMARKS,rows);
	for (int y=0; y<=last; ++y) {
		if (y==last) main[y][term.col-1].mode &= ~ATTR_WRAP;
		HistoryRow r = {main[y],term.col,term.col,rowused(main[y],term.col)};
		flowrow(&f,r,oldlen+y,m,NMARKS,rows);
	}
	free(main);
	int top = MAX(f.total-rows, m[TOP].ny-MAX(0,rows-term.row));
	top = MAX(0,MIN(top,m[LIVE].ny));
	int len = MIN(limit,top), first = top-len;
	int offset = h->offset ? top-m[VIEW].ny : 0;
	LIMIT(offset,0,len);
	if (len && !h->slots) h->slots = xmalloc(limit*sizeof(*h->slots));
	if (h->slots) memset(h->slots,0,limit*sizeof(*h->slots));
	for (int i=0; i<len; ++i) h->slots[i] = f.rows[(first+i)%f.cap];
	h->len=len; h->next=len==limit ? 0 : len; h->offset=offset;
	Line *out = xmalloc(rows*sizeof(*out));
	for (int i=0; i<rows; ++i) {
		HistoryRow r = top+i<f.total ? f.rows[(top+i)%f.cap] : (HistoryRow){0};
		out[i] = fitline(r.cells,r.capacity,col);
	}
	for (int i=MAX(0,f.total-f.cap); i<first; ++i) free(f.rows[i%f.cap].cells);
	free(f.rows);
	restoremark(saved,m[SAVED],top,rows); restoremark(cursor,m[LIVE],top,rows);
	if (selected && m[START].ny>=first && m[END].ny>=first &&
	    m[START].ny<f.total && m[END].ny<f.total) {
		sel.ob.x=m[START].nx; sel.ob.y=m[START].ny-top;
		sel.oe.x=m[END].nx; sel.oe.y=m[END].ny-top;
	} else selclear();
	return out;
}

void
tresize(int col, int row)
{
	if (col<1 || row<1) return;
	/* A grid/font change requires a new layout, not a new PNG transfer. */
	imgclear(&term.graphics[0],0);
	imgclear(&term.graphics[1],0);
	if (col==term.col && row==term.row) { tfulldirt(); return; }
	int alt = !!IS_SET(MODE_ALTSCREEN);
	Line **main = alt ? &term.alt : &term.line, **other = alt ? &term.line : &term.alt;
	TCursor *ac = alt ? &term.c : &term.saved[1];
	int shift = MAX(0,ac->y-row+1);
	*other = rectresize(*other,col,row,shift);
	ac->y -= shift; LIMIT(ac->x,0,col-1);
	ac->state &= ~CURSOR_WRAPNEXT;
	LIMIT(term.saved[1].x,0,col-1); LIMIT(term.saved[1].y,0,row-1);
	*main = term.row ? mainresize(*main,col,row,alt ? &term.saved[0] : &term.c)
	                 : rectresize(NULL,col,row,0);
	term.tabs = xrealloc(term.tabs,col*sizeof(*term.tabs));
	for (int x=term.col; x<col; ++x) term.tabs[x] = x>0 && !(x%tabspaces);
	term.dirty = xrealloc(term.dirty,row*sizeof(*term.dirty));
	term.col=col; term.row=row; tsetscroll(0,row-1);
	if (sel.ob.x>=0 && !alt) selnormalize();
	tfulldirt();


}

void
draw(void)
{
	int cx = term.c.x, ocx = term.ocx, ocy = term.ocy, y;
	if (!xstartdraw(term.dirty, term.row))
		return;

	/* adjust cursor position */
	if (cx > 0 && (term.line[term.c.y][cx].mode & ATTR_WDUMMY))
		cx--;

	for (y = 0; y < term.row; ++y)
		if (term.dirty[y] == 1)
			xdrawline(lineat(y-viewoffset()), y);
	if (!viewoffset()) {
		xdrawcursor(cx, term.c.y, term.line[term.c.y][cx], cx != ocx || term.c.y != ocy);
		term.dirty[term.c.y] = 1;
	}
	term.ocx = cx;
	term.ocy = term.c.y;
	xfinishdraw(term.dirty, term.row, &term.graphics[IS_SET(MODE_ALTSCREEN)],viewoffset());
	memset(term.dirty, 0, term.row * sizeof(*term.dirty));
	if (ocx != term.ocx || ocy != term.ocy)
		xximspot(term.ocx, term.ocy);
}

void
redraw(void)
{
	tfulldirt();
	xrequestframe();
}
