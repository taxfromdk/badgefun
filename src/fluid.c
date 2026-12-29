/* Fluid: a name written in ink on a sheet of water, a bright particle that
 * shoots up through it from below and stirs it away, and a camera that
 * floats above.
 *
 * The water is Jos Stam's "Real-Time Fluid Dynamics for Games" (2003): a
 * velocity field that is pushed (by the particle), made free of sources and
 * sinks (the "project" step: a pressure is found by relaxation and its slope
 * taken off the velocity) and carried along by itself ("advect", by looking
 * back along the flow to where the water came from); the ink is carried along
 * by the same flow in the same way. Looking back and taking the mix of the
 * four cells there is what blurs the ink, as it does in Stam's solver.
 * It blurs the water's turning away too, so the turning is put back the way
 * Fedkiw, Stam and Jensen do it ("vorticity confinement", 2001): where the
 * water spins, it is pushed round the middle of the spin a little more.
 *
 * Cut down for a badge with very little RAM:
 *   - the sheet is 32 x 16 cells of ink, one byte each; it has edges, beyond
 *     them is nothing;
 *   - the velocity is on a grid half as fine, 16 x 8, one byte per component
 *     (1/32 of a cell per step); what does not fit in a byte is rounded up
 *     or down by chance, so that slow water keeps moving on average;
 *   - everything else a step needs (pressure, the copies to look back into)
 *     lives in the display's back buffer, which is free between frames.
 *
 * The sheet is not the panel: a camera looks down on it, drifting, turning a
 * little and coming closer and going away again, and each LED shows the mix
 * of the four cells it looks at.
 *
 * The particle, the camera and the 12 seconds run on the clock; the water
 * takes a step per frame, as many as the badge manages. Every cell also
 * leaks a little of its ink, so it all ends in black; then the name is
 * written afresh. The name is set in the font of FOSSASIA's Badge Magic app
 * (fluid_text.h, made by tools/badgefun/make_fluid_text.py).
 *
 *   KEY1 short : write the name afresh
 *   KEY2 short : the next effect (Mandel)
 *   KEY2 long  : the menu
 */
#include "life.h"

#include <stdlib.h>
#include <string.h>

#include "CH58x_common.h"
#include "CH58xBLE_LIB.h"
#include "button.h"
#include "leddrv.h"

#define GW          32                     /* the sheet of ink */
#define GH          16
#include "fluid_text.h"                    /* fluid_text[GH][GW] */

#define FRAME_MS    2
#define STIR_TICKS  (12 * 1600)            /* 12 s of stirring ... */
#define FADE_TICKS  (1600 * 3 / 2)         /* ... 1.5 s of fading  */
#define VW          (GW / 2)               /* velocity grid: cells of 2 x 2 ink cells */
#define VH          (GH / 2)
#define VN          (VW * VH)
#define ONE         32                     /* velocity 1.0: a velocity cell a step */
#define SPIN        5                      /* of 32: how much of a cell's spin is put back each step */
#define PASS_TICKS  (1600 * 5 / 2)         /* the particle comes through every 2.5 s ... */
#define FLY_TICKS   640                    /* ... and takes 0.4 s over it */
#define LEAK        63                     /* of 64: the ink that is left after a leak */
#define RELAX       8                      /* turns of the pressure relaxation */

void return_to_menu(void);

static uint8_t  ink[GH][GW];               /* how much ink, 0..255 */
static int8_t   vel[2][VN];                /* x and y, in 1/ONE velocity cell a step */
static uint32_t age, last_clock;           /* ticks of 1/1600 s since the name was written */
static uint32_t cam_clock;                 /* the camera's own time: it never starts afresh */
static uint8_t  written, frame_no;
static int      part[2], part_was[2];      /* the particle: ink cells, Q8 */

/* The display's back buffer, borrowed between frames. */
#define SCRATCH ((void *)gray_back)

static int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

