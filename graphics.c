/* See LICENSE for license details. Classic Kitty placements, no image cells. */
#include <limits.h>
#include <png.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "st.h"
#include "graphics.h"

/* Per screen. One partial transmission; replacement is committed atomically. */
enum { MAX_FILE = 16<<20, MAX_PIXELS = 8<<20, STORE_PIXELS = 16<<20,
       MAX_SIDE = 8192, MAX_IMAGES = 256, MAX_PLACES = 512 };

typedef struct {
	uint32_t id, pid, f, x, y, w, h, cols, rows, C, m, q;
	char a, t, d;
	int continuation;
} Command;
struct Upload {
	Command cmd;
	unsigned char *buf;
	size_t len, cap;
	int padded;
};

void
imgabort(Graphics *g)
{
	if (!g->upload) return;
	free(g->upload->buf);
	free(g->upload);
	g->upload = NULL;
}

static void
damage(Graphics *g, const Placement *p)
{
	g->first = g->end ? MIN(g->first,p->top) : p->top;
	g->end = MAX(g->end,p->end);
}

static void
removeplace(Graphics *g, Placement **link)
{
	Placement *p = *link;
	damage(g,p);
	*link = p->next;
	free(p);
}

static void
erase(Graphics *g, uint32_t id, uint32_t pid, int data)
{
	for (Placement **p = &g->places; *p;) {
		if ((!id || (*p)->image->id == id) && (!pid || (*p)->id == pid))
			removeplace(g,p);
		else p = &(*p)->next;
	}
	if (!data) return;
	for (Image **link = &g->images; *link;) {
		Image *im = *link;
		if (!id || id == im->id) {
			Placement *p = NULL;
			if (pid) for (p=g->places; p && p->image!=im; p=p->next) ;
			if (!p) {
				*link = im->next;
				ximgfree(im->picture);
				free(im);
				continue;
			}
		}
		link = &im->next;
	}
}

void
imgclear(Graphics *g, int free_images)
{
	/* Clearing/reflowing the text grid hides placements. A resize between
	 * chunks does not invalidate PNG bytes already received. */
	if (free_images) imgabort(g);
	erase(g,0,0,free_images);
}

void
imgscroll(Graphics *g, int top, int end, int delta)
{
	for (Placement **link = &g->places; *link;) {
		Placement *p = *link;
		if (p->top >= top && p->end <= end) {
			damage(g,p);
			p->row += delta;
			p->top = MAX(top,p->top+delta);
			p->end = MIN(end,p->end+delta);
			if (p->top >= p->end) {
				*link = p->next;
				free(p);
				continue;
			}
			damage(g,p);
		}
		link = &p->next;
	}
}

/* Split the bounded, NUL-terminated APC in place. Unsupported controls are
 * errors, not an invitation to interpret a file path as pixel data. */
static const char *
parse(char *s, Command *c)
{
	const char *err = NULL;
	*c = (Command){.a='t', .t='d', .d='a', .f=32, .continuation=1};
	while (*s) {
		char k = *s++;
		if (*s++ != '=' || !*s) return "EINVAL:bad control";
		if (k!='m' && k!='q') c->continuation=0;
		char *end = strchr(s, ',');
		if (end) *end++ = 0;
		if (k=='a' || k=='t' || k=='d') {
			if (!*s || s[1]) return "EINVAL:bad value";
			if (k=='a') c->a=*s;
			if (k=='t') c->t=*s;
			if (k=='d') c->d=*s;
		} else if (strchr("ipfxywhcrCmq", k)) {
			uint32_t n=0;
			if (!*s) return "EINVAL:empty value";
			while (*s) {
				unsigned d = (unsigned)(*s++ - '0');
				if (d>9 || n>(UINT32_MAX-d)/10) return "EINVAL:bad number";
				n=n*10+d;
			}
			switch (k) {
			case 'i': c->id=n; break;
			case 'p': c->pid=n; break;
			case 'f': c->f=n; break;
			case 'x': c->x=n; break;
			case 'y': c->y=n; break;
			case 'w': c->w=n; break;
			case 'h': c->h=n; break;
			case 'c': c->cols=n; break;
			case 'r': c->rows=n; break;
			case 'C': c->C=n; break;
			case 'm': c->m=n; break;
			case 'q': c->q=n; break;
			}
		} else err = "ENOTSUP:control";
		if (!end) break;
		if (!*end) return "EINVAL:trailing comma";
		s=end;
	}
	if (c->C>1 || c->m>1 || c->q>2) return "EINVAL:bad flag";
	return err;
}

