/* See LICENSE for license details. */
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/XKBlib.h>
#include <X11/keysym.h>
#include <X11/XF86keysym.h>
#include <xkbcommon/xkbcommon.h>
#include "st.h"
#include "win.h"
#include "keyboard.h"

static struct {
	int valid;
	unsigned alt, super, hyper, meta, caps, num;
	unsigned char base[256], mod[256];
} keymap;

static Bool detectable;
static struct {
	KeySym sent;
	unsigned char down, group, oldlock;
} held[256];

void
kittyinit(Display *d)
{
	XkbSetDetectableAutoRepeat(d, True, &detectable);
}

void
kittyfocus(const char *keys)
{
	for (unsigned i = 0; i < LEN(held); ++i) {
		held[i].down = keys && (keys[i / 8] & (1 << (i % 8)));
		if (!held[i].down)
			held[i].sent = NoSymbol;
	}
}

int
kittyaction(XKeyEvent *ev)
{
	unsigned k = ev->keycode;
	if (!k || k >= LEN(held))
		return ev->type == KeyPress ? KEY_PRESS : KEY_RELEASE;
	if (ev->type == KeyRelease) {
		/* Core X11 repeat is a release/press pair with the same timestamp. */
		if (!detectable && XEventsQueued(ev->display, QueuedAfterReading)) {
			XEvent next;
			XPeekEvent(ev->display, &next);
			if (next.type == KeyPress && next.xkey.window == ev->window &&
			    next.xkey.keycode == k && next.xkey.time == ev->time)
				return 0;
		}
		held[k].down = 0;
		return KEY_RELEASE;
	}
	if (held[k].down)
		return KEY_REPEAT;
	held[k].down = 1;
	held[k].sent = NoSymbol;
	return KEY_PRESS;
}

static unsigned char
pc101(const char name[4])
{
	const char *row;
	if (!memcmp(name,"TLDE",4)) return '`';
	if (!memcmp(name,"BKSL",4)) return '\\';
	if (name[0] != 'A' || name[2] < '0' || name[2] > '9' ||
	    name[3] < '0' || name[3] > '9') return 0;
	switch (name[1]) {
	case 'E': row = "1234567890-="; break;
	case 'D': row = "qwertyuiop[]"; break;
	case 'C': row = "asdfghjkl;'"; break;
	case 'B': row = "zxcvbnm,./"; break;
	default: return 0;
	}
	int i = 10*(name[2]-'0') + (name[3]-'0');
	return i && i <= (int)strlen(row) ? row[i-1] : 0;
}

void
kittyinvalidate(void)
{
	keymap.valid = 0;
}

static unsigned
modmask(Display *dpy, KeySym a, KeySym b)
{
	return XkbKeysymToModifiers(dpy,a) | XkbKeysymToModifiers(dpy,b);
}

static void
loadkeys(Display *dpy)
{
	memset(&keymap, 0, sizeof keymap);
	keymap.valid = 1;
	keymap.alt = modmask(dpy,XK_Alt_L,XK_Alt_R);
	keymap.super = modmask(dpy,XK_Super_L,XK_Super_R);
	keymap.hyper = modmask(dpy,XK_Hyper_L,XK_Hyper_R) & ~keymap.super;
	keymap.meta = modmask(dpy,XK_Meta_L,XK_Meta_R) & ~(keymap.alt|keymap.super|keymap.hyper);
	keymap.caps = XkbKeysymToModifiers(dpy,XK_Caps_Lock);
	keymap.num = XkbKeysymToModifiers(dpy,XK_Num_Lock);
	XkbDescPtr kb = XkbGetMap(dpy, XkbModifierMapMask, XkbUseCoreKbd);
	if (!kb) return;
	if (kb->map && kb->map->modmap)
		memcpy(keymap.mod + kb->min_key_code, kb->map->modmap + kb->min_key_code,
		       kb->max_key_code - kb->min_key_code + 1);
	if (XkbGetNames(dpy,XkbKeyNamesMask,kb) == Success && kb->names && kb->names->keys)
		for (int i=kb->min_key_code; i<=kb->max_key_code; ++i)
			keymap.base[i] = pc101(kb->names->keys[i].name);
	XkbFreeKeyboard(kb, XkbAllComponentsMask, True);
}

KeySym
keybase(XKeyEvent *e)
{
	if (!keymap.valid) loadkeys(e->display);
	return e->keycode < LEN(keymap.base) ? keymap.base[e->keycode] : NoSymbol;
}

