/* Include after Xlib.h. */
enum { KEY_PRESS = 1, KEY_REPEAT, KEY_RELEASE };

void kittyinit(Display *);
void kittyfocus(const char *);
int kittyaction(XKeyEvent *);
/* Returns zero when the legacy path should handle it. */
int kittykey(XKeyEvent *, int, KeySym, const char *, int, int, char *, size_t);
void kittyinvalidate(void);
