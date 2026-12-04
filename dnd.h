/* X11 file drops. Include after Xlib.h. */
void dndinit(Display *, Window);
int dndmessage(const XClientMessageEvent *);
int dndselection(const XSelectionEvent *, void (*paste)(const char *));