/* 0..255, at random: added before bits are cut off a number, it makes the
 * cutting round up or down by chance, right on average. */
static int dither(void)
{
	static uint32_t r = 1;
	r = r * 1664525u + 1013904223u;
	return (int)(r >> 24);
}

static int isqrt(int v)
{
	int r = 0;
	for (int bit = 1 << 14; bit; bit >>= 1)
		if ((r + bit) * (r + bit) <= v)
			r += bit;
	return r;
}

/* Velocity at cell (i, j); the edges hold the water still. */
static inline int vat(const int8_t *f, int i, int j)
{
	return (i < 0 || i >= VW || j < 0 || j >= VH) ? 0 : f[j * VW + i];
}

/* Velocity at a point given in velocity cells (Q8), mixed from the four round it. */
static int sample_vel(const int8_t *f, int x, int y)
{
	x -= 128;                              /* cell centres are at .5 */
	y -= 128;
	int i = x >> 8, j = y >> 8, fx = x & 255, fy = y & 255;
	int a = vat(f, i, j), b = vat(f, i + 1, j), c = vat(f, i, j + 1), d = vat(f, i + 1, j + 1);
	return ((a * (256 - fx) + b * fx) * (256 - fy) + (c * (256 - fx) + d * fx) * fy + (dither() << 8)) >> 16;
}

static void write_name(void)
{
	for (int y = 0; y < GH; y++)                           /* shown at 6/10 of full brightness: the particle is brighter */
		for (int x = 0; x < GW; x++)
			ink[y][x] = (uint8_t)(fluid_text[y][x] * 3 / 8);
	memset(vel, 0, sizeof(vel));
	age = 0;
}

/* Where the particle is at a time (ink cells, Q8). Every 2.5 s it comes
 * from below the letters and shoots up through them, a little aslant, each
 * time through another part of the name; the rest of the time it is away
 * above the sheet, and the water is left to turn. */
static void particle(uint32_t ticks, int p[2])
{
	static const int8_t where[] = { 9, 22, 15, 26, 6, 19 };
	uint32_t pass = ticks / PASS_TICKS, t = ticks % PASS_TICKS;
	int x = where[pass % 6], lean = (pass & 1) ? 3 : -3;
	if (t > FLY_TICKS)
		t = FLY_TICKS;
	p[1] = ((GH + 5) << 8) - (int)(t * ((GH + 10) << 8) / FLY_TICKS);
	p[0] = (x << 8) + lean * (int)(t * 256 / FLY_TICKS);
}

/* The particle drags the water it flies through along: the cell it is in
 * takes up its speed, the cells beside it half of it. The water it pushes
 * ahead has to come back round its sides: a pair of whirls. */
static void push(const int p[2], const int was[2])
{
	int vx = (p[0] - was[0]) * ONE / 512, vy = (p[1] - was[1]) * ONE / 512;   /* velocity cells a step */
	int ci = p[0] >> 9, cj = p[1] >> 9;
	for (int j = cj - 1; j <= cj + 1; j++)
		for (int i = ci - 1; i <= ci + 1; i++) {
			if (i < 0 || i >= VW || j < 0 || j >= VH)
				continue;
			int w = (i == ci && j == cj) ? 8 : (i == ci || j == cj) ? 4 : 0;      /* of 8 */
			int8_t *u = &vel[0][j * VW + i], *v = &vel[1][j * VW + i];
			*u = (int8_t)clampi(*u + (vx - *u) * w / 8, -127, 127);
			*v = (int8_t)clampi(*v + (vy - *v) * w / 8, -127, 127);
		}
}

/* Stam's project(): find the pressure whose slope, taken off the velocity,
 * leaves no cell gaining or losing water. */