static int
digit(unsigned char c)
{
	if (c>='A' && c<='Z') return c-'A';
	if (c>='a' && c<='z') return c-'a'+26;
	if (c>='0' && c<='9') return c-'0'+52;
	return c=='+' ? 62 : c=='/' ? 63 : -1;
}

static const char *
append(Upload *u, const char *s, int more)
{
	size_t n=strlen(s);
	/* Some clients terminate a padded m=1 chunk with an empty m=0. */
	if (!n) return !more && u->len ? NULL : "EINVAL:empty chunk";
	if (u->padded || n>4096 || n%4) return "EINVAL:chunk size";
	size_t pad = (s[n-1]=='=') + (s[n-2]=='=');
	if (pad && s[n-1]!='=') return "EINVAL:padding";
	u->padded = pad != 0;
	size_t end = u->len+n/4*3-pad;
	if (end>MAX_FILE) return "E2BIG:file";
	if (end>u->cap) {
		size_t cap = u->cap ? u->cap*2 : 4096;
		unsigned char *buf=realloc(u->buf,cap);
		if (!buf) return "ENOMEM:upload";
		u->buf=buf;
		u->cap=cap;
	}
	unsigned value=0, bits=0;
	for (size_t j=0; j<n-pad; ++j) {
		int d=digit(s[j]);
		if (d<0) return "EINVAL:base64";
		value=value*64+d;
		bits+=6;
		if (bits>=8) {
			bits-=8;
			u->buf[u->len++]=value>>bits;
			value &= (1u<<bits)-1;
		}
	}
	return value ? "EINVAL:padding bits" : NULL;
}

static const char *
decode(Graphics *g, Image *im)
{
	Upload *u=g->upload;
	png_image png={.version=PNG_IMAGE_VERSION};
	unsigned char *rgba=NULL;
	const char *err="EINVAL:bad PNG";
	if (!png_image_begin_read_from_memory(&png,u->buf,u->len)) goto done;
	if (!png.width || !png.height || png.width>MAX_SIDE || png.height>MAX_SIDE ||
	    png.width>MAX_PIXELS/png.height) { err="E2BIG:dimensions"; goto done; }
	unsigned pixels=png.width*png.height, count=1;
	for (Image *it=g->images; it; it=it->next) {
		if (it->id==im->id) continue;
		pixels+=it->w*it->h;
		++count;
	}
	if (pixels>STORE_PIXELS || count>MAX_IMAGES) { err="ENOSPC:images"; goto done; }
	png.format=PNG_FORMAT_RGBA;
	rgba=malloc(PNG_IMAGE_SIZE(png));
	if (!rgba) { err="ENOMEM:pixels"; goto done; }
	if (!png_image_finish_read(&png,NULL,rgba,0,NULL)) goto done;
	im->w=png.width;
	im->h=png.height;
	if (!(im->picture=ximgupload(rgba,im->w,im->h))) {
		err="ENOTSUP:ARGB picture";
		goto done;
	}
	err=NULL;
done:
	free(rgba);
	png_image_free(&png);
	return err;
}