static struct KeySpec { KeySym sym; unsigned code; char end; } const special[] = {
	{XK_Insert,2,'~'}, {XK_Delete,3,'~'}, {XK_Prior,5,'~'}, {XK_Next,6,'~'},
	{XK_Up,1,'A'}, {XK_Down,1,'B'}, {XK_Right,1,'C'}, {XK_Left,1,'D'},
	{XK_Home,1,'H'}, {XK_End,1,'F'},
	{XK_F1,1,'P'}, {XK_F2,1,'Q'}, {XK_F3,13,'~'}, {XK_F4,1,'S'},
	{XK_F5,15,'~'}, {XK_F6,17,'~'}, {XK_F7,18,'~'}, {XK_F8,19,'~'},
	{XK_F9,20,'~'}, {XK_F10,21,'~'}, {XK_F11,23,'~'}, {XK_F12,24,'~'},
	{XK_Escape,27,'u'}, {XK_Return,13,'u'}, {XK_Tab,9,'u'},
	{XK_ISO_Left_Tab,9,'u'}, {XK_BackSpace,127,'u'},
	{XK_Caps_Lock,57358,'u'}, {XK_Scroll_Lock,57359,'u'}, {XK_Num_Lock,57360,'u'},
	{XK_Print,57361,'u'}, {XK_Pause,57362,'u'}, {XK_Menu,57363,'u'},
	{XK_KP_Decimal,57409,'u'}, {XK_KP_Divide,57410,'u'}, {XK_KP_Multiply,57411,'u'},
	{XK_KP_Subtract,57412,'u'}, {XK_KP_Add,57413,'u'}, {XK_KP_Enter,57414,'u'},
	{XK_KP_Equal,57415,'u'}, {XK_KP_Separator,57416,'u'},
	{XK_KP_Left,57417,'u'}, {XK_KP_Right,57418,'u'}, {XK_KP_Up,57419,'u'},
	{XK_KP_Down,57420,'u'}, {XK_KP_Prior,57421,'u'}, {XK_KP_Next,57422,'u'},
	{XK_KP_Home,57423,'u'}, {XK_KP_End,57424,'u'}, {XK_KP_Insert,57425,'u'},
	{XK_KP_Delete,57426,'u'}, {XK_KP_Begin,57427,'~'},
	{XF86XK_AudioPlay,57428,'u'}, {XF86XK_AudioPause,57429,'u'},
	/* XF86XK_MediaPlayPause depends on _EVDEVK, which its header undefines. */
	{0x100810a4,57430,'u'},
	{XF86XK_AudioStop,57432,'u'}, {XF86XK_AudioForward,57433,'u'},
	{XF86XK_AudioRewind,57434,'u'}, {XF86XK_AudioNext,57435,'u'},
	{XF86XK_AudioPrev,57436,'u'}, {XF86XK_AudioRecord,57437,'u'},
	{XF86XK_AudioLowerVolume,57438,'u'},
	{XF86XK_AudioRaiseVolume,57439,'u'}, {XF86XK_AudioMute,57440,'u'},
	{XK_Shift_L,57441,'u'}, {XK_Control_L,57442,'u'}, {XK_Alt_L,57443,'u'},
	{XK_Super_L,57444,'u'}, {XK_Hyper_L,57445,'u'}, {XK_Meta_L,57446,'u'},
	{XK_Shift_R,57447,'u'}, {XK_Control_R,57448,'u'}, {XK_Alt_R,57449,'u'},
	{XK_Super_R,57450,'u'}, {XK_Hyper_R,57451,'u'}, {XK_Meta_R,57452,'u'},
	{XK_ISO_Level3_Shift,57453,'u'}, {XK_ISO_Level5_Shift,57454,'u'},
};

static unsigned
functionkey(KeySym sym, char *end)
{
	for (int i=0; i<(int)LEN(special); ++i)
		if (special[i].sym == sym) {
			*end = special[i].end;
			return special[i].code;
		}
	if (BETWEEN(sym,XK_F13,XK_F35)) return 57376 + sym-XK_F13;
	if (BETWEEN(sym,XK_KP_0,XK_KP_9)) return 57399 + sym-XK_KP_0;
	return 0;
}