static void project(void)
{
	int16_t *p = SCRATCH, *div = p + VN;
	memset(p, 0, VN * sizeof(int16_t));
	for (int j = 0; j < VH; j++)                           /* what flows out of each cell (x4 for precision) */
		for (int i = 0; i < VW; i++)
			div[j * VW + i] = (int16_t)((vat(vel[0], i + 1, j) - vat(vel[0], i - 1, j)
			                           + vat(vel[1], i, j + 1) - vat(vel[1], i, j - 1)) * 4);
	for (int turn = 0; turn < RELAX; turn++) {
		int n = 0;
		for (int j = 0; j < VH; j++)
			for (int i = 0; i < VW; i++, n++) {
				int sum = p[i > 0 ? n - 1 : n] + p[i < VW - 1 ? n + 1 : n]
				        + p[j > 0 ? n - VW : n] + p[j < VH - 1 ? n + VW : n];
				p[n] = (int16_t)((sum - div[n]) >> 2);
			}
	}
	for (int j = 0; j < VH; j++)
		for (int i = 0; i < VW; i++) {
			int n = j * VW + i;
			int gx = p[i < VW - 1 ? n + 1 : n] - p[i > 0 ? n - 1 : n];
			int gy = p[j < VH - 1 ? n + VW : n] - p[j > 0 ? n - VW : n];
			vel[0][n] = (int8_t)clampi((vel[0][n] * 16 - gx + (dither() >> 4)) >> 4, -127, 127);
			vel[1][n] = (int8_t)clampi((vel[1][n] * 16 - gy + (dither() >> 4)) >> 4, -127, 127);
		}
}

/* Vorticity confinement: find how much the water spins in each cell, and
 * push it round the places where it spins most. */
static void keep_spinning(void)
{
	int16_t *w = SCRATCH;
	for (int j = 0; j < VH; j++)
		for (int i = 0; i < VW; i++)
			w[j * VW + i] = (int16_t)(vat(vel[1], i + 1, j) - vat(vel[1], i - 1, j)
			                        - vat(vel[0], i, j + 1) + vat(vel[0], i, j - 1));
	for (int j = 1; j < VH - 1; j++)
		for (int i = 1; i < VW - 1; i++) {
			int n = j * VW + i;
			int gx = abs(w[n + 1]) - abs(w[n - 1]), gy = abs(w[n + VW]) - abs(w[n - VW]);
			int len = isqrt(gx * gx + gy * gy);
			if (!len)
				continue;
			/* towards the middle of the spin is (gx, gy) / len; the push is across that */
			int fx = gy * w[n] * SPIN / len, fy = -gx * w[n] * SPIN / len;        /* x 64 */
			vel[0][n] = (int8_t)clampi(vel[0][n] + ((fx + (dither() >> 2)) >> 6), -127, 127);
			vel[1][n] = (int8_t)clampi(vel[1][n] + ((fy + (dither() >> 2)) >> 6), -127, 127);
		}
}

/* Stam's advect() for the velocity itself. */
static void advect_velocity(void)
{
	int8_t *old = SCRATCH;
	memcpy(old, vel, sizeof(vel));
	for (int j = 0; j < VH; j++)
		for (int i = 0; i < VW; i++) {
			int n = j * VW + i;
			int x = (i << 8) + 128 - old[n] * 256 / ONE;       /* where this water was */
			int y = (j << 8) + 128 - old[VN + n] * 256 / ONE;
			vel[0][n] = (int8_t)sample_vel(old, x, y);
			vel[1][n] = (int8_t)sample_vel(old + VN, x, y);
		}
}