static const char *
placement(Graphics *g, Image *im, Command c, int *col, int *row, int rows, Placement **out)
{
	if (!im) return "ENOENT:image";
	if (c.x>=(unsigned)im->w || c.y>=(unsigned)im->h ||
	    c.cols>MAX_SIDE || c.rows>MAX_SIDE) return "EINVAL:rectangle";
	int cw,ch;
	xcellsize(&cw,&ch);
	int w=im->w-(int)c.x, h=im->h-(int)c.y;
	if (c.w && c.w<(unsigned)w) w=c.w;
	if (c.h && c.h<(unsigned)h) h=c.h;
	int64_t dw=c.cols ? (int64_t)c.cols*cw : w, dh=c.rows ? (int64_t)c.rows*ch : h;
	if (c.cols && !c.rows) dh=MAX(1,(dw*h+w/2)/w);
	if (c.rows && !c.cols) dw=MAX(1,(dh*w+h/2)/h);
	if (!cw || !ch || dw>INT16_MAX || dh>INT16_MAX) return "E2BIG:placement";
	int n=0;
	for (Placement *p=g->places; p; p=p->next)
		if (!(p->image->id==im->id && (c.a=='T' || (c.pid && p->id==c.pid)))) ++n;
	if (n>=MAX_PLACES) return "ENOSPC:placements";
	Placement *p=calloc(1,sizeof *p);
	if (!p) return "ENOMEM:placement";
	int r=DIVCEIL(dh,ch);
	*p=(Placement){.image=im,.id=c.pid,.col=*col,.row=*row,.top=*row,.end=MIN(*row+r,rows),
	               .x=c.x,.y=c.y,.w=w,.h=h,.dw=dw,.dh=dh};
	if (c.rows && c.cols) {
		if (dw*h>dh*w) p->dw=MAX(1,(dh*w+h/2)/h);
		else p->dh=MAX(1,(dw*h+w/2)/w);
		p->dx=(dw-p->dw)/2;
		p->dy=(dh-p->dh)/2;
	}
	if (!c.C) { *col+=DIVCEIL(dw,cw); *row+=r-1; }
	*out=p;
	return NULL;
}

void
imgcommand(Graphics *g, char *s, int *col, int *row, int rows)
{
	Command c;
	char *data=strchr(s,';');
	if (data) *data++=0;
	else data="";
	const char *err=parse(s,&c);
	Placement *p=NULL;
	if (err) goto done;
	if (g->upload && c.continuation) {
		int more=c.m, quiet=c.q;
		c=g->upload->cmd;
		c.m=more;
		if (quiet) c.q=quiet;
	} else {
		imgabort(g);
		if (c.a=='d') {
			if (*data || !strchr("aAiI",c.d) || ((c.d=='I'||c.d=='i') && !c.id)) {
				err="EINVAL:delete"; goto done;
			}
			int byid=(c.d=='i'||c.d=='I');
			erase(g,byid ? c.id:0,byid ? c.pid:0,c.d=='A'||c.d=='I');
			return;
		}
		if (!c.id) { err="EINVAL:image id required"; goto done; }
		if (c.a=='p') {
			Image *im=g->images;
			while (im && im->id!=c.id) im=im->next;
			if (*data) { err="EINVAL:placement payload"; goto done; }
			err=placement(g,im,c,col,row,rows,&p);
			if (!err && c.pid) erase(g,c.id,c.pid,0);
			goto done;
		}
		if ((c.a!='t' && c.a!='T' && c.a!='q') || c.t!='d' || c.f!=100) {
			err="ENOTSUP:direct PNG only"; goto done;
		}
		g->upload=calloc(1,sizeof *g->upload);
		if (!g->upload) { err="ENOMEM:upload"; goto done; }
		g->upload->cmd=c;
	}
	err=append(g->upload,data,c.m);
	if (err || c.m) goto done;
	Image *im=calloc(1,sizeof *im);
	if (!im) { err="ENOMEM:image"; goto done; }
	im->id=c.id;
	err=decode(g,im);
	if (!err && c.a=='T') err=placement(g,im,c,col,row,rows,&p);
	if (err || c.a=='q') {
		if (im->picture) ximgfree(im->picture);
		free(im);
	} else {
		erase(g,c.id,0,1);
		im->next=g->images;
		g->images=im;
	}
	imgabort(g);
done:
	if (err) imgabort(g);
	if (p) {
		/* With default z, smaller image IDs are below larger IDs. */
		Placement **at=&g->places;
		while (*at && (*at)->image->id<=c.id) at=&(*at)->next;
		p->next=*at;
		*at=p;
		damage(g,p);
	}
	if (c.id && c.q<(err ? 2u:1u) && (err || !c.m)) {
		char reply[96], pid[24]="";
		if (c.pid) snprintf(pid,sizeof pid,",p=%u",c.pid);
		int n=snprintf(reply,sizeof reply,"\033_Gi=%u%s;%s\033\\",c.id,pid,err ? err:"OK");
		ttywrite(reply,n,0);
	}
}
