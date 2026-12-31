/* Life: Conway's Game of Life on a virtual grid seen through a perspective
 * camera. This file also holds what all the grey-level effects share: the
 * bit planes and their brightness curve, the frame task, and the Show (the
 * reel that plays the effects in turn).
 *
 * A 128x64 grid lies flat on the z=0 plane and repeats without end. A
 * pinhole camera looks at its centre; for every LED a ray is cast from the
 * camera through that pixel, intersected with the plane, and the grid is
 * sampled there with bilinear filtering.
 *
 * Each time Life starts, the view is flat for a moment, straight down with
 * one cell per LED, and then tilts and pulls out into an orbit round the
 * grid centre, its distance moving in and out on a slow sine.
 *
 *   KEY1 short : new random colony
 *   KEY1 long  : brightness test screen (15 bars) on / off
 *   KEY2 short : switch to Teapot
 *   KEY2 long  : back to the menu
 *
 * STATIC_TEST: the grid holds a fixed test pattern (border, X, corner block)
 * and Life does not run, so the projection can be judged by eye. (Then KEY1
 * short switches tilted / straight-down view and KEY2 short shows the
 * brightness test screen.)
 *
 * Grey levels: eight on-periods with lengths in powers of two per double
 * column (see gray_publish() here and TMR0_IRQHandler in main.c). While an
 * effect runs the panel is scanned faster than usual, because grey levels
 * flicker at the normal scan rate. Frames are built in a back buffer and
 * published in one go, so no half-drawn frame shows.
 */
#include "life.h"
#include "power.h"

#include <stdio.h>
#include "usb/usb.h"
#include "leddrv.h"
#include "CH58xBLE_LIB.h"
#include "button.h"
#if HW_KEY_COUNT == 4
#include "auxbtn.h"
#endif
#include "CH58x_common.h"
#include <string.h>
#include <stdlib.h>

#define GW            128                        /* virtual grid: 128 x 64,   */
#define GH            64                         /* about 17 panels in area   */
#define CW            ((GH + 31) / 32)           /* 32-bit words per column   */
#define TOP_MASK      (0xffffffffu >> (CW * 32 - GH))  /* used bits of the last word */

#define STATIC_TEST   0                          /* 1: fixed pattern, no Life */

#define FRAME_MS      50                         /* 20 camera frames a second */
#define GEN_FRAMES    1                          /* new generation every frame (0.05 s) */
#define CYCLE_FRAMES  400                        /* 20 s per in/out cycle     */
#define ORBIT_FRAMES  160                        /* 8 s per turn around the grid */
#define SCAN_HZ       8000                       /* panel scan while active   */
#define MS_TO_TMOS(ms) ((uint32_t)(ms) * 1000 / 625)
#define EVT_TICK      (1 << 0)

#define DENSITY       15                         /* % of cells alive at reseed */
#define STALL_LIMIT   180                        /* reseed after ~9 s stuck    */

#define Q             10
#define ONE           (1 << Q)                   /* 1.0 in Q10                */
#define FOCAL         (40 * ONE)                 /* pinhole focal length      */
#define DIST_MID      (88 * ONE)                 /* camera distance: middle   */
#define DIST_AMP      (32 * ONE)                 /* ... plus/minus this       */
#define ELEV_TILT     30                         /* in orbit the camera is ~42 deg above the plane ... */
#define LOOK_TILT     24                         /* ... and looks ~34 deg down: a little past the middle of
                                                    the grid, but never up to the horizon */
#define ELEV_TOP      64                         /* 90 deg: straight down     */
#define GRID_STEP     16                         /* floor line every 16 cells */
#define GRID_DUTY     0                          /* line brightness, of 63: none (it was 3) */
#define T_MAX         (8 * ONE)                  /* ignore hits farther than this */

extern void return_to_menu(void);

/* Shared with the display refresh in main.c: set while a grey-level effect
 * owns the panel. */
volatile uint8_t  life_gray_active = 0;

/* What the display interrupt shows: for each of the eight on-periods of each
 * double column, the port settings (pins to drive) and how long. Prepared by
 * gray_publish() so that the interrupt itself has almost nothing to do. */
volatile uint32_t life_gray_dir[8][LED_COLS / 2][2];   /* port A, port B    */
volatile uint16_t life_gray_it[8][LED_COLS / 2];       /* loop passes of 1/15 us;
                                                          bit 15: strong drive */
uint32_t life_gray_out[LED_COLS / 2][2];               /* the column's own pin */
uint32_t life_gray_mask[2];                            /* all LED pins      */

#include "build_stamp.h"
#include "gray_cal.h"                      /* gray_cal_it[n][k]: measured on-times */

static const int16_t sintab[256] = {
	    0,    25,    50,    75,   100,   125,   150,   175,   200,   224,   249,   273,   297,   321,   345,   369,
	  392,   415,   438,   460,   483,   505,   526,   548,   569,   590,   610,   630,   650,   669,   688,   706,
	  724,   742,   759,   775,   792,   807,   822,   837,   851,   865,   878,   891,   903,   915,   926,   936,
	  946,   955,   964,   972,   980,   987,   993,   999,  1004,  1009,  1013,  1016,  1019,  1021,  1023,  1024,
	 1024,  1024,  1023,  1021,  1019,  1016,  1013,  1009,  1004,   999,   993,   987,   980,   972,   964,   955,
	  946,   936,   926,   915,   903,   891,   878,   865,   851,   837,   822,   807,   792,   775,   759,   742,
	  724,   706,   688,   669,   650,   630,   610,   590,   569,   548,   526,   505,   483,   460,   438,   415,
	  392,   369,   345,   321,   297,   273,   249,   224,   200,   175,   150,   125,   100,    75,    50,    25,
	    0,   -25,   -50,   -75,  -100,  -125,  -150,  -175,  -200,  -224,  -249,  -273,  -297,  -321,  -345,  -369,
	 -392,  -415,  -438,  -460,  -483,  -505,  -526,  -548,  -569,  -590,  -610,  -630,  -650,  -669,  -688,  -706,
	 -724,  -742,  -759,  -775,  -792,  -807,  -822,  -837,  -851,  -865,  -878,  -891,  -903,  -915,  -926,  -936,
	 -946,  -955,  -964,  -972,  -980,  -987,  -993,  -999, -1004, -1009, -1013, -1016, -1019, -1021, -1023, -1024,
	-1024, -1024, -1023, -1021, -1019, -1016, -1013, -1009, -1004,  -999,  -993,  -987,  -980,  -972,  -964,  -955,
	 -946,  -936,  -926,  -915,  -903,  -891,  -878,  -865,  -851,  -837,  -822,  -807,  -792,  -775,  -759,  -742,
	 -724,  -706,  -688,  -669,  -650,  -630,  -610,  -590,  -569,  -548,  -526,  -505,  -483,  -460,  -438,  -415,
	 -392,  -369,  -345,  -321,  -297,  -273,  -249,  -224,  -200,  -175,  -150,  -125,  -100,   -75,   -50,   -25,
};
static inline int isin(int idx) { return sintab[idx & 255]; }
static inline int icos(int idx) { return sintab[(idx + 64) & 255]; }