/* ... and for the ink, cell by cell. */
static void advect_ink(void)
{
	uint8_t (*old)[GW] = SCRATCH;
	int leak = (++frame_no & 15) == 0;                     /* every cell leaks a little, every 16th
	                                                          step: slowly it all ends in black */
	memcpy(old, ink, sizeof(ink));
	for (int y = 0; y < GH; y++)
		for (int x = 0; x < GW; x++) {
			/* the flow here: the mix of the four velocity cells round it, with
			 * weights in quarters (an ink cell sits at .25 or .75 of one) */
			int ci = (x - 1) >> 1, cj = (y - 1) >> 1;
			int wx = (x & 1) ? 1 : 3, wy = (y & 1) ? 1 : 3;    /* share of the cell to the right / below */
			int w00 = (4 - wx) * (4 - wy), w10 = wx * (4 - wy), w01 = (4 - wx) * wy, w11 = wx * wy;
			int u = vat(vel[0], ci, cj) * w00 + vat(vel[0], ci + 1, cj) * w10
			      + vat(vel[0], ci, cj + 1) * w01 + vat(vel[0], ci + 1, cj + 1) * w11;
			int v2 = vat(vel[1], ci, cj) * w00 + vat(vel[1], ci + 1, cj) * w10
			       + vat(vel[1], ci, cj + 1) * w01 + vat(vel[1], ci + 1, cj + 1) * w11;
			int sx = (x << 8) - u;                             /* u / 16 / ONE velocity cells = u ink cells / 256 */
			int sy = (y << 8) - v2;
			sx = clampi(sx, 0, (GW - 1) << 8);
			sy = clampi(sy, 0, (GH - 1) << 8);
			int i = sx >> 8, j = sy >> 8, fx = sx & 255, fy = sy & 255;
			int i1 = i < GW - 1 ? i + 1 : i, j1 = j < GH - 1 ? j + 1 : j;
			int v = ((old[j][i] * (256 - fx) + old[j][i1] * fx) * (256 - fy)
			       + (old[j1][i] * (256 - fx) + old[j1][i1] * fx) * fy + 32768) >> 16;
			ink[y][x] = (uint8_t)(leak ? v * LEAK / 64 : v);
		}
}

/* Ink at a point of the sheet (cells, Q8; a cell's middle is at .5): the mix
 * of the four cells round it; nothing beyond the edges. */
static inline int ink_cell(int i, int j)
{
	return (i < 0 || i >= GW || j < 0 || j >= GH) ? 0 : ink[j][i];
}
static int ink_at(int x, int y)
{
	x -= 128;
	y -= 128;
	int i = x >> 8, j = y >> 8, fx = x & 255, fy = y & 255;
	if (i < -1 || i >= GW || j < -1 || j >= GH)
		return 0;
	return ((ink_cell(i, j) * (256 - fx) + ink_cell(i + 1, j) * fx) * (256 - fy)
	      + (ink_cell(i, j + 1) * (256 - fx) + ink_cell(i + 1, j + 1) * fx) * fy) >> 16;
}

/* How bright an amount of ink looks: its square root, so that thin ink
 * still shows (a quarter as much is half as bright). */
static const uint8_t ink_look[256] = {
	  0, 16, 23, 28, 32, 36, 39, 42, 45, 48, 50, 53, 55, 58, 60, 62,
	 64, 66, 68, 70, 71, 73, 75, 77, 78, 80, 81, 83, 84, 86, 87, 89,
	 90, 92, 93, 94, 96, 97, 98,100,101,102,103,105,106,107,108,109,
	111,112,113,114,115,116,117,118,119,121,122,123,124,125,126,127,
	128,129,130,131,132,133,134,135,135,136,137,138,139,140,141,142,
	143,144,145,145,146,147,148,149,150,151,151,152,153,154,155,156,
	156,157,158,159,160,160,161,162,163,164,164,165,166,167,167,168,
	169,170,170,171,172,173,173,174,175,176,176,177,178,179,179,180,
	181,181,182,183,183,184,185,186,186,187,188,188,189,190,190,191,
	192,192,193,194,194,195,196,196,197,198,198,199,199,200,201,201,
	202,203,203,204,204,205,206,206,207,208,208,209,209,210,211,211,
	212,212,213,214,214,215,215,216,217,217,218,218,219,220,220,221,
	221,222,222,223,224,224,225,225,226,226,227,228,228,229,229,230,
	230,231,231,232,233,233,234,234,235,235,236,236,237,237,238,238,
	239,240,240,241,241,242,242,243,243,244,244,245,245,246,246,247,
	247,248,248,249,249,250,250,251,251,252,252,253,253,254,254,255,
};

