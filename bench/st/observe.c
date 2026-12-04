#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/XKBlib.h>
#include <string.h>
#include <X11/keysym.h>
#include <X11/extensions/XTest.h>
#include <X11/extensions/Xdamage.h>
static Display *d;
static Window win;
#include <stdint.h>
static int event_base, width, height, marker, mx, my;
void marker_point(int x,int y){mx=x;my=y;}
static uint64_t rects,pixels,full,bursts;
static uint32_t last_damage_ms;
static KeyCode key;
int observe(void){
 int error,major,minor;d=XOpenDisplay(NULL);
 if(!d||!XDamageQueryExtension(d,&event_base,&error)||!XTestQueryExtension(d,&error,&error,&major,&minor))return -1;
 key=XKeysymToKeycode(d,XK_a);XSelectInput(d,DefaultRootWindow(d),SubstructureNotifyMask);XSync(d,False);return ConnectionNumber(d);
}
int mapped(void){while(XPending(d)){XEvent e;XNextEvent(d,&e);if(e.type==MapNotify){win=e.xmap.window;return 1;}}return 0;}
int geometry(int *w,int *h){XWindowAttributes a;if(!XGetWindowAttributes(d,win,&a))return 0;*w=a.width;*h=a.height;return 1;}
/* ICCCM base size is the total non-grid extent (st has symmetric padding).
 * For pixel-granularity WMs PResizeInc can be 1 rather than the cell size. */
int grid_hints(int out[4]){
    XSizeHints h; long supplied;
    if(!XGetWMNormalHints(d,win,&h,&supplied) || !(h.flags&PBaseSize) || !(h.flags&PResizeInc))return 0;
    out[0]=h.base_width;out[1]=h.base_height;out[2]=h.width_inc;out[3]=h.height_inc;
    return 1;
}
int rgb_rect(int x,int y,int w,int h,unsigned *out){
    XImage *im=XGetImage(d,win,x,y,w,h,AllPlanes,ZPixmap);
    if(!im)return 0;
    for(int j=0;j<h;j++)for(int i=0;i<w;i++)*out++=XGetPixel(im,i,j)&0xffffff;
    XDestroyImage(im);return 1;
}
void resize_window(int w,int h){width=w;height=h;XResizeWindow(d,win,w,h);XFlush(d);}
void prepare(int w,int h){resize_window(w,h);XSetInputFocus(d,win,RevertToParent,CurrentTime);XDamageCreate(d,win,XDamageReportRawRectangles);XSync(d,False);rects=pixels=full=bursts=0;}
int changes(void){int n=0;marker=0;while(XPending(d)){XEvent e;XNextEvent(d,&e);if(e.type!=event_base+XDamageNotify)continue;XDamageNotifyEvent *a=(void*)&e;if(a->drawable!=win)continue;if(!rects || (uint32_t)(a->timestamp-last_damage_ms)>3)bursts++;last_damage_ms=a->timestamp;n++;marker|=(a->area.x<=mx && a->area.y<=my && mx<a->area.x+a->area.width && my<a->area.y+a->area.height);rects++;pixels+=(uint64_t)a->area.width*a->area.height;full+=(a->area.width==width && a->area.height==height);}return n;}
int marker_changed(void){changes();return marker;}
void counters(uint64_t out[4]){changes();out[0]=rects;out[1]=pixels;out[2]=full;out[3]=bursts;}
void clear_marker(void){XClearArea(d,win,mx,my,1,1,True);XSync(d,False);}
unsigned sample(int x,int y){XImage *i=XGetImage(d,win,x,y,1,1,AllPlanes,ZPixmap);if(!i)return ~0u;unsigned p=XGetPixel(i,0,0)&0xffffff;XDestroyImage(i);return p;}
unsigned marker_pixel(void){return sample(mx,my);}
void click_at(int x,int y){
 XWarpPointer(d,None,win,0,0,0,0,x,y);XTestFakeButtonEvent(d,1,True,0);XTestFakeButtonEvent(d,1,False,0);XSync(d,False);
}
uint64_t screen_hash(void){XImage *i=XGetImage(d,win,0,0,width,height,AllPlanes,ZPixmap);if(!i)return 0;uint64_t h=14695981039346656037ULL;for(int y=0;y<height;y++)for(int x=0;x<width;x++){h^=XGetPixel(i,x,y)&0xffffff;h*=1099511628211ULL;}XDestroyImage(i);return h;}
/* AD01 is a physical XKB position, independent of which layout comes first. */
int physical_q(void){XkbDescPtr kb=XkbGetKeyboard(d,XkbAllComponentsMask,XkbUseCoreKbd);int out=0;if(kb && kb->names && kb->names->keys)for(int i=kb->min_key_code;i<=kb->max_key_code;i++)if(!memcmp(kb->names->keys[i].name,"AD01",4)){out=i;break;}if(kb)XkbFreeKeyboard(kb,XkbAllComponentsMask,True);return out;}
void typed(int code,int group,int shift,int ctrl){XkbLockGroup(d,XkbUseCoreKbd,group);XSync(d,False);KeyCode mod=XKeysymToKeycode(d,ctrl?XK_Control_L:XK_Shift_L);if(!code)code=XKeysymToKeycode(d,XK_Return);if(shift||ctrl)XTestFakeKeyEvent(d,mod,True,0);XTestFakeKeyEvent(d,code,True,0);XTestFakeKeyEvent(d,code,False,0);if(shift||ctrl)XTestFakeKeyEvent(d,mod,False,0);XFlush(d);}
void key_state(const char *name,int down){
    KeyCode k=XKeysymToKeycode(d,XStringToKeysym(name));
    if(k)XTestFakeKeyEvent(d,k,down,0);
    XSync(d,False);
}
void key_focus(int on){XSetInputFocus(d,on?win:None,RevertToParent,CurrentTime);XSync(d,False);}
void press(void){XTestFakeKeyEvent(d,key,True,CurrentTime);XTestFakeKeyEvent(d,key,False,CurrentTime);XFlush(d);}
void history_page(int up){KeyCode shift=XKeysymToKeycode(d,XK_Shift_L),page=XKeysymToKeycode(d,up?XK_Prior:XK_Next);XTestFakeKeyEvent(d,shift,True,0);XTestFakeKeyEvent(d,page,True,0);XTestFakeKeyEvent(d,page,False,0);XTestFakeKeyEvent(d,shift,False,0);XFlush(d);}
int window_named(const char *want){
    Atom type;int fmt;unsigned long n,after;unsigned char *s=NULL;
    if(XGetWindowProperty(d,win,XInternAtom(d,"_NET_WM_NAME",False),0,64,False,AnyPropertyType,&type,&fmt,&n,&after,&s)!=Success)return 0;
    int match=s && fmt==8 && strlen(want)==n && !memcmp(s,want,n);
    if(s)XFree(s);
    return match;
}
void finish(void){XCloseDisplay(d);}