/* Sine of a 16-bit angle (65536 = one turn), interpolated between table
 * entries so that slow camera moves do not advance in visible steps. */
int isin16(uint32_t a)
{
	int i = (a >> 8) & 255, f = a & 255;
	int s0 = sintab[i], s1 = sintab[(i + 1) & 255];
	return s0 + (((s1 - s0) * f) >> 8);
}
static inline int icos16(uint32_t a) { return isin16(a + 16384); }

/* How much of a pixel a cell covers (0..16 sixteenths) -> PWM on-time (0..63).
 * Neither the LEDs nor the eye are linear, so this follows a 2.2 power curve;
 * tune it from what the brightness test screen (KEY1 long) looks like. */
static const uint8_t duty_lut[17] = {
	0, 0, 1, 2, 3, 5, 7, 10, 14, 18, 22, 28, 33, 40, 47, 55, 63
};
/* Brightness test screen: the same curve as a ramp across the 44 columns. */
static const uint8_t ramp_lut[LED_COLS] = {
	1, 1, 1, 1, 1, 1, 1, 1, 2, 2, 3, 3, 4, 5, 5, 6, 7, 8, 9, 10, 12, 13, 14, 16, 17, 19, 21, 23, 25, 26, 29, 31, 33, 35, 38, 40, 43, 45, 48, 51, 54, 57, 60, 63
};
static int calib;                                 /* 1: brightness test screen */

static tmosTaskID life_taskid = INVALID_TASK_ID;
static uint32_t   cur[GW][CW];                    /* cur[x]: column x, bit y = row y */
static uint8_t    cur_lent;                       /* the board was lent out: Life starts afresh */
static uint32_t   hash1, hash2;                   /* hashes of the last two generations */
uint16_t          gray_back[8][LED_COLS];                 /* back buffer             */
static int        stall, paused, pattern_idx;
static int        topdown;                        /* 1: straight-down view   */
#define INTRO_HOLD    30                         /* 1.5 s flat                */
#define INTRO_MOVE    50                         /* 2.5 s moving out          */
static int        intro;                          /* frames since Life came on */
static uint32_t   orbit_q10;                      /* frames of orbit, Q10      */
static uint32_t   frame;

/* ---- classic patterns -------------------------------------------------- */
typedef struct { uint8_t w, h; const uint8_t *cells; } pattern_t;
static const uint8_t p_glider[] = {1,0, 2,1, 0,2, 1,2, 2,2, 0xff};
static const uint8_t p_lwss[]   = {1,0, 4,0, 0,1, 0,2, 4,2, 0,3, 1,3, 2,3, 3,3, 0xff};
static const uint8_t p_penta[]  = {2,0, 7,0, 0,1, 1,1, 3,1, 4,1, 5,1, 6,1, 8,1, 9,1, 2,2, 7,2, 0xff};
static const uint8_t p_rpent[]  = {1,0, 2,0, 0,1, 1,1, 1,2, 0xff};
static const uint8_t p_acorn[]  = {1,0, 3,1, 0,2, 1,2, 4,2, 5,2, 6,2, 0xff};
static const uint8_t p_gun[] = {
	0,4, 0,5, 1,4, 1,5, 10,4, 10,5, 10,6, 11,3, 11,7, 12,2, 12,8, 13,2, 13,8, 14,5,
	15,3, 15,7, 16,4, 16,5, 16,6, 17,5, 20,2, 20,3, 20,4, 21,2, 21,3, 21,4, 22,1, 22,5,
	24,0, 24,1, 24,5, 24,6, 34,2, 34,3, 35,2, 35,3, 0xff
};
static const pattern_t patterns[] = {
	{3,3,p_glider}, {5,4,p_lwss}, {10,3,p_penta}, {36,9,p_gun}, {3,3,p_rpent}, {7,3,p_acorn},
};
#define PATTERN_COUNT ((int)(sizeof(patterns)/sizeof(patterns[0])))

/* ---- Conway on the virtual grid (torus) -------------------------------- */

static inline void set_cell(int x, int y) { cur[x][y >> 5] |= 1u << (y & 31); }
static inline int  get_cell(int x, int y) { return (cur[x][y >> 5] >> (y & 31)) & 1u; }

static void seed_random(void)
{
	memset(cur, 0, sizeof(cur));
	for (int x = 0; x < GW; x++)
		for (int y = 0; y < GH; y++)
			if ((rand() % 100) < DENSITY) set_cell(x, y);
}

static void seed_pattern(int idx)
{
	const pattern_t *p = &patterns[idx];
	int ox = (GW - p->w) / 2, oy = (GH - p->h) / 2;
	if (ox < 0) ox = 0;
	if (oy < 0) oy = 0;
	memset(cur, 0, sizeof(cur));
	for (const uint8_t *c = p->cells; c[0] != 0xff; c += 2) {
		int x = ox + c[0], y = oy + c[1];
		if (x >= 0 && x < GW && y >= 0 && y < GH) set_cell(x, y);
	}
}

/* Fixed test picture: frame around the grid, an X in the middle, and a solid
 * 3x3 block near the top-left corner to tell the orientation. */
static void seed_test(void)
{
	memset(cur, 0, sizeof(cur));
	for (int x = 0; x < GW; x++) { set_cell(x, 0); set_cell(x, GH - 1); }
	for (int y = 0; y < GH; y++) { set_cell(0, y); set_cell(GW - 1, y); }
	for (int i = 0; i < GH; i++) {
		set_cell(GW / 2 - GH / 2 + i, i);
		set_cell(GW / 2 + GH / 2 - i, i);
	}
	for (int x = 2; x <= 4; x++)
		for (int y = 2; y <= 4; y++) set_cell(x, y);
}

/* Column shifted one row up / down, wrapping at the grid edge. */
static void rot_up(uint32_t *o, const uint32_t *v)
{
	uint32_t carry = (v[CW - 1] >> ((GH - 1) & 31)) & 1u;
	for (int k = 0; k < CW; k++) {
		uint32_t w = v[k];
		o[k] = (w << 1) | carry;
		carry = w >> 31;
	}
	o[CW - 1] &= TOP_MASK;
}
static void rot_down(uint32_t *o, const uint32_t *v)
{
	for (int k = 0; k < CW - 1; k++)
		o[k] = (v[k] >> 1) | (v[k + 1] << 31);
	o[CW - 1] = (v[CW - 1] >> 1) | ((v[0] & 1u) << ((GH - 1) & 31));
}

/* One generation, in place and a whole column at a time: the eight neighbour
 * columns (left/right, each also shifted up and down) are added with bitwise
 * adders, so all rows of a column are counted at once. Only the old values of
 * the previous column and of column 0 need to be kept aside. */
