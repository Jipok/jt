/* Include after Xlib.h. */
#include <limits.h>

/* Header and terminator, plus a separator and up to seven digits per scalar.
 * len counts input bytes, so it also bounds the number of scalars. */
static inline int
kittybufsize(int len)
{
	return len >= 0 && len <= (INT_MAX - 64) / 8 ? 64 + 8 * len : 0;
}

enum { KEY_PRESS = 1, KEY_REPEAT, KEY_RELEASE };

void kittyinit(Display *);
void kittyfocus(const char *);
int kittyaction(XKeyEvent *);
int legacykey(XKeyEvent *, KeySym, unsigned, char *, size_t);
/* Returns zero when the legacy path should handle it. */
int kittykey(XKeyEvent *, int, KeySym, const char *, int, int, char *, size_t);
KeySym keybase(XKeyEvent *);
void kittyinvalidate(void);