/* Legacy xterm keys share the CSI base codes with Kitty Keyboard. */
int
legacykey(XKeyEvent *ev, KeySym sym, unsigned mode, char *out, size_t size)
{
	unsigned code, mods, s = ev->state;
	char end = 'u';

	if (sym < 0xfd00 || sym > 0xffff)
		return 0;
	if (!keymap.valid) loadkeys(ev->display);
	mods = !!(s & ShiftMask) | (!!(s & keymap.alt) << 1) |
	       (!!(s & ControlMask) << 2) | (!!(s & keymap.super) << 3);

	/* Preserve the VT application keypad for unmodified keys. */
	if (mode & MODE_APPKEYPAD && !mods) {
		switch (sym) {
		case XK_KP_Up: return snprintf(out, size, "\033Ox");
		case XK_KP_Down: return snprintf(out, size, "\033Or");
		case XK_KP_Left: return snprintf(out, size, "\033Ot");
		case XK_KP_Right: return snprintf(out, size, "\033Ov");
		case XK_KP_Begin: return snprintf(out, size, "\033Ou");
		case XK_KP_Enter: return snprintf(out, size, "\033OM");
		}
		if (!(mode & MODE_NUMLOCK) && BETWEEN(sym, XK_KP_Multiply, XK_KP_9))
			return snprintf(out, size, "\033O%c", 'j' + (int)(sym - XK_KP_Multiply));
	}
	if (BETWEEN(sym, XK_KP_Home, XK_KP_End))
		sym = XK_Home + sym - XK_KP_Home;
	else if (sym == XK_KP_Insert) sym = XK_Insert;
	else if (sym == XK_KP_Delete) sym = XK_Delete;
	else if (sym == XK_KP_Enter) sym = XK_Return;

	if (sym == XK_Return || sym == XK_BackSpace)
		return snprintf(out, size, "%s%c", mods & 2 ? "\033" : "",
		                sym == XK_Return ? '\r' : mods & 4 ? '\b' : '\177');
	if (sym == XK_ISO_Left_Tab || (sym == XK_Tab && (mods & 1)))
		return snprintf(out, size, "\033[Z");
	/* X11 function-key aliases used by older keyboard layouts. */
	if (BETWEEN(sym, XK_F13, XK_F24)) {
		mods |= 1;
		sym -= 12;
	} else if (BETWEEN(sym, XK_F25, XK_F35)) {
		mods |= 4;
		sym -= 24;
	}

	code = functionkey(sym, &end);
	/* Legacy F3 is SS3 R, not Kitty's CSI 13~. */
	if (sym == XK_F3) { code = 1; end = 'R'; }
	if (sym == XK_KP_Begin) { code = 1; end = 'E'; }
	if (!code || end == 'u') return 0;
	if (mods)
		return snprintf(out, size, "\033[%u;%u%c", code, mods + 1, end);
	if (end == '~')
		return snprintf(out, size, "\033[%u~", code);
	return snprintf(out, size, "\033%c%c",
	                BETWEEN(sym, XK_F1, XK_F4) || (mode & MODE_APPCURSOR) ? 'O' : '[', end);
}

static int
keyformat(char *out, size_t size, unsigned code, unsigned shift, unsigned base,
          unsigned mods, char end, int action, const char *text, int len)
{
	int n = snprintf(out, size, "\033[%u", code);
	if (base && shift) n += snprintf(out+n, size-n, ":%u:%u", shift, base);
	else if (base) n += snprintf(out+n, size-n, "::%u", base);
	else if (shift) n += snprintf(out+n, size-n, ":%u", shift);
	if (action != KEY_PRESS)
		n += snprintf(out+n, size-n, ";%u:%d", mods+1, action);
	else if (mods || len)
		n += snprintf(out+n, size-n, ";%u", mods+1);
	else if (code == 1 && end != 'u')
		n = 2;
	char sep = ';';
	while (len > 0) {
		Rune r;
		size_t count = utf8decode(text, &r, len);
		if (!count) break;
		text += count;
		len -= count;
		if (r < 32 || BETWEEN(r, 127, 159)) continue;
		n += snprintf(out+n, size-n, "%c%u", sep, r);
		sep = ':';
	}
	out[n++] = end;
	return n;
}