/* The camera floats above the sheet: it looks at a point that drifts round
 * the middle, from a height that comes and goes (0.5 to 0.9 cells an LED:
 * the letters are up to twice as big on the panel as they are on the sheet),
 * turned a little one way and then the other. */
static void show(void)
{
	uint32_t t = cam_clock * 41;                           /* turns of a second, Q16 */
	int cx = (GW << 7) + ((5 * isin16(t / 11)) >> 2);      /* looks at: cells, Q8 */
	int cy = (GH << 7) + ((3 * isin16(t / 7)) >> 2);
	int zoom = 180 + ((52 * isin16(16384 + t / 9)) >> 10); /* cells an LED, Q8: starts far away */
	uint32_t turn = (uint32_t)(isin16(t / 13) * 4);        /* up to 22 degrees */
	int ax = (zoom * isin16(turn + 16384)) >> 10;          /* one LED to the right, in cells Q8 */
	int ay = (zoom * isin16(turn)) >> 10;

	/* the LED the particle is seen on: the camera's turn and distance undone */
	int dx = part[0] - cx, dy = part[1] - cy, z2 = (zoom * zoom) >> 8;
	int px = ((dx * ax + dy * ay) / z2 + (LED_COLS << 7)) >> 8;
	int py = ((dy * ax - dx * ay) / z2 + (LED_ROWS << 7)) >> 8;

	memset(gray_back, 0, sizeof(gray_back));
	for (int y = 0; y < LED_ROWS; y++) {
		int ry = 2 * y - (LED_ROWS - 1);                   /* from the middle of the panel, in half LEDs */
		for (int x = 0; x < LED_COLS; x++) {
			int rx = 2 * x - (LED_COLS - 1);
			int gx = cx + (rx * ax - ry * ay) / 2;         /* where this LED looks */
			int gy = cy + (rx * ay + ry * ax) / 2;
			int v = ink_look[ink_at(gx, gy)];
			if (x == px && y == py)                        /* the particle: one LED, full on */
				v = 255;
			int level = (v * v + 127) / 255;               /* as seen -> light */
			for (int k = 0; k < 8; k++)
				if (level & (1 << k)) gray_back[k][x] |= (uint16_t)(1u << y);
		}
	}
	gray_publish();
}

static void fluid_frame(void)
{
	uint32_t now = TMOS_GetSystemClock(), dt = now - last_clock;
	last_clock = now;
	if (dt > 160)                                          /* after a pause: carry on from where it was */
		dt = 160;
	age += dt;
	cam_clock += dt;
	if (age >= STIR_TICKS + FADE_TICKS) {
		write_name();
		particle(0, part);
	}
	memcpy(part_was, part, sizeof(part));
	particle(age, part);
	if (age >= STIR_TICKS) {                               /* what is left goes dark */
		for (int y = 0; y < GH; y++)
			for (int x = 0; x < GW; x++)
				ink[y][x] = (uint8_t)(ink[y][x] * 7 / 8);
	}
	if (part[1] != part_was[1])                            /* (it is still when it is away) */
		push(part, part_was);
	keep_spinning();
	project();
	advect_velocity();
	advect_ink();
	show();
}

static void to_next(void) { fx_stop(); mandel_start(); }
static void fluid_exit(void)
{
	fx_stop();
	gray_off();
	return_to_menu();
}

void fluid_start(void)
{
	if (!written) {                                        /* the very first time */
		write_name();
		particle(0, part);
		written = 1;
	}
	last_clock = TMOS_GetSystemClock();
	gray_on();
	show();

	btn_onOnePress(KEY1, write_name);
	btn_onLongPress(KEY1, NULL);
	btn_onOnePress(KEY2, to_next);
	btn_onLongPress(KEY2, fluid_exit);

	fx_start(fluid_frame, FRAME_MS);
}
