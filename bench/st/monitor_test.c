/* Geometry/mode policy, independent of a particular X server.
 * cc -std=c99 -D_XOPEN_SOURCE=600 monitor_test.c -lXrandr -lX11 -o /tmp/rr-test
 */
#include <assert.h>
#include <math.h>
#include "../../monitor.c"

int main(void)
{
	XRRModeInfo mode = {.dotClock = 148500000, .hTotal = 2200, .vTotal = 1125};
	assert(rate(&mode) == 60);
	mode.modeFlags = RR_Interlace;
	assert(rate(&mode) == 120);
	mode.modeFlags = RR_DoubleScan;
	assert(rate(&mode) == 30);
	mode.modeFlags = 0;
	mode.dotClock = 148351648;
	assert(fabs(rate(&mode) - 59.94006) < .001);
	mode.hTotal = 0;
	assert(rate(&mode) == 0);

	Output pair[] = {{.id=1,.x=-1920,.w=1920,.h=1080,.hz=60},
	                 {.id=2,.x=0,.w=2560,.h=1440,.hz=144}};
	outputs = pair; count = 2;
	current = None;
	assert(choose(-45, 0, 100, 100) == pair+1); /* initial: largest */
	current = 1;
	assert(choose(-45, 0, 100, 100) == pair);   /* drag: keep at 55% */
	assert(choose(-40, 0, 100, 100) == pair+1); /* switch at 60% */
	current = 2;
	assert(choose(-55, 0, 100, 100) == pair+1);
	assert(choose(-60, 0, 100, 100) == pair);
	assert(!choose(3000, 0, 100, 100));
}
