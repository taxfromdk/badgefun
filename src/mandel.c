/* Mandel: an endless zoom into the Mandelbrot set.
 *
 * Two places are visited in turn, again and again - eight seconds each, or
 * in the show whatever one turn lasts there (3 to 8 s), so that its turn is
 * one whole tour:
 *   The Needle            -1.75  + 0.0i
 *   Triple Spiral Valley  -0.088 + 0.654i
 * Each visit starts with the whole set in view (3.2 wide), dives in for four
 * seconds at up to 2.24 doublings a second (most of the time speeding up or slowing down), to about 40 times enlarged, and
 * comes back out the same way, easing in and out of every change of speed; at the widest the view is centred on the whole set,
 * so one visit runs into the next without a jump. All the while the view
 * turns about its middle, at a speed that wanders at random between one turn
 * in 5 seconds one way and the same the other way.
 *
 * The named points themselves lie in plain areas (two just outside the set,
 * two on its smooth edge), where a deep zoom shows an even glow or nothing.
 * So each dive ends on the nearest spot with fine detail, 0.007 to 0.037
 * away, found by a search on the PC.
 *
 * The set itself is dark. Outside it, the brightness goes up and down with
 * the number of steps a point takes to escape, made smooth with the size it
 * has reached when it does. Numbers are 32-bit with 26 binary places.
 *
 *   KEY1 short : on to the next place
 *   KEY2 short : switch to Bulb
 *   KEY2 long  : back to the menu
 */
#include "life.h"

#include <stdlib.h>
#include <string.h>

#include "CH58x_common.h"
#include "CH58xBLE_LIB.h"
#include "button.h"
#include "leddrv.h"

#define FRAME_MS      2
#define MAX_STEPS_ADD 120                  /* up to 160 steps at the deepest */
#define LOG_PER_1600  2293                 /* full zoom speed: 2.24 doublings a second (Q10) */
#define RAMP          (VISIT_TICKS / 5)    /* time to reach it, or to stop: 1.6 s of an 8 s visit.
                                            * (Of each quarter of a visit, four fifths are speeding
                                            * up or slowing down: the zoom is nearly one long swing.) */
#define FULL_DEPTH    (VISIT_TICKS / 2 - RAMP)     /* still 5.4 doublings in an 8 s visit */
#define SPIN_TICKS    8000                 /* the basic turning speed: once in 5 s */
#define LOG_START     1718                 /* log2(3.2), Q10                 */

void return_to_menu(void);

#define Q(v) ((int32_t)((v) * 67108864.0))    /* Q26 */
static const struct {
	int32_t re, im;
} places[] = {
	/* (Seahorse Valley, -0.747029 + 0.106686i, and Elephant Valley,
	 * 0.264057 - 0.002929i, were the first two and have been left out.) */
	{ Q(-1.757000), Q(-0.016000) },        /* The Needle            */
	{ Q(-0.051500), Q(0.650743) },         /* Triple Spiral Valley  */
};
#define WHOLE_RE Q(-0.6)                   /* the middle of the whole set   */
#define PLACES ((int)(sizeof(places) / sizeof(places[0])))

static uint32_t last_clock;
static uint32_t visit;                     /* ticks into the present visit   */
static uint32_t visit_ticks = 12800;       /* time at each place: 8 s unless the show says otherwise */
#define VISIT_TICKS ((int)visit_ticks)
static int      place;
static uint32_t spin;
static int      spin_rate = 700, spin_goal = 700, spin_wait = 3200;   /* 1024: once in 5 s */

/* Steps (times 256, with a smooth fraction) until the point escapes, or -1
 * if it has not after `limit` steps. */
__HIGH_CODE
static int escape(int32_t cx, int32_t cy, int limit)
{
	int32_t x = cx, y = cy;
	for (int it = 0; it < limit; it++) {
		uint32_t x2 = (uint32_t)(((int64_t)x * x) >> 26);
		uint32_t y2 = (uint32_t)(((int64_t)y * y) >> 26);
		uint32_t zz = x2 + y2;
		if (zz > (4u << 26)) {
			/* how far past the limit it got, on a log scale: 0..255 */
			int n = 31 - __builtin_clz(zz);
			int lg = ((n - 26) << 8) + (int)((zz >> (n - 8)) & 255) - 512;
			int frac = (lg * 5) >> 4;
			if (frac > 255) frac = 255;
			return (it << 8) + 255 - frac;
		}
		y = (int32_t)(((int64_t)x * y) >> 25) + cy;
		x = (int32_t)(x2 - y2) + cx;
	}
	return -1;
}

/* (re, im): the middle of the view. (ax, ay): half the step to the next LED
 * to the right, Q26; the step down is that turned a quarter turn. */