int
kittykey(XKeyEvent *ev, int action, KeySym sym, const char *text, int len,
         int flags, char *out, size_t size)
{
	if (!(flags & (KEY_DISAMBIGUATE|KEY_EVENTS|KEY_ALL))) return 0;
	int need = kittybufsize(len);
	if (!need || size < (size_t)need) return 0;
	Display *d = ev->display;
	unsigned k = ev->keycode, consumed;
	int physical = k && k < LEN(held);
	int group = XkbGroupForCoreState(ev->state);
	int embed = (flags & (KEY_ALL|KEY_TEXT)) == (KEY_ALL|KEY_TEXT);
	KeySym resolved;
	if (action == KEY_RELEASE) {
		if (!(flags & KEY_EVENTS) || !physical || held[k].sent == NoSymbol) return 0;
		sym = held[k].sent;
		group = held[k].group;
		held[k].sent = NoSymbol;
	} else if (len && (uchar)text[0] >= ' ' && text[0] != '\177' &&
	           (!physical || sym == NoSymbol ||
	            (XkbLookupKeySym(d,k,ev->state,&consumed,&resolved) && sym != resolved))) {
		/* Commit from Compose/IME, not the identity of the finishing key. */
		return embed ? keyformat(out,size,0,0,0,0,'u',KEY_PRESS,text,len) : 0;
	}
	if (sym == NoSymbol) return 0;
	if (!keymap.valid) loadkeys(d);
	unsigned s = ev->state;
	unsigned own = physical ? keymap.mod[k] : 0;
	unsigned locked = sym == XK_Caps_Lock ? keymap.caps : sym == XK_Num_Lock ? keymap.num : 0;
	if (physical && locked) {
		/* XKB LockMods sets on press and clears the previously locked bits on release. */
		if (action == KEY_PRESS)
			held[k].oldlock = s & locked;
		if (action == KEY_RELEASE)
			s &= ~held[k].oldlock;
		else
			s |= locked;
	}
	unsigned momentary = own & ~(keymap.caps | keymap.num);
	if (action == KEY_RELEASE && momentary) {
		s &= ~momentary;
		for (unsigned i = 0; i < LEN(held); ++i)
			if (held[i].down)
				s |= keymap.mod[i] & momentary;
	} else {
		s |= momentary;
	}
	/* Kitty bits 0..5 are Shift, Alt, Ctrl, Super, Hyper and Meta. */
	enum { MOD_NONLOCK = 0x3f, MOD_NONLOCK_NOSHIFT = MOD_NONLOCK & ~1 };
	unsigned mods = (!!(s&ShiftMask)) | ((!!(s&keymap.alt))<<1) |
	                ((!!(s&ControlMask))<<2) | ((!!(s&keymap.super))<<3) |
	                ((!!(s&keymap.hyper))<<4) | ((!!(s&keymap.meta))<<5) |
	                ((!!(s&keymap.caps))<<6) | ((!!(s&keymap.num))<<7);
	/* Event types alone do not request a distinct keypad identity. */
	if (!(flags & (KEY_DISAMBIGUATE | KEY_ALL))) {
		if (BETWEEN(sym, XK_KP_Home, XK_KP_End))
			sym = XK_Home + (sym - XK_KP_Home);
		else if (sym == XK_KP_Insert) sym = XK_Insert;
		else if (sym == XK_KP_Delete) sym = XK_Delete;
		else if (sym == XK_KP_Enter) sym = XK_Return;
	}
	unsigned base=0, shift=0;
	char end='u';
	unsigned code = functionkey(sym, &end);
	if (!(flags & KEY_ALL)) {
		/* NumLock digits and keypad operators can produce ordinary XIM text. */
		if (IsKeypadKey(sym) && len && (uchar)text[0] >= ' ' && text[0] != '\177' && !(mods & MOD_NONLOCK_NOSHIFT)) {
			memcpy(out, text, len);
			return len;
		}
		if (code >= 57441 || BETWEEN(code,57358,57360)) return 0;
		if (sym == XK_Return || sym == XK_Tab || sym == XK_ISO_Left_Tab || sym == XK_BackSpace) {
			if (!((flags & KEY_DISAMBIGUATE) && (mods & MOD_NONLOCK)) || action == KEY_RELEASE) return 0;
		}
		if (!code && action != KEY_RELEASE && (!(flags & KEY_DISAMBIGUATE) || !(mods & MOD_NONLOCK_NOSHIFT))) return 0;
	}
	if (!code) {
		KeySym plain = XkbKeycodeToKeysym(d,k,group,0);
		code = xkb_keysym_to_utf32(plain == NoSymbol ? sym : plain);
		if (!code) return 0;
		if (flags & KEY_ALTERNATE) {
			if ((mods & 1) && XkbLookupKeySym(d,k,XkbBuildCoreState(ShiftMask,group),&consumed,&resolved))
				shift = xkb_keysym_to_utf32(resolved);
			if (physical) base = keymap.base[k];
			if (shift == code) shift = 0;
			if (base == code) base = 0;
		}
	}
	if (physical && action != KEY_RELEASE) {
		held[k].sent = sym;
		held[k].group = group;
	}
	if (!(flags & KEY_EVENTS)) action = KEY_PRESS;
	if (!embed || end != 'u' || !len || (uchar)text[0] < ' ' || text[0] == '\177') len = 0;
	return keyformat(out,size,code,shift,base,mods,end,action,text,len);
}