static void step(void)
{
	uint32_t first[CW], l[CW], c[CW];
	uint32_t lu[CW], ld[CW], ru[CW], rd[CW], cu[CW], cd[CW];

	memcpy(first, cur[0], sizeof(first));
	memcpy(l, cur[GW - 1], sizeof(l));

	for (int x = 0; x < GW; x++) {
		const uint32_t *r = (x == GW - 1) ? first : cur[x + 1];
		memcpy(c, cur[x], sizeof(c));
		rot_up(lu, l); rot_down(ld, l);
		rot_up(ru, r); rot_down(rd, r);
		rot_up(cu, c); rot_down(cd, c);

		for (int k = 0; k < CW; k++) {
			uint32_t s0 = lu[k] ^ l[k] ^ ld[k];
			uint32_t c0 = (lu[k] & l[k]) | (ld[k] & (lu[k] ^ l[k]));
			uint32_t s1 = ru[k] ^ r[k] ^ rd[k];
			uint32_t c1 = (ru[k] & r[k]) | (rd[k] & (ru[k] ^ r[k]));
			uint32_t s2 = cu[k] ^ cd[k], c2 = cu[k] & cd[k];

			uint32_t ones = s0 ^ s1 ^ s2;                      /* weight 1 */
			uint32_t ca   = (s0 & s1) | (s2 & (s0 ^ s1));      /* weight 2 */
			uint32_t sb   = c0 ^ c1 ^ c2;                      /* weight 2 */
			uint32_t cb   = (c0 & c1) | (c2 & (c0 ^ c1));      /* weight 4 */
			uint32_t twos = sb ^ ca;                           /* weight 2 */
			uint32_t cc   = sb & ca;                           /* weight 4 */

			/* alive next if count == 3, or count == 2 and alive now */
			cur[x][k] = twos & ~(cb | cc) & (ones | c[k]);
		}
		memcpy(l, c, sizeof(l));
	}
}

/* Hash of the whole grid; 0 is reserved for "empty". */
static uint32_t board_hash(void)
{
	uint32_t h = 2166136261u, any = 0;
	for (int x = 0; x < GW; x++)
		for (int k = 0; k < CW; k++) {
			h = (h ^ cur[x][k]) * 16777619u;
			any |= cur[x][k];
		}
	return any ? (h | 1u) : 0;
}

/* 0 or ONE. The grid repeats without end in both directions. */
static inline int cell(int gi, int gj)
{
	gi %= GW; if (gi < 0) gi += GW;
	gj %= GH; if (gj < 0) gj += GH;
	return get_cell(gi, gj) ? ONE : 0;
}

/* Brightness (0..ONE) of the floor lines at edge coordinate e (Q10 cells),
 * for a line of half-width w. */
static int floor_line(int e, int w)
{
	const int step = GRID_STEP * ONE;
	int m = e % step;
	if (m < 0) m += step;
	int d = m < step - m ? m : step - m;
	if (d >= w) return 0;
	return ((((w - d) << Q) / w) * (ONE / 2)) / w;
}

/* ---- perspective camera ------------------------------------------------ */

static void render(void)
{
	/* Distance on a slow sine; the camera circles the grid centre at a
	 * steady rate. Both repeat exactly, so the motion has no jump. */
	uint32_t ua = ((frame % CYCLE_FRAMES) << 16) / CYCLE_FRAMES;
	int D = DIST_MID + ((DIST_AMP >> Q) * isin16(ua));

	/* Every time Life comes on it starts as plain 2D - straight down, one
	 * cell per LED, square to the panel, no floor lines - holds that for
	 * INTRO_HOLD frames, and then moves out into the orbit over INTRO_MOVE
	 * frames. `out` goes from 0 (flat) to 1024 (in orbit), eased. */
	int out = 1024;
	if (intro < INTRO_HOLD + INTRO_MOVE) {
		int m = intro < INTRO_HOLD ? 0 : ((intro - INTRO_HOLD) * 1024) / INTRO_MOVE;
		out = (m * m * (3 * 1024 - 2 * m)) >> 20;
		intro++;
	}
	orbit_q10 += out;                       /* the orbit starts from rest */
	uint32_t az = (uint32_t)(((uint64_t)orbit_q10 << 6) / ORBIT_FRAMES);
	D = FOCAL + (int)(((int64_t)(D - FOCAL) * out) >> 10);
	uint32_t elev = topdown ? 16384 : 16384 - (uint32_t)(((16384 - ELEV_TILT * 256) * out) >> 10);
	uint32_t look = topdown ? 16384 : 16384 - (uint32_t)(((16384 - LOOK_TILT * 256) * out) >> 10);
	int ce = icos16(elev), se = isin16(elev);
	int sa = isin16(az), ca = icos16(az);

	/* Camera position C = D * (ce*sa, ce*ca, se). It looks towards the
	 * grid centre's side, but less steeply down than the centre lies:
	 * forward f = -(cl*sa, cl*ca, sl). */
	int cs = (ce * sa) >> Q, cc = (ce * ca) >> Q;
	int cl = icos16(look), sl = isin16(look);
	int fx = -((cl * sa) >> Q), fy = -((cl * ca) >> Q), fz = -sl;
	int Cx = ((D >> 4) * cs) >> (Q - 4);
	int Cy = ((D >> 4) * cc) >> (Q - 4);
	int Cz = ((D >> 4) * se) >> (Q - 4);

	/* Screen axes. "right" stays level with the grid plane (it is f turned a
	 * quarter turn about the vertical), so the horizon does not roll while
	 * orbiting; "down" = right x f completes the camera matrix. */
	int rx = ca, ry = -sa;
	int ux = (sa * sl) >> Q;
	int uy = (ca * sl) >> Q;
	int uz = -cl;

	const int cx = (LED_COLS - 1) * (ONE / 2);        /* screen centre             */
	const int cy = (LED_ROWS - 1) * (ONE / 2);
	const int halfw = (GW * ONE) / 2;           /* grid centre               */
	const int halfh = (GH * ONE) / 2;

	memset(gray_back, 0, sizeof(gray_back));

	if (calib) {
		for (int px = 0; px < LED_COLS; px++)
			for (int b = 0; b < 6; b++)
				if (ramp_lut[px] & (1 << b))
					gray_back[b + 2][px] = (1u << LED_ROWS) - 1;
		goto publish;
	}

	for (int px = 0; px < LED_COLS; px++) {
		int sx = (px << Q) - cx;
		for (int py = 0; py < LED_ROWS; py++) {
			int sy = (py << Q) - cy;

			/* ray through this pixel = f*FOCAL + right*sx + down*sy */
			int rdx = ((fx * (FOCAL >> Q)) + ((rx * sx + ux * sy) >> Q));
			int rdy = ((fy * (FOCAL >> Q)) + ((ry * sx + uy * sy) >> Q));
			int rdz = ((fz * (FOCAL >> Q)) + ((uz * sy) >> Q));
			if (rdz > -8)
				continue;                       /* never reaches the plane   */

			int t = ((-Cz) << Q) / rdz;         /* Q10, positive             */
			if (t <= 0 || t > T_MAX)
				continue;

			int hx = Cx + (int)(((int64_t)t * rdx) >> Q);
			int hy = Cy + (int)(((int64_t)t * rdy) >> Q);

			/* grid coordinates, sampled at cell centres */
			int ixq = hx + halfw - (ONE / 2);
			int iyq = hy + halfh - (ONE / 2);
			/* flat: put the cells exactly on the LEDs (the panel has an
			 * odd number of rows, the grid an even number) */
			iyq += ((ONE / 2) * (1024 - out)) >> 10;
			int gi = ixq >> Q, fxp = ixq & (ONE - 1);
			int gj = iyq >> Q, fyp = iyq & (ONE - 1);
			int top = (cell(gi, gj)     * (ONE - fxp) + cell(gi + 1, gj)     * fxp) >> Q;
			int bot = (cell(gi, gj + 1) * (ONE - fxp) + cell(gi + 1, gj + 1) * fxp) >> Q;
			int val = (top * (ONE - fyp) + bot * fyp) >> Q;   /* 0..ONE      */
			int duty = duty_lut[(val + 32) >> 6];

			/* Faint floor lines every GRID_STEP cells. A line is as wide
			 * as one cell or one pixel's footprint on the floor, whichever
			 * is larger, and fades as it widens, so distant lines blend
			 * into an even haze instead of breaking into dots. */
			int w = t >> 1;
			if (w < ONE / 2) w = ONE / 2;
			int g = floor_line(hx + halfw, w), g2 = floor_line(hy + halfh, w);
			if (g2 > g) g = g2;
			g = (((g * GRID_DUTY + ONE / 2) >> Q) * out) >> 10;
			if (g > duty) duty = g;

			uint16_t bit = 1u << py;
			for (int b = 0; b < 6; b++)
				if (duty & (1 << b)) gray_back[b + 2][px] |= bit;
		}
	}

publish:
	gray_publish();
}

