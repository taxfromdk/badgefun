/* Julia: the Julia sets of z -> z^2 + c, with c on a round trip.
 *
 * It starts with c = 0, whose Julia set is a plain disc, and from there c
 * glides to two well known values and home again, twelve seconds in all:
 *   -0.123 + 0.745i   Douady's rabbit
 *   -0.800 + 0.156i   strings of swirls, stretched out along the real axis
 * and back to the disc. c stops for a moment at each (the speed eases in
 * and out on every leg). The view turns slowly, once in 12 seconds, timed
 * so that it is level - the real axis along the panel - at the moment c
 * arrives at the second value, where the set is at its longest and just
 * lies along the panel. The zoom fits the dark inside of the set: in every
 * picture drawn, how far the dark reaches from the middle to the left and
 * right is measured, and the view is made wider or narrower (over about a
 * third of a second) so that it fills the panel's width with 5 % to spare.
 * Above and below it is cut off, the panel being four times as wide as
 * high.
 *
 * Drawn as Mandel is: points that never escape - the inside of the set,
 * where it has one - are dark, and outside it the brightness goes up and
 * down with the number of steps a point takes to escape (a wave every 16
 * steps, so the first rise is at the edge of the set).
 *
 * KEY1 short: from the disc again        KEY2 short: on to Mandel
 * KEY2 long : the menu
 */
#include "life.h"

#include <stdlib.h>
#include <string.h>

#include "CH58x_common.h"
#include "CH58xBLE_LIB.h"
#include "button.h"
#include "leddrv.h"

#define FRAME_MS   2
#define LEG_TICKS  6400                    /* 4 s from one value to the next */
#define LEGS       3
#define LEVEL_AT   (2 * LEG_TICKS)         /* the view is level when c gets to the second value */
#define LIMIT      48
#define SPIN_TICKS 19200                   /* one turn in 12 s               */

void return_to_menu(void);

#define Q(v) ((int32_t)((v) * 67108864.0))    /* Q26 */
static const int32_t knot[LEGS + 1][2] = {
	{ 0, 0 },
	{ Q(-0.123), Q(0.745) },
	{ Q(-0.800), Q(0.156) },
	{ 0, 0 },
};
#define WIDE Q(2.1)                        /* fits the disc across         */
#define NARROW Q(1.5)
#define WIDEST Q(13.0)

static uint32_t last_clock, ph, spin;
static int32_t  width = WIDE;
static int      reach;                     /* how far the dark got, of the way to the left or right edge, Q10; 0: no dark */

/* Steps (times 256, with a smooth fraction) until z escapes, or -1 if it
 * has not after LIMIT steps. */
/* (from flash: Julia is not in the reel, and the RAM is needed elsewhere) */
static int escape(int32_t x, int32_t y, int32_t cx, int32_t cy)
{
	for (int it = 0; it < LIMIT; it++) {
		uint32_t x2 = (uint32_t)(((int64_t)x * x) >> 26);
		uint32_t y2 = (uint32_t)(((int64_t)y * y) >> 26);
		uint32_t zz = x2 + y2;
		if (zz > (4u << 26)) {
			int n = 31 - __builtin_clz(zz);
			int lg = ((n - 26) << 8) + (int)((zz >> (n - 8)) & 255) - 512;
			int frac = (lg * 5) >> 4;
			if (frac > 255) frac = 255;
			if (frac < 0) frac = 0;
			return (it << 8) + 255 - frac;
		}
		y = (int32_t)(((int64_t)x * y) >> 25) + cy;
		x = (int32_t)(x2 - y2) + cx;
	}
	return -1;
}

static void render(int32_t cx, int32_t cy, int32_t ax, int32_t ay)
{
	for (int py = 0; py < LED_ROWS; py++) {
		int oy = 2 * py - (LED_ROWS - 1);
		uint16_t bit = 1u << py;
		for (int px = 0; px < LED_COLS; px++) {
			int ox = 2 * px - (LED_COLS - 1);
			int e = escape(ox * ax + oy * ay, ox * ay - oy * ax, cx, cy);
			if (e < 0) {                               /* in the set: dark */
				int rx = ((ox < 0 ? -ox : ox) + 1) * 1024 / LED_COLS;
				if (rx > reach) reach = rx;
				continue;
			}
			int t = (e >> 4) & 255;                    /* a wave every 16 steps */
			int v = 20 + (((t < 128 ? t : 255 - t) * 235) >> 7);   /* 20..255, as seen */
			int level = (v * v + 127) / 255;           /* to light */
			for (int k = 0; k < 8; k++)
				if (level & (1 << k)) gray_back[k][px] |= bit;
		}
	}
}

static void julia_frame(void)
{
	uint32_t now = TMOS_GetSystemClock();
	uint32_t dt = now - last_clock;
	last_clock = now;
	if (dt > 400) dt = 400;
	ph = (ph + dt) % (LEGS * LEG_TICKS);
	spin = (uint32_t)(((int32_t)ph - LEVEL_AT) * 65536 / SPIN_TICKS);

	int leg = (int)(ph / LEG_TICKS);
	int f = (int)(ph % LEG_TICKS) * 1024 / LEG_TICKS;              /* Q10 */
	int e = (f * f >> 10) * (3072 - 2 * f) >> 10;                  /* eased, Q10 */
	int32_t cx = knot[leg][0] + (int32_t)(((int64_t)(knot[leg + 1][0] - knot[leg][0]) * e) >> 10);
	int32_t cy = knot[leg][1] + (int32_t)(((int64_t)(knot[leg + 1][1] - knot[leg][1]) * e) >> 10);

	/* fit the view to what the last picture showed of the dark: 5 % to
	 * spare; if it reached an edge, there may be more of it: out by 30 % */
	if (reach) {
		int want = reach >= 1024 ? 1331 : (reach * 1075) >> 10;    /* of the present width, Q10 */
		int32_t goal = (int32_t)(((int64_t)width * want) >> 10);
		width += (int32_t)(((int64_t)(goal - width) * (int)dt) / 480);
		if (width < NARROW) width = NARROW;
		if (width > WIDEST) width = WIDEST;
	}
	reach = 0;
	int32_t step = width / LED_COLS;
	int32_t ax = (int32_t)(((int64_t)(step / 2) * isin16(spin + 16384)) >> 10);
	int32_t ay = (int32_t)(((int64_t)(step / 2) * isin16(spin)) >> 10);

	memset(gray_back, 0, sizeof(gray_back));
	render(cx, cy, ax, ay);
	gray_publish();
}

static void restart(void) { ph = 0; width = WIDE; reach = 0; }
static void to_next(void) { fx_stop(); mandel_start(); }
static void julia_exit(void)
{
	fx_stop();
	gray_off();
	return_to_menu();
}

void julia_start(void)
{
	restart();
	last_clock = TMOS_GetSystemClock();
	gray_on();
	julia_frame();

	btn_onOnePress(KEY1, restart);
	btn_onLongPress(KEY1, NULL);
	btn_onOnePress(KEY2, to_next);
	btn_onLongPress(KEY2, julia_exit);

	fx_start(julia_frame, FRAME_MS);
}