__HIGH_CODE
static void render(int32_t re, int32_t im, int32_t ax, int32_t ay, int limit)
{
	for (int py = 0; py < LED_ROWS; py++) {
		int oy = 2 * py - (LED_ROWS - 1);
		uint16_t bit = 1u << py;
		for (int px = 0; px < LED_COLS; px++) {
			int ox = 2 * px - (LED_COLS - 1);
			int e = escape(re + ox * ax + oy * ay, im + ox * ay - oy * ax, limit);
			if (e < 0) continue;                       /* in the set: dark */
			int t = ((e * 10) >> 8) & 255;             /* a wave every 25 steps */
			int v = 36 + (((t < 128 ? t : 255 - t) * 219) >> 7);   /* 36..255, as seen */
			int level = (v * v + 127) / 255;           /* to light */
			for (int k = 0; k < 8; k++)
				if (level & (1 << k)) gray_back[k][px] |= bit;
		}
	}
}

static void mandel_frame(void)
{
	uint32_t now = TMOS_GetSystemClock();
	uint32_t dt = now - last_clock;
	last_clock = now;
	if (dt > 400) dt = 400;
	visit += dt;
	if (visit >= visit_ticks) { visit = 0; place = (place + 1) % PLACES; }

	/* The width of the view. The zoom has no sudden changes of speed: in
	 * each half of the visit it eases up to full speed over RAMP, holds
	 * it, and eases down to a stop - at the deepest point, and at the
	 * widest. `depth` is the zooming done so far, in ticks at full speed. */
	int u = (int)visit < VISIT_TICKS / 2 ? (int)visit : VISIT_TICKS - (int)visit;      /* 0..half */
	int v = u < VISIT_TICKS / 4 ? u : VISIT_TICKS / 2 - u;                     /* from the nearer end */
	int depth = v < RAMP
		? v / 2 - (((RAMP * 163) >> 10) * isin16((uint32_t)(v * 32768) / RAMP) >> 10)   /* RAMP / 2pi */
		: v - RAMP / 2;
	if (u >= VISIT_TICKS / 4) depth = FULL_DEPTH - depth;
	int lw = LOG_START - (depth * LOG_PER_1600) / 1600;
	int I = lw >> 10, f = lw & 1023;
	int32_t p = 1024 + ((f * 672 + ((f * f) >> 10) * 352) >> 10);  /* 2^f, Q10 */
	int32_t width = p << (16 + I);                                 /* Q26 */
	int32_t step = width / LED_COLS;
	/* deeper in, points take longer to escape */
	int limit = 40 + (MAX_STEPS_ADD * depth) / FULL_DEPTH;

	/* The middle of the view: the place itself, except that it slides to
	 * the middle of the whole set as the view widens (by the square of
	 * the width, so that it is on the place for nearly all of the dive). */
	int32_t ratio = ((width >> 10) * 5) >> 4;                      /* width / 3.2, Q16 */
	int32_t r2 = (int32_t)(((int64_t)ratio * ratio) >> 16);
	int32_t re = places[place].re + (int32_t)(((int64_t)(WHOLE_RE - places[place].re) * r2) >> 16);
	int32_t im = places[place].im - (int32_t)(((int64_t)places[place].im * r2) >> 16);

	memset(gray_back, 0, sizeof(gray_back));
	/* the view turns about its middle all the while */
	/* ... at a speed that wanders at random between twice the basic speed
	 * one way and twice the other: a new speed is picked every 2 to 5
	 * seconds and the turning eases over to it. */
	spin_wait -= (int)dt;
	if (spin_wait <= 0) {
		spin_wait = 3200 + rand() % 4800;
		spin_goal = rand() % 2049 - 1024;              /* Q10: -1 .. +1 */
	}
	spin_rate += ((spin_goal - spin_rate) * (int)dt) / 4800;       /* over about three seconds */
	spin += (uint32_t)(((int)((dt << 16) / SPIN_TICKS) * spin_rate) >> 10);
	int32_t ax = (int32_t)(((int64_t)(step / 2) * isin16(spin + 16384)) >> 10);
	int32_t ay = (int32_t)(((int64_t)(step / 2) * isin16(spin)) >> 10);
	render(re, im, ax, ay, limit);
	gray_publish();
}

/* For the show: begin a tour of all the places, each for `ticks`. Returns
 * the number of places, so the show knows how long the tour takes. */
int mandel_tour(uint32_t ticks)
{
	visit_ticks = ticks;
	visit = 0;
	place = 0;
	return PLACES;
}

static void on_next(void) { visit = 0; place = (place + 1) % PLACES; }
static void to_bulb(void) { fx_stop(); bulb_start(); }
static void mandel_exit(void)
{
	fx_stop();
	gray_off();
	return_to_menu();
}

void mandel_start(void)
{
	last_clock = TMOS_GetSystemClock();
	gray_on();
	mandel_frame();

	btn_onOnePress(KEY1, on_next);
	btn_onLongPress(KEY1, NULL);
	btn_onOnePress(KEY2, to_bulb);
	btn_onLongPress(KEY2, mandel_exit);

	fx_start(mandel_frame, FRAME_MS);
}