/* ---- brightness display, shared with march.c ---------------------------- */

/* In the reel one effect does not cut to the next: the last 0.4 s of each
 * go down to black and the first 0.4 s of the next come up out of it. This
 * is how bright the panel is to be right now, 0..256 (of the light). */
#define SHOW_FADE 640                      /* ticks of 1/1600 s */
static uint8_t  show_on;
static uint32_t show_deadline, show_began;

static int show_fade(void) __attribute__((noinline));
static int show_fade(void)
{
	if (!show_on)
		return 256;
	uint32_t now = TMOS_GetSystemClock();
	int32_t in = (int32_t)(now - show_began), left = (int32_t)(show_deadline - now);
	int f = in < left ? in : left;
	if (f >= SHOW_FADE)
		return 256;
	if (f < 0)
		f = 0;
	f = f * 256 / SHOW_FADE;
	return f * f >> 8;                     /* the eye wants it slow at the dark end */
}

/* Show the frame drawn in gray_back: work out the port settings and on-time
 * for every period of every double column. */
static void frame_out(uint32_t began) __attribute__((noinline));

/* This runs from RAM, where code is several times faster than from flash:
 * it is done for every frame, 176 times over, and working out the pins from
 * flash took up to 9 ms of a frame. pin_code has, for each LED pin, its bit
 * in its port (and 0x80 for port B); gray_on() fills it in and checks what
 * is worked out here against led_dcol_masks(), which is used if they should
 * ever differ. */
static uint8_t pin_code[LED_COLS / 2 + 1];
static uint8_t pins_differ;

static inline __attribute__((always_inline)) uint32_t every_other(uint32_t x)   /* bit r -> bit 2r */
{
	x = (x | x << 8) & 0x00ff00ffu;
	x = (x | x << 4) & 0x0f0f0f0fu;
	x = (x | x << 2) & 0x33333333u;
	x = (x | x << 1) & 0x55555555u;
	return x;
}

/* The pins of port A and B to make outputs for the given LEDs of double
 * column d (besides the column's own pin); returns how many LEDs are lit. */
__HIGH_CODE
static int dcol_pins(int d, uint32_t c1, uint32_t c2, uint32_t *pa, uint32_t *pb)
{
	if (d == 0) {                              /* the first LEDs of the first two columns are switched */
		uint32_t t = (c1 ^ c2) & 1;
		c1 ^= t;
		c2 ^= t;
	}
	/* one bit per LED, row by row, is one bit per pin once a gap is made for the column's own pin */
	uint32_t v = every_other(c1) | every_other(c2) << 1;
	uint32_t low = (1u << d) - 1;
	v = (v & low) | (v & ~low) << 1;
	uint32_t a = 0, b = 0;
	int n = 0;
	for (const uint8_t *p = pin_code; v; v >>= 1, p++)
		if (v & 1) {
			uint32_t bit = 1u << (*p & 31);
			if (*p & 0x80) b |= bit; else a |= bit;
			n++;
		}
	*pa = a;
	*pb = b;
	return n;
}

__HIGH_CODE
void gray_publish(void)
{
	uint32_t began = RTC_GetCycle32k();
	int fade = show_fade();
	for (int k = 0; k < 8; k++) {
		for (int d = 0; d < LED_COLS / 2; d++) {
			uint32_t c1 = gray_back[k][2 * d], c2 = gray_back[k][2 * d + 1];
			if (!(c1 | c2) && !life_gray_it[k][d])
				continue;                          /* dark, and dark already */
			uint32_t m0 = 0, m1 = 0;
			uint16_t it = 0;
			/* All LEDs of a double column share one driving pin, so each
			 * is dimmer the more are lit, and a short on-time does not give
			 * exactly its share of light. The table has the on-time for
			 * every period and every number of LEDs lit together, measured
			 * with a camera so that each period gives twice the light of
			 * the one before, the same for any number lit. */
			if (c1 | c2) {
				int n = dcol_pins(d, c1, c2, &m0, &m1);
				m0 |= life_gray_out[d][0];
				m1 |= life_gray_out[d][1];
				if (pins_differ) {
					uint32_t m[4];
					led_dcol_masks(d, (uint16_t)c1, (uint16_t)c2, m);
					m0 = m[0]; m1 = m[1];
				}
				it = gray_cal_it[n - 1][k];
				if (fade < 256) {                  /* dimmer: every period shorter */
					int t = (it & 0x7fff) * fade >> 8;
					it = t < 3 ? 0 : (uint16_t)((it & 0x8000) | t);
				}
			}
			/* (most of the panel is the same from one frame to the next) */
			if (life_gray_it[k][d] == it && life_gray_dir[k][d][0] == m0 && life_gray_dir[k][d][1] == m1)
				continue;
			PFIC_DisableIRQ(TMR0_IRQn);
			life_gray_dir[k][d][0] = m0;
			life_gray_dir[k][d][1] = m1;
			life_gray_it[k][d] = it;
			PFIC_EnableIRQ(TMR0_IRQn);
		}
	}
	frame_out(began);
}

