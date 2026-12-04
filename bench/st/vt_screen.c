/* Exercise the parser and screen without publishing a test-only production API. */
#include <locale.h>
#include <X11/Xlib.h>
#include "../../keyboard.h"
#include "../../st.c"

static const char *scenario;

#define CHECK(expr) do { if (!(expr)) \
	die("%s:%d: %s\n", scenario, __LINE__, #expr); } while (0)

static void
feed(const char *s)
{
	int n = strlen(s);
	CHECK(twrite(s, n, 0) == n);
}

/* Check every cell, including the blank suffix, not just a row prefix. */
static void
row(int y, const char *s)
{
	CHECK(y >= 0 && y < term.row && strlen(s) <= (size_t)term.col);
	for (int x = 0; x < term.col; ++x) {
		Rune want = *s ? (unsigned char)*s++ : ' ';
		if (term.line[y][x].u != want)
			die("%s: (%d,%d) expected U+%04X, got U+%04X\n",
			    scenario, x, y, want, term.line[y][x].u);
	}
}

static void
copied(int x, int y, const char *expected)
{
	selstart(0, 0, 0);
	selextend(x, y, SEL_REGULAR, 0);
	selextend(x, y, SEL_REGULAR, 1);
	char *s = getsel();
	CHECK(s && !strcmp(s, expected));
	free(s);
	selclear();
}

static void
key_buffer(void)
{
	/* An XIM commit without a physical key needs no X server. */
	XKeyEvent e = {0};
	const char text[] = "é\320\271", want[] = "\033[0;1;233:1081u";
	char out[128], untouched[128];
	memset(out, '!', sizeof out);
	memcpy(untouched, out, sizeof out);
	CHECK(!kittykey(&e, KEY_PRESS, NoSymbol, text, sizeof text-1, KEY_ALL|KEY_TEXT, out, 4));
	CHECK(!memcmp(out, untouched, sizeof out));
	int need = kittybufsize(sizeof text-1);
	CHECK(need > 4 && (size_t)need <= sizeof out);
	CHECK(!kittybufsize(-1) && !kittybufsize(INT_MAX));
	CHECK(!kittykey(&e, KEY_PRESS, NoSymbol, text, sizeof text-1, KEY_ALL|KEY_TEXT, out, need-1));
	CHECK(!memcmp(out, untouched, sizeof out));
	CHECK(kittykey(&e, KEY_PRESS, NoSymbol, text, sizeof text-1, KEY_ALL|KEY_TEXT, out, need) == sizeof want-1);
	CHECK(!memcmp(out, want, sizeof want-1));
}

static void
boxdraw_copy(void)
{
	/* Soft wrap in the middle of the sample; selection must keep its UTF-8. */
	const char *text = "╭─╮ ░▒▓ █ ⠋ ⣀⣿";
	tnew(8, 4);
	feed(text);
	copied(5, 1, text);
	feed("\033[2;6H\033[K");  /* Last Braille cell now has no neighbor. */
	copied(4, 1, "╭─╮ ░▒▓ █ ⠋ ⣀");
}

static void
delayed_wrap(void)
{
	tnew(4, 4);
	feed("abcd");
	CHECK(term.c.x == 3 && term.c.y == 0);
	feed("\033[31m");                 /* SGR must not consume pending wrap */
	feed("e\r\nEND");
	row(0, "abcd"); row(1, "e"); row(2, "END");
	copied(2, 2, "abcde\nEND");
	feed("\033[H1234\rZ");            /* CR cancels pending wrap */
	row(0, "Z234"); row(1, "e");
}

static void
wide_edge(void)
{
	tnew(4, 3);
	feed("abc界");                    /* width 2 won't fit at x=3 */
	row(0, "abc");
	CHECK(term.line[1][0].u == 0x754c && (term.line[1][0].mode & ATTR_WIDE));
	CHECK(term.line[1][1].mode & ATTR_WDUMMY);
	feed("\033[2;2HX");              /* overwrite the second half */
	row(1, " X");
	CHECK(!(term.line[1][0].mode & ATTR_WIDE));
	CHECK(!(term.line[1][1].mode & ATTR_WDUMMY));
	feed("\033[2;3H界!");             /* fits exactly; next char wraps */
	CHECK(term.line[1][2].u == 0x754c && (term.line[1][2].mode & ATTR_WIDE));
	CHECK(term.line[1][3].mode & ATTR_WDUMMY);
	row(2, "!");
}

static void
scroll_region(void)
{
	tnew(5, 5);
	feed("HEAD\r\nA\r\nB\r\nC\r\nFOOT\033[2;4r\033[4;1H\nD");
	row(0,"HEAD"); row(1,"B"); row(2,"C"); row(3,"D"); row(4,"FOOT");
	feed("\033[2;1H\033[L");          /* insert, then delete within the margins */
	row(0,"HEAD"); row(1,""); row(2,"B"); row(3,"C"); row(4,"FOOT");
	feed("\033[M");
	row(0,"HEAD"); row(1,"B"); row(2,"C"); row(3,""); row(4,"FOOT");
}

static void
alt_roundtrip(void)
{
	tnew(6, 3);
	feed("main\033[?1049h\033[HALT\r\n1\r\n2\r\n3");
	row(0,"1"); row(1,"2"); row(2,"3");
	feed("\033[?1049l!");             /* cursor as well as main screen restored */
	row(0,"main!"); row(1,""); row(2,"");
}

/* A height of 4 keeps the entire transcript visible at 40 columns. At 3,
 * exactly its first physical row goes into history before the first resize. */
static void
reflow(int h)
{
	char text[121], expected[128], segment[81];
	for (int i = 0; i < 120; ++i) text[i] = 'a' + i%26;
	text[120] = '\0';
	snprintf(expected, sizeof(expected), "%s\nEND", text);
	tnew(40, h); feed(text); feed("\r\nEND");
	if (h == 4) copied(2, 3, expected);
	for (int pass = 0; pass < 2; ++pass) {
		tresize(80, h);
		memcpy(segment, text, 80); segment[80] = '\0';
		row(0,segment); row(1,text+80); row(2,"END"); copied(2,2,expected);
		tresize(40, h);
		for (int y = 0; y < h-1; ++y) {
			memcpy(segment, text+(4-h+y)*40, 40); segment[40] = '\0';
			row(y,segment);
		}
		row(h-1,"END");
	}
}

static void
scrollback(void)
{
	historyrows = 3;
	tnew(8,3);
	CHECK(!term.hist.slots);
	feed("A\r\nB\r\nC\r\nD\r\nE");
	CHECK(term.hist.len == 2 && thistorypage(1));
	CHECK(lineat(-viewoffset())[0].u == 'A');
	selstart(0,0,0); selextend(0,1,SEL_REGULAR,0); selextend(0,1,SEL_REGULAR,1);
	feed("\r\nF");
	char *s = getsel(); CHECK(s && !strcmp(s,"A\nB")); free(s);
	CHECK(viewoffset() == 3 && lineat(-3)[0].u == 'A');
	Line oldest = lineat(-3);
	feed("\r\nG");
	CHECK(term.line[2] == oldest && lineat(-3)[0].u == 'B');
	CHECK(!getsel()); /* selected A was evicted */
	feed("\033[?1049h1\r\n2\r\n3\r\n4");
	CHECK(!thistorypage(1) && !viewoffset() && term.hist.len == 3);
	feed("\033[?1049l"); CHECK(lineat(-viewoffset())[0].u == 'B');
	thistorybottom(); row(2,"G");
	feed("\033[3J"); CHECK(!term.hist.len && !term.hist.slots); row(2,"G");
	feed("\033[1;2r\033[2;1H\n\033[r\033[H\033[M");
	CHECK(!term.hist.len); /* margins and explicit line deletion aren't history */
}

static void
reflow_wide(void)
{
	tnew(5, 4); feed("abcd界!\r\nEND");
	tresize(8,4);
	copied(2,1,"abcd界!\nEND");
	CHECK(term.line[0][4].u == 0x754c && (term.line[0][5].mode & ATTR_WDUMMY));
	tresize(5,4); copied(2,2,"abcd界!\nEND");
	CHECK(term.line[1][0].u == 0x754c);
}

static void
reflow_cursor(void)
{
	tnew(5,4); feed("abcde"); tresize(8,4); feed("F"); row(0,"abcdeF");
	feed("GH"); tresize(4,4); feed("I"); row(0,"abcd"); row(1,"eFGH"); row(2,"I");
	feed("\033[?1049h\033[Habcde"); tresize(8,4);
	row(0,"abcd"); row(1,"e"); /* alt stays a rectangular VT canvas */
	feed("\033[?1049l!"); row(1,"I!");
}

static void
reflow_anchor(void)
{
	tnew(4,3); feed("A\r\nbcdefgh\r\nI\r\nJ\r\nK");
	CHECK(thistorypage(1));
	selstart(0,0,0); selextend(2,1,SEL_REGULAR,0); selextend(2,1,SEL_REGULAR,1);
	tresize(8,3);
	CHECK(viewoffset()>0 && lineat(-viewoffset())[0].u=='b');
	char *s=getsel(); CHECK(s && !strcmp(s,"bcdefgh")); free(s);
}

static void
underline(void)
{
	tnew(8, 3);
	feed("\033[58:2::12:34:56;4:1mab\033[24mc\033[4md\033[58:5:256me\033[59mf\033[58;5;0mg\033[0mh");
	Line line = term.line[0];
	CHECK(line[2].mode == 0 && line[2].ul == 0);
	for (int x=0; x<5; ++x) if (x!=2)
		CHECK(line[x].mode == ATTR_UNDERLINE && line[x].ul == 1+TRUECOLOR(12,34,56));
	CHECK(line[5].mode == ATTR_UNDERLINE && line[5].ul == 0);
	CHECK(line[6].ul == 1 && line[7].mode == 0 && !line[7].ul && !term.c.attr.ul);
	feed("\033[H\033[4:3mA\033[4;3mB\033[23;4:4mC\033[4:5mD\033[21mE\033[4:0mF");
	CHECK(line[0].mode == 3*ATTR_UNDERLINE && line[1].mode == (ATTR_UNDERLINE|ATTR_ITALIC));
	CHECK(line[2].mode == 4*ATTR_UNDERLINE && line[3].mode == 5*ATTR_UNDERLINE);
	CHECK(line[4].mode == 2*ATTR_UNDERLINE && line[5].mode == 0);
}

static void
reflow_spans(void)
{
	tnew(12, 6);
	feed("H\r\n\033[1;4:3;58:5:137;31;44mab c界d \033[0m\r\nEND");
	Glyph before[12];
	memcpy(before, term.line[1], sizeof before);
	tresize(5, 6);
	CHECK((term.line[1][4].mode & (ATTR_WRAP|ATTR_WPAD)) == (ATTR_WRAP|ATTR_WPAD));
	CHECK(term.line[2][0].u == 0x754c && term.line[2][4].bg == defaultbg);
	tresize(12, 6);
	for (int x=0; x<12; ++x) {
		Glyph g = term.line[1][x];
		CHECK(g.u == before[x].u && g.mode == before[x].mode);
		/* The invisible wide continuation has no rendered colours. */
		if (!(g.mode & ATTR_WDUMMY)) CHECK(!ATTRCMP(g, before[x]));
	}
}

/* A hard history row can keep its allocation across narrower viewports. */
static void
history_tail(void)
{
	const int widths[] = {11, 3, 9};
	Glyph blank = emptycell();
	tnew(5,3);
	feed("A\033[31m⣿⣿⣿⣿\033[0m\033[2G\033[K\r\nB ⠋\r\nC\r\nD");
	for (size_t i=0; i<LEN(widths); ++i) {
		tresize(widths[i],3);
		CHECK(thistorypage(1) && viewoffset()==1);
		Line saved = lineat(-1);
		CHECK(saved[0].u=='A');
		for (int x=1; x<term.col; ++x)
			CHECK(saved[x].u==blank.u && !ATTRCMP(saved[x],blank));
		CHECK(lineat(0)[2].u==0x280b && !tbrailleneighbor(2,1));
		thistorybottom();
	}
}

static void
reflow_sizes(void)
{
	historyrows=7; tnew(7,4);
	for (int pass=0; pass<80; ++pass) {
		feed("a界\033[32m b  \033[0m\r\n");
		int w=1+(pass*7)%13, h=1+(pass*3)%9;
		tresize(w,h);
		CHECK(term.c.x>=0 && term.c.x<w && term.c.y>=0 && term.c.y<h);
		CHECK(term.hist.len<=historyrows && viewoffset()<=term.hist.len);
		for (int y=-term.hist.len; y<h; ++y) {
			Line l=lineat(y);
			for (int x=0; x<w; ++x) {
				if (l[x].mode & ATTR_WDUMMY) CHECK(x>0 && (l[x-1].mode & ATTR_WIDE));
				if ((l[x].mode & ATTR_WIDE) && w>1) CHECK(x+1<w && (l[x+1].mode & ATTR_WDUMMY));
			}
		}
		if (pass%5==0) { feed("\033[?1049hT"); tresize(w+1,h+1); feed("\033[?1049l"); }
	}
}

static void visible_reflow(void) { reflow(4); }
static void history_reflow(void) { reflow(3); }

static void
visible_url(void)
{
	char uri[URL_MAX];
	const char *want = "https://example.org/a(b)?x=1;y=2";
	tnew(16, 4);
	feed("(https://example.org/a(b)?x=1;y=2).\r\nEND");
	CHECK(!turlat(0, 0, uri));
	CHECK(turlat(1, 1, uri) && !strcmp(uri, want));
	CHECK(!turlat(1, 2, uri));
	feed("\r\nTAIL");
	CHECK(term.hist.len == 1);
	CHECK(turlat(1, 0, uri) && !strcmp(uri, want));
	CHECK(thistoryscroll(1));
	CHECK(turlat(1, 1, uri) && !strcmp(uri, want));
	feed("\033[?1049h\033[Hhttp://example/\r\nnext\r\n\033[8mhttp://hidden");
	CHECK(turlat(0, 0, uri) && !strcmp(uri, "http://example/"));
	CHECK(!turlat(0, 1, uri) && !turlat(0, 2, uri));
	feed("\033[4;1H\033[0mhttp://host/\320\277\321\203\321\202\321\214");
	CHECK(!turlat(2, 3, uri)); /* never open just the ASCII prefix */
}

int
main(int argc, char **argv)
{
	const struct { const char *name; void (*run)(void); int needs_reflow; } cases[] = {
		{"keyboard/buffer", key_buffer, 0},
		{"boxdraw/copy", boxdraw_copy, 0},
		{"delayed-wrap/copy", delayed_wrap, 0}, {"wide-edge", wide_edge, 0},
		{"scroll-region/IL/DL", scroll_region, 0}, {"alt/cursor", alt_roundtrip, 0},
		{"scrollback/viewport/eviction", scrollback, 0},
		{"visible-reflow", visible_reflow, 1}, {"history-reflow", history_reflow, 1}, {"wide-reflow", reflow_wide, 1},
		{"history-tail/braille", history_tail, 1},
		{"underline/color", underline, 0}, {"visible-url", visible_url, 0},
		{"mixed-size-history", reflow_sizes, 1}, {"styled-spans", reflow_spans, 1},
		{"cursor/alt-reflow", reflow_cursor, 1}, {"history-anchor/selection", reflow_anchor, 1},
	};
	int only = argc == 2 && !strcmp(argv[1], "--reflow-only"), failures = 0;
	if (argc != 1 && !only) die("usage: vt-screen [--reflow-only]\n");
	if (!setlocale(LC_CTYPE, "") || wcwidth(0x754c) != 2)
		die("UTF-8 locale required (try LC_ALL=C.UTF-8)\n");
	for (size_t i = 0; i < LEN(cases); ++i) {
		if (only && !cases[i].needs_reflow) continue;
		scenario = cases[i].name;
		pid_t child = fork();
		if (child < 0) die("fork: %s\n", strerror(errno));
		if (!child) { selinit(); cases[i].run(); _exit(0); }
		int status;
		if (waitpid(child, &status, 0) != child) die("waitpid: %s\n", strerror(errno));
		int ok = WIFEXITED(status) && WEXITSTATUS(status) == 0;
		printf("%s %s\n", ok ? "PASS" : "FAIL", scenario); fflush(stdout);
		failures += !ok;
	}
	return failures != 0;
}
