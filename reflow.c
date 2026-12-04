/* See LICENSE for license details. */
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <sys/types.h>
#include "st.h"
#include "reflow.h"

Glyph
emptycell(void)
{
	return (Glyph){.u=' ', .fg=defaultfg, .bg=defaultbg};
}

int
rowused(Line line, int n)
{
	while (n && line[n-1].u==' ' && !line[n-1].mode &&
	       line[n-1].fg==defaultfg && line[n-1].bg==defaultbg) --n;
	return n;
}

static void
emit(Flow *f, HistoryRow r)
{
	if (f->total == f->stop) { free(r.cells); return; }
	int i = f->total++ % f->cap;
	free(f->rows[i].cells);
	f->rows[i] = r;
}

static void
finish(Flow *f, int wrap)
{
	/* Cells before x were written by the packer. Only the tail needs filling. */
	Glyph blank = emptycell();
	for (int x = f->x; x < f->col; ++x) f->partial[x] = blank;
	if (wrap) {
		if (f->x < f->col) f->partial[f->x].mode |= ATTR_WPAD;
		f->partial[f->col-1].mode |= ATTR_WRAP;
	}
	emit(f, (HistoryRow){f->partial, f->col, f->col, f->x});
	f->partial = NULL; f->x = 0;
}

static void
space(Flow *f, int width)
{
	if (f->x+width > f->col) finish(f, 1);
	if (!f->partial) f->partial = xmalloc(f->col * sizeof(Glyph));
}

/* Consume one old physical row. Hard breaks seal a row even when empty.
 * Unchanged hard rows can move by pointer; short history needn't be padded
 * to the new width until a consumer actually needs the extra cells. */
void
flowrow(Flow *f, HistoryRow r, int y, FlowMark *m, int nm, int height)
{
	int soft = !!(r.cells[r.width-1].mode & ATTR_WRAP);
	int n = soft ? r.width : r.used, marked = 0;
	if (soft && (r.cells[n-1].mode & ATTR_WPAD)) --n;
	for (int i=0; i<nm; ++i) if (m[i].y == y) {
		marked = 1;
		if (!soft) n = MAX(n, m[i].x); /* cursor in trailing blank space */
	}
	if (!marked && !soft && !f->partial && r.used <= f->col &&
	    !(r.width == 1 && (r.cells[0].mode & ATTR_WIDE))) {
		emit(f,r);
		return;
	}
	for (int x = 0; x <= n;) {
		/* Copy ordinary spans intact (including style and colour). Only the
		 * exceptional cells and anchored rows need individual remapping. */
		if (!marked && x < n) {
			space(f, 1);
			int end = x + MIN(n-x, f->col-f->x), i = x;
			while (i < end && !(r.cells[i].mode &
			       (ATTR_WRAP|ATTR_WPAD|ATTR_WIDE|ATTR_WDUMMY))) ++i;
			if (i > x) {
				memcpy(f->partial+f->x, r.cells+x, (i-x)*sizeof(Glyph));
				f->x += i-x;
				x = i;
				continue;
			}
		}
		int end = x == n;
		Glyph g = !end && x < r.capacity ? r.cells[x] : emptycell();
		int wide = !!(g.mode & ATTR_WIDE);
		int step = wide && x+1<n && x+1<r.capacity && (r.cells[x+1].mode&ATTR_WDUMMY) ? 2 : 1;
		int width = wide && f->col>1 ? 2 : 1;
		space(f,end ? 0 : width);
		if (marked) for (int i=0; i<nm; ++i) {
			if (m[i].y != y || m[i].x < x || (!end && m[i].x >= x+step)) continue;
			int pos = f->x + (end ? 0 : m[i].after ? width : MIN(m[i].x-x,width-1));
			m[i].nx = MIN(pos, f->col-1); m[i].ny = f->total;
			m[i].pending = pos == f->col;
			if (m[i].after && wide && m[i].pending) m[i].nx = f->x;
			if (i==0) f->stop = f->total + height; /* keep live cursor in viewport */
		}
		if (end) break;
		g.mode &= ~(ATTR_WRAP|ATTR_WPAD|ATTR_WDUMMY);
		f->partial[f->x++] = g;
		if (width==2) f->partial[f->x++] = (Glyph){.mode=ATTR_WDUMMY,.fg=g.fg,.bg=g.bg};
		x += step;
	}
	free(r.cells);
	if (!soft) finish(f,0);
}