void gray_on(void)
{
	memset((void *)life_gray_it, 0, sizeof(life_gray_it));
	led_port_masks(&life_gray_mask[0], &life_gray_mask[1]);
	for (int d = 0; d < LED_COLS / 2; d++) {
		uint32_t m[4];
		led_dcol_masks(d, 0, 0, m);
		life_gray_out[d][0] = m[2];
		life_gray_out[d][1] = m[3];
	}
	/* the quick way of working out the pins (dcol_pins): does it agree with the driver's? */
	led_pin_codes(pin_code);
	pins_differ = 0;
	for (int d = 0; d < LED_COLS / 2; d++)
		for (int t = 0; t < 13; t++) {
			uint16_t c1 = (uint16_t)(t < 11 ? 1u << t : t == 11 ? 0x555 : 0x7ff);
			uint16_t c2 = (uint16_t)(t < 11 ? 0x400u >> t : t == 11 ? 0x2aa : 0x7ff);
			uint32_t m[4], a, b;
			led_dcol_masks(d, c1, c2, m);
			int n = dcol_pins(d, c1, c2, &a, &b);
			if ((a | life_gray_out[d][0]) != m[0] || (b | life_gray_out[d][1]) != m[1]
			    || n != __builtin_popcount(c1) + __builtin_popcount(c2))
				pins_differ = 1;
		}
	TMR0_TimerInit(FREQ_SYS / SCAN_HZ);       /* the interrupt sets its own periods */
	life_gray_active = 1;
	wdog_arm(1);
}

/* For measuring the panel with a camera (tools/badgefun/graycal/): stop
 * whatever is drawing and light n LEDs (0..22) in every "every"th double
 * column, in each of the eight periods for exactly the given time (as in
 * life_gray_it: passes of 1/15 us, bit 15 = strong drive, 0 = period off).
 * p = n, eight times as 16-bit numbers (low byte first), every. */
void gray_cal(const uint8_t *p)
{
	int n = p[0], every = p[17] ? p[17] : 1;
	uint16_t c1 = (uint16_t)((1u << ((n + 1) / 2)) - 1), c2 = (uint16_t)((1u << (n / 2)) - 1);
	fx_stop();
	show_stop();
	if (!life_gray_active)
		gray_on();
	for (int k = 0; k < 8; k++)
		for (int d = 0; d < LED_COLS / 2; d++) {
			uint32_t m[4];
			led_dcol_masks(d, c1, c2, m);
			PFIC_DisableIRQ(TMR0_IRQn);
			life_gray_dir[k][d][0] = m[0];
			life_gray_dir[k][d][1] = m[1];
			life_gray_it[k][d] = (n && d % every == 0) ? (uint16_t)(p[1 + 2 * k] | (p[2 + 2 * k] << 8)) : 0;
			PFIC_EnableIRQ(TMR0_IRQn);
		}
}

/* For checking the result the same way: the rows of a mask (two bytes, low
 * first) at one brightness 0..255, the other rows at another, drawn the way
 * any effect draws. p = mask, brightness, brightness of the rest. */
void gray_fill(const uint8_t *p)
{
	uint16_t mask = (uint16_t)(p[0] | (p[1] << 8)), rest = (uint16_t)(((1u << LED_ROWS) - 1) & ~mask);
	fx_stop();
	show_stop();
	if (!life_gray_active)
		gray_on();
	for (int k = 0; k < 8; k++)
		for (int x = 0; x < LED_COLS; x++)
			gray_back[k][x] = (uint16_t)(((p[2] >> k) & 1 ? mask : 0) | ((p[3] >> k) & 1 ? rest : 0));
	gray_publish();
}

/* The watchdog: while the effects run (from gray_on() to gray_off()) the
 * main loop has to come round at least every half second (it resets the
 * watchdog's count, see main()), or the chip is restarted. A hang - a stack
 * grown into the heap, a loop that never ends - then costs a restart and
 * not a press of the button inside the badge. The count goes up 458 times
 * a second and restarts the chip on passing 255. */
void wdog_arm(int on)
{
	WWDG_SetCounter(0);
	WWDG_ResetCfg(on ? ENABLE : DISABLE);
}

volatile uint8_t hang_request;             /* the USB command "hang": stop dead, to try the watchdog */

void gray_off(void)
{
	wdog_arm(0);
	life_gray_active = 0;
	TMR0_TimerInit((FREQ_SYS / 2000) / 2);    /* normal panel scan rate    */
}

/* ---- control ----------------------------------------------------------- */

static void reseed_random(void)
{
	uint16_t yr, mo, dy, hr, mn, sc;
	RTC_GetTime(&yr, &mo, &dy, &hr, &mn, &sc);
	srand(rand() ^ (hr * 3600 + mn * 60 + sc));
	seed_random();
	hash1 = hash2 = 0;
	stall = 0;
}

static void life_exit(void)
{
	tmos_stop_task(life_taskid, EVT_TICK);
	gray_off();
	return_to_menu();
}

/* ---- the show: all of them in turn, 3 to 8 seconds each ------------------
 * Each one keeps its state in its own variables and measures time from the
 * moment it is started, so stopping its frame task freezes it and starting
 * it again carries on from where it was. */
static void show_life(void) { life_start(NULL); }

/* White and Black: every LED fully lit, and nothing at all, drawn as fast
 * as it goes. The reel opens with three seconds of each after the badge is
 * switched on, and never again. They show how fast a frame can be when
 * drawing it takes no time: Black with nothing for the LEDs to do, White
 * with the most. */
static void show_off(void);
/* For measuring what lit LEDs cost: the USB command "blvl" and two bytes
 * makes Black light every LED at the level of the first byte (0..255), and
 * if the second is not 0 also do a fixed amount of pointless work per frame
 * (timed as p0), to see how much slower the same work goes. */
volatile uint8_t black_level, black_work;

static uint8_t white;                      /* it is White that is playing */

static void black_frame(void)
{
	int level = white ? 255 : black_level;
	if (black_work) {
		volatile uint32_t x = 0;
		for (int i = 0; i < 50000; i++) x += (uint32_t)i;
		prof(0);
	}
	for (int k = 0; k < 8; k++)
		for (int x = 0; x < LED_COLS; x++)
			gray_back[k][x] = (level >> k & 1) ? (uint16_t)((1u << LED_ROWS) - 1) : 0;
	gray_publish();
}

static void black_start(void);
static void white_start(void)
{
	black_start();
	white = 1;
}

static void black_start(void)
{
	white = 0;
	gray_on();
	black_frame();
	btn_onOnePress(KEY1, NULL);
	btn_onLongPress(KEY1, NULL);
	btn_onOnePress(KEY2, NULL);
	btn_onLongPress(KEY2, show_off);
	fx_start(black_frame, 1);
}

