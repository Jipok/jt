/* See LICENSE for license details. */

#include "graphics.h"

enum win_mode {
	MODE_VISIBLE     = 1 << 0,
	MODE_FOCUSED     = 1 << 1,
	MODE_APPKEYPAD   = 1 << 2,
	MODE_MOUSEBTN    = 1 << 3,
	MODE_MOUSEMOTION = 1 << 4,
	MODE_REVERSE     = 1 << 5,
	MODE_KBDLOCK     = 1 << 6,
	MODE_HIDE        = 1 << 7,
	MODE_APPCURSOR   = 1 << 8,
	MODE_MOUSESGR    = 1 << 9,
	MODE_8BIT        = 1 << 10,
	MODE_BLINK       = 1 << 11,
	MODE_FBLINK      = 1 << 12,
	MODE_FOCUS       = 1 << 13,
	MODE_MOUSEX10    = 1 << 14,
	MODE_MOUSEMANY   = 1 << 15,
	MODE_BRCKTPASTE  = 1 << 16,
	MODE_NUMLOCK     = 1 << 17,
	MODE_MOUSE       = MODE_MOUSEBTN|MODE_MOUSEMOTION|MODE_MOUSEX10\
	                  |MODE_MOUSEMANY,
};

void xrequestframe(void);
void xsyncupdate(int);
int xsyncactive(void);
void xbell(void);
void xdrawcursor(int, int, Glyph, int);
void xdrawline(Line, int);
void xfinishdraw(const int *, int, Graphics *, int);
void xloadcols(void);
int xpreferdark(void);
int xsetcolorname(int, const char *);
int xgetcolor(int, unsigned char *, unsigned char *, unsigned char *);
void xreportpixels(int);
void xstacktitle(int, int);
void xresettitle(void);
void xseticontitle(char *);
void xsettitle(char *);
int xsetcursor(int);
void xresetcursor(void);
void xsetmode(int, unsigned int);
void xsetclipboard(char *);
int xstartdraw(int *, int);
void xximspot(int, int);
