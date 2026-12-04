/* Bounded, screen-local store for direct PNG uploads and classic placements. */
#ifndef ST_GRAPHICS_H
#define ST_GRAPHICS_H
#include <stddef.h>
#include <stdint.h>

enum { GRAPHICS_APC_MAX = 1 + 512 + 4096 }; /* G, controls, base64 chunk */
typedef struct Image Image;
typedef struct Placement Placement;
typedef struct Upload Upload;
struct Image {
	Image *next;
	uint32_t id;
	int w, h;
	unsigned long picture;
};
struct Placement {
	Placement *next;
	Image *image;
	uint32_t id;
	int col, row, top, end; /* visible rows [top,end), possibly clipped on scroll */
	int x, y, w, h;         /* source rectangle, pixels */
	int dx, dy, dw, dh;     /* fitted destination, relative to cell origin */
};
typedef struct {
	Image *images;
	Placement *places;
	Upload *upload;
	int first, end;         /* changed placement rows, independent of text damage */
} Graphics;

void imgcommand(Graphics *, char *, int *, int *, int rows);
void imgabort(Graphics *);
void imgclear(Graphics *, int free_images);
void imgscroll(Graphics *, int top, int end, int delta);

/* The display backend uploads one premultiplied ARGB picture per image. */
unsigned long ximgupload(unsigned char *, int, int);
void ximgfree(unsigned long);
void xcellsize(int *, int *);
#endif