static void (*const show_list[])(void) = {
	fluid_start,
	roto_start, rocket_start, show_life, march_start,      /* (Road, Sponge, Skim, Bulb and Julia are left out) */
	swarm_start, gasket_start, mandel_start, ship_start,   /* (Hole is set aside: put hole_start here) */
	link_start,
	white_start, black_start,              /* last, and not part of the round: only at the start */
};
#define SHOW_COUNT ((int)(sizeof(show_list) / sizeof(show_list[0])))
#define REEL_COUNT (SHOW_COUNT - 2)        /* those that take turns */
static uint8_t  show_on;
static int      show_idx;
static uint32_t show_deadline;

/* Holding KEY1 during the show switches the badge off (KEY1 wakes it). */
static void show_off(void)
{
	show_on = 0;
	fx_stop();
	tmos_stop_task(life_taskid, EVT_TICK);
	gray_off();
	/* Go dark at once, so the hold is seen to have worked, and switch off
	 * only when the button is let go: the badge wakes on a press of this
	 * same button, and a bouncing release would turn it straight back on. */
	PFIC_DisableIRQ(TMR0_IRQn);
	leds_releaseall();
	while (KEY1_IS_DOWN())
		DelayMs(10);
	DelayMs(200);
	poweroff();
}

/* For working on a few of them: the USB command "reel" followed by one
 * byte for each wanted (its place in the list above, from 0) makes the
 * reel play only those, in that order; "reel" alone gives all again. */
volatile uint8_t show_pick[16], show_picks;
static uint8_t show_pos;

static void show_play(void);
static void show_next(void)
{
	fx_stop();
	tmos_stop_task(life_taskid, EVT_TICK);
	if (show_picks) {
		show_pos = (uint8_t)((show_pos + 1) % show_picks);
		show_idx = show_pick[show_pos] % SHOW_COUNT;
	} else
		show_idx = show_idx == REEL_COUNT ? REEL_COUNT + 1          /* after White, Black */
		         : show_idx + 1 >= REEL_COUNT ? 0 : show_idx + 1;
	show_play();
}

static void show_play(void)
{
	/* Every one has its fixed time, in seconds. Fluid starts afresh every
	 * time (its memory is Life's too) and is cut before the name comes
	 * back; Julia, Picture and Link are over when their time is up; Mandel gets
	 * its time at each of its four places; the others carry on from where
	 * they were. */
	void (*now)(void) = show_list[show_idx];
	uint32_t turn = (now == fluid_start || now == hole_start ? 8 : now == show_life ? 9 : now == march_start ? 6
	               : now == swarm_start ? 8 : now == gasket_start ? 6 : now == ship_start ? 9
	               : now == mandel_start ? 6 : now == julia_start ? 12 : now == black_start || now == white_start ? 3 : 6) * 1600u;
	if (now == mandel_start)
		turn *= (uint32_t)mandel_tour(turn);
	if (now == roto_start)
		turn = roto_tour_ticks();                      /* 9 s: its tour once, up to the rest on the eye */
	if (now == link_start)
		turn = link_pass_ticks();                      /* 11 s: it rolls by once */
	show_began = TMOS_GetSystemClock();
	show_deadline = show_began + turn;
	show_list[show_idx]();
	if (now == rocket_start)                           /* one launch: how long, it knows once it has begun */
		show_deadline = show_began + rocket_ticks();
	btn_onLongPress(KEY1, show_off);       /* in place of that one's own use of it */
}

/* Called after every frame: time to move on? */
static int show_check(void)
{
	if (!show_on || (int32_t)(TMOS_GetSystemClock() - show_deadline) < 0)
		return 0;
	show_next();
	return 1;
}

void show_start(void)
{
	static uint8_t opened;                 /* White and Black have been shown: they come once, after switching on */
	show_on = 1;
	if (!opened) {
		opened = 1;
		show_idx = REEL_COUNT;
		show_play();
		return;
	}
	show_idx = REEL_COUNT - 1;
	show_next();
}

void show_stop(void) { show_on = 0; }

static uint16_t life_task(tmosTaskID id, uint16_t events)
{
	if (events & EVT_TICK) {
		frame_begins();
#if STATIC_TEST
		if (!paused)
			frame++;
#else
		frame++;
		if (!paused && (frame % GEN_FRAMES) == 0) {
			step();
			/* empty, unchanged, or flipping between two states */
			uint32_t h = board_hash();
			int stuck = !h || h == hash1 || h == hash2;
			hash2 = hash1;
			hash1 = h;
			if (stuck) { if (++stall >= STALL_LIMIT) reseed_random(); }
			else stall = 0;
		}
#endif
		prof(0);                               /* the game itself */
		render();
		if (!show_check())
			tmos_start_task(life_taskid, EVT_TICK, MS_TO_TMOS(FRAME_MS));
		return events ^ EVT_TICK;
	}
	return 0;
}

#if STATIC_TEST
static void on_reseed(void)       { topdown = !topdown; }
#else
static void on_reseed(void)       { reseed_random(); paused = 0; }
#endif
static void on_pause_toggle(void) { paused = !paused; }
static void on_calib_toggle(void) { calib = !calib; }
static void to_march(void)
{
	tmos_stop_task(life_taskid, EVT_TICK);
	march_start();
}
static void on_next_pattern(void)
{
	seed_pattern(pattern_idx);
	pattern_idx = (pattern_idx + 1) % PATTERN_COUNT;
	hash1 = hash2 = 0;
	stall = 0; paused = 0;
}

/* ---- shared frame timer for the other effects --------------------------- */

static tmosTaskID fx_taskid = INVALID_TASK_ID;
static void (*fx_frame)(void);
static int fx_ms;

/* ---- frames and figures out over USB ------------------------------------
 *
 * The USB command "strm" followed by one byte N makes the badge send the
 * frames it shows to the PC: N = 1 every one, N = 5 every fifth, N = 0 (or
 * no byte) none, which is how it starts. A frame goes out as 12 bytes
 *    a5 5a 'F' 'Z', frame number (2 bytes, low first), fade (0..255, the
 *    reel's fading between scenes: of 255), scene (place in the reel, 255
 *    outside it), when it was shown (4 bytes, low first: milliseconds
 *    since the badge started)
 * and then gray_back, 8 bit-planes of 44 columns of 16 bits (bit y of plane
 * k of column x is bit k of the light, 0..255, of the LED in column x, row
 * y): first the low bytes of all 352 columns, then the high bytes, each
 * half packed by itself into runs. A byte c below 128: the c + 1 bytes
 * that follow, as they are. A byte c from 128 up: the next byte, c - 125
 * times (3 to 130). There is no length: whoever unpacks stops at 704
 * bytes. If nobody takes the frames (30 in a row not sent) the sending
 * stops.
 *
 * Once a second, sending or not, a line of text with what the last second
 * was like (times in microseconds, averaged over its frames):
 *    stat fx=<effect> fps=<frames shown> v=<build> up=<seconds since start>
 *    scene=<place in the reel, -1 outside> draw=<from one frame shown to
 *    the next begun: drawing, and waiting for the frame timer> pub=<working
 *    out the LED timing> usb=<sending the frame> maxf=<longest frame>
 *    sent=<frames sent> fail=<frames not sent> every=<N>
 *    flash=<bytes of flash used> fmax=<of how many> code=<bytes of RAM
 *    holding code that has to run fast> vars=<RAM for variables>
 *    heap=<RAM handed out by malloc> stk=<the most stack used so far>
 *    rmax=<RAM in all> quick=<1: the quick way of working out pins is in use>
 *    rst=<why the chip last started: 1 power, 2 the watchdog, 0 or 3 a reset asked for>
 * draw + pub + usb is the time of a frame. What is left of rmax after code,
 * vars, heap and stk has never been used. The stack's high mark is found by
 * filling the free memory with a pattern at the start (mem_paint(), called
 * first thing in main) and looking how much of it is still there. tools/badgefun/viewer.py reads
 * all this and shows it in a web browser. */
volatile uint8_t stream_every;
static uint8_t  st_fails;                  /* frames not sent, in a row      */
static uint16_t st_seq, st_frames, st_sent, st_failed;
static uint32_t st_bytes;                  /* of frames, as sent */
static uint32_t st_end, st_draw, st_pub, st_usb, st_maxf, st_told;
static uint32_t st_wait, st_cyc0, st_prof[4], st_mark;
volatile uint32_t isr_count, isr_busy;     /* LED interrupts, and passes of their waiting loop */

/* Called by whatever starts drawing a frame: the time since the last one
 * was shown has been waiting (the frame timer, other tasks). */
void frame_begins(void)
{
	st_mark = RTC_GetCycle32k();
	if (st_mark - st_end < 65536u) st_wait += st_mark - st_end;
}

/* For finding out where a frame's time goes: the time since the last mark
 * (or the beginning of the frame) is added to part i (0..3). */
void prof(int i)
{
	uint32_t now = RTC_GetCycle32k();
	st_prof[i] += now - st_mark;
	st_mark = now;
}


extern char _ebss[], _eusrstack[], _data_lma[], _data_vma[], _edata[], _highcode_vma_end[];
extern void *_sbrk(ptrdiff_t incr);
#define RAM_START 0x20003800u
#define FLASH_SIZE (448u * 1024)
#define PAINT 0x5afe5afeu

void mem_paint(void)
{
	uint32_t *top = (uint32_t *)__builtin_frame_address(0) - 16;
	for (uint32_t *p = (uint32_t *)_ebss; p < top; p++)
		*p = PAINT;
}

/* The most stack used so far, in bytes. */
static unsigned stack_peak(void)
{
	uint32_t *p = (uint32_t *)(((uintptr_t)_sbrk(0) + 3) & ~(uintptr_t)3);
	while (p < (uint32_t *)_eusrstack && *p == PAINT)
		p++;
	return (unsigned)(_eusrstack - (char *)p);
}

static void frame_out(uint32_t began)
{
	while (hang_request)
		;
	uint32_t shown = RTC_GetCycle32k();
	st_seq++;
	if (stream_every && st_seq % stream_every == 0) {
		int fade = show_fade();
		/* The frame goes out packed, a USB packet at a time: after the head
		 * (mark, number, fade, scene, and the time in ms since the start),
		 * the 704 bytes of gray_back - first the low byte of each of its 352
		 * columns, then the high bytes, so that like lies by like - as runs. A byte c below 128: the c + 1 bytes after
		 * it as they are. From 128: the one byte after it, c - 125 times
		 * (3 to 130). */
		uint32_t ticks = TMOS_GetSystemClock();
		uint32_t ms = ticks / 8 * 5 + ticks % 8 * 5 / 8;   /* when it was shown */
		uint8_t pk[64] = { 0xa5, 0x5a, 'F', 'Z', (uint8_t)st_seq, (uint8_t)(st_seq >> 8),
		                   (uint8_t)(fade > 255 ? 255 : fade), (uint8_t)(show_on ? show_idx : 255),
		                   (uint8_t)ms, (uint8_t)(ms >> 8), (uint8_t)(ms >> 16), (uint8_t)(ms >> 24) };
		const uint8_t *src = (const uint8_t *)gray_back;
		int n = 12, lit = -1, ok = 1;                       /* lit: where the count of the open stretch of plain bytes is */
		/* (Only full packets but the last: a short one ends the PC's read,
		 * and it takes half a millisecond to begin the next.) */
#define PUT(x) do { pk[n++] = (x); if (n == 64) { ok = ok && cdc_tx_fast(pk, 64, 3000) == 0; st_bytes += 64; n = 0; lit = -1; } } while (0)
		for (int half = 0; half < 2; half++) {
			const uint8_t *p = src + half, *end = p + sizeof(gray_back);
			while (p < end && ok) {
				uint8_t b = *p;
				const uint8_t *q = p + 2, *stop = end - p > 260 ? p + 260 : end;
				while (q < stop && *q == b) q += 2;            /* how many alike? (130 at the most) */
				if (q - p >= 6) {
					PUT((uint8_t)(125 + ((q - p) >> 1)));
					PUT(b);
					lit = -1;
					p = q;
				} else {
					if (lit < 0) { lit = n; PUT(0); }              /* (if that filled the packet, it stays a stretch of one) */
					else pk[lit]++;
					PUT(b);
					p += 2;
				}
			}
		}
#undef PUT
		if (ok && n) {
			ok = cdc_tx_fast(pk, n, 3000) == 0;
			st_bytes += (uint32_t)n;
		}
		if (ok) {
			st_sent++;
			st_fails = 0;
		} else {
			st_failed++;
			if (++st_fails >= 30)
				stream_every = 0;
		}
	}
	uint32_t end = RTC_GetCycle32k();
	if (began - st_end < 65536u) {                         /* (not the first, not over the clock's wrap) */
		st_frames++;
		st_draw += began - st_end;
		st_pub += shown - began;
		st_usb += end - shown;
		if (end - st_end > st_maxf) st_maxf = end - st_end;
	}
	st_end = end;

	uint32_t now = TMOS_GetSystemClock();
	if (now - st_told >= 1600) {
		uint32_t n = st_frames ? st_frames : 1;
		/* the 32 kHz clock is not exactly that: by the system clock, how long is one of its cycles? */
		uint32_t cyc = RTC_GetCycle32k() - st_cyc0;
		uint32_t span = (now - st_told) * 625u;                /* microseconds */
#undef CYC_US
#define CYC_US(c) ((uint32_t)((uint64_t)(c) * span / (cyc ? cyc : 1)))
		/* (written out by hand, a USB packet at a time: the C library's
		 * printf would need several hundred bytes of stack, here at the
		 * deepest point of every frame) */
		static const char keys[] =
			"fx\0fps\0v\0up\0scene\0draw\0pub\0usb\0maxf\0sent\0fail\0every\0wait\0p0\0p1\0p2\0p3\0"
			"irq\0busy\0cyc\0flash\0fmax\0code\0vars\0heap\0stk\0rmax\0quick\0rst\0bytes\0";
		const uint32_t vals[] = {
			(uint32_t)(uintptr_t)fx_frame, st_frames, 0, now / 1600, (uint32_t)(show_on ? show_idx : -1),
			CYC_US(st_draw / n), CYC_US(st_pub / n), CYC_US(st_usb / n), CYC_US(st_maxf), st_sent, st_failed,
			stream_every, CYC_US(st_wait / n), CYC_US(st_prof[0] / n), CYC_US(st_prof[1] / n),
			CYC_US(st_prof[2] / n), CYC_US(st_prof[3] / n), isr_count, isr_busy, cyc,
			(uint32_t)((uintptr_t)_data_lma + (_edata - _data_vma)), FLASH_SIZE,
			(uint32_t)((uintptr_t)_highcode_vma_end - RAM_START), (uint32_t)(_ebss - _highcode_vma_end),
			(uint32_t)((char *)_sbrk(0) - _ebss), stack_peak(), (uint32_t)((uintptr_t)_eusrstack - RAM_START),
			!pins_differ, R8_RESET_STATUS & RB_RESET_FLAG, st_bytes };
		char msg[64], *p = msg;
		const char *key = keys;
		int ok = 1;
		memcpy(p, "stat", 4); p += 4;
		for (unsigned i = 0; i < sizeof(vals) / sizeof(vals[0]) && ok; i++) {
			*p++ = ' ';
			while (*key) *p++ = *key++;
			key++;
			*p++ = '=';
			if (i == 2) {                                      /* the build, as it is written */
				for (const char *b = BUILD_STAMP + 2; *b; b++) *p++ = *b;
			} else {
				uint32_t v = vals[i];
				char digits[10];
				int nd = 0;
				if (i == 4 && (int32_t)v < 0) { *p++ = '-'; v = 0u - v; }
				do { digits[nd++] = (char)('0' + v % 10); v /= 10; } while (v);
				while (nd) *p++ = digits[--nd];
			}
			if (p - msg > 40) {                                /* room for one more is not certain: send */
				ok = cdc_tx_fast((uint8_t *)msg, (int)(p - msg), 2000) == 0;
				p = msg;
			}
		}
		if (ok) {
			*p++ = '\r'; *p++ = '\n';
			cdc_tx_fast((uint8_t *)msg, (int)(p - msg), 2000);
		}
		st_frames = st_sent = st_failed = 0;
		st_bytes = 0;
		st_draw = st_pub = st_usb = st_maxf = 0;
		st_wait = st_prof[0] = st_prof[1] = st_prof[2] = st_prof[3] = 0;
		isr_count = isr_busy = 0;
		st_told = TMOS_GetSystemClock();
		st_end = st_cyc0 = RTC_GetCycle32k();                        /* the telling is not part of the next frame */
	}
}

/* On the USB command "gdmp": send the frame that was just drawn, as text,
 * a line of 44 two-digit hex numbers (the light of each LED, 0..255) per
 * row between "DUMP" and "END". For seeing on a PC what the panel shows. */
volatile uint8_t gray_dump_request;

static void gray_dump(void)
{
	char line[2 * LED_COLS + 3];
	cdc_tx_poll((uint8_t *)"DUMP\r\n", 6, 20);
	for (int y = 0; y < LED_ROWS; y++) {
		for (int x = 0; x < LED_COLS; x++) {
			int level = 0;
			for (int k = 0; k < 8; k++)
				level |= ((gray_back[k][x] >> y) & 1) << k;
			line[2 * x] = "0123456789abcdef"[level >> 4];
			line[2 * x + 1] = "0123456789abcdef"[level & 15];
		}
		line[2 * LED_COLS] = '\r';
		line[2 * LED_COLS + 1] = '\n';
		for (int off = 0; off < 2 * LED_COLS + 2; off += 30)
			cdc_tx_poll((uint8_t *)line + off, 2 * LED_COLS + 2 - off < 30 ? 2 * LED_COLS + 2 - off : 30, 20);
	}
	cdc_tx_poll((uint8_t *)"END\r\n", 5, 20);
}

/* The next frame: after fx_ms, or - for those that ask for 2 ms or less,
 * which is to say as soon as possible - at once, as soon as the other
 * tasks have had their turn. */
static void fx_again(void)
{
	if (fx_ms <= 2)
		tmos_set_event(fx_taskid, EVT_TICK);
	else
		tmos_start_task(fx_taskid, EVT_TICK, MS_TO_TMOS(fx_ms));
}

static uint16_t fx_task(tmosTaskID id, uint16_t events)
{
	if (events & EVT_TICK) {
		if (fx_frame) {
			frame_begins();
			fx_frame();
			if (gray_dump_request) {
				gray_dump_request = 0;
				gray_dump();
			}
			if (!show_check())
				fx_again();
		}
		return events ^ EVT_TICK;
	}
	return 0;
}

void fx_start(void (*frame)(void), int ms)
{
	fx_frame = frame;
	fx_ms = ms;
	fx_again();
}

void fx_stop(void)
{
	fx_frame = NULL;
	tmos_stop_task(fx_taskid, EVT_TICK);
}

/* The board's memory (1024 bytes), for an effect that needs more than there
 * is while Life is not running. Life starts with a new colony afterwards. */
void *life_lend_grid(void)
{
	cur_lent = 1;
	return cur;
}

void life_init(void)
{
	life_taskid = TMOS_ProcessEventRegister(life_task);
	fx_taskid = TMOS_ProcessEventRegister(fx_task);
}

void life_start(uint16_t *fb)
{
	(void)fb;
	static uint8_t started;                /* later starts pick up where it was */
	int first = !started;
	started = 1;
	if (first) { pattern_idx = 0; paused = 0; stall = 0; frame = 0; }
	intro = 0;                              /* start flat, then move out */
	orbit_q10 = 0;
	gray_on();
#if STATIC_TEST
	(void)reseed_random; (void)step; (void)board_hash; (void)seed_pattern;
	topdown = 0;
	calib = 0;
	(void)on_next_pattern;
	seed_test();
#else
	if (first || cur_lent) reseed_random();
	cur_lent = 0;
#endif
	render();

#if HW_KEY_COUNT == 4
	btn_onOnePress(KEY1, NULL); btn_onOnePress(KEY2, NULL);
	btn_onLongPress(KEY1, NULL); btn_onLongPress(KEY2, NULL);
	auxbtn_onOnePress(KEY3, on_reseed);
	auxbtn_onOnePress(KEY4, life_exit);
#else
	btn_onOnePress(KEY1, on_reseed);
	btn_onLongPress(KEY1, on_calib_toggle);   /* brightness bars on / off */
	(void)on_pause_toggle;
	btn_onOnePress(KEY2, STATIC_TEST ? on_calib_toggle : to_march);
	(void)on_next_pattern;
	btn_onLongPress(KEY2, life_exit);
#endif

	tmos_start_task(life_taskid, EVT_TICK, MS_TO_TMOS(FRAME_MS));
}
