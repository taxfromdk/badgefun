/* Fluid: a name written in ink on a sheet of water, one to three bright particles
 * that fly through it like fighter jets and stir it up where they pass,
 * and a camera that floats above.
 *
 * The water is Jos Stam's "Real-Time Fluid Dynamics for Games" (2003): a
 * velocity field that is pushed (by the particles), made free of sources and
 * sinks (the "project" step: a pressure is found by relaxation and its slope
 * taken off the velocity) and carried along by itself ("advect", by looking
 * back along the flow to where the water came from); the ink is carried along
 * by the same flow in the same way. Looking back and taking the mix of the
 * four cells there is what blurs the ink, as it does in Stam's solver.
 * It blurs the water's turning away too, so the turning is put back the way
 * Fedkiw, Stam and Jensen do it ("vorticity confinement", 2001), and the
 * motion as a whole is kept from dying faster than KEEP says.
 *
 * Cut down for a badge with very little RAM:
 *   - the sheet is 60 x 20 cells of ink, one byte each, with the name in
 *     the font of FOSSASIA's Badge Magic app in the middle (fluid_text.h,
 *     made by tools/badgefun/make_fluid_text.py). It is shown once, with
 *     nothing round it. The water has no edges, going out on one side is
 *     coming in on the other, but ink that goes out is gone;
 *   - the velocity is on a grid half as fine, 30 x 10, one byte per
 *     component (1/32 of a cell per step); what does not fit in a byte is
 *     rounded up or down by chance, so that slow water keeps moving;
 *   - the velocity and four tenths of the ink live in the memory of
 *     Life's board and of the snake of the Snake game, which is borrowed while Fluid runs (Life starts with a
 *     new colony afterwards);
 *   - everything else a step needs (pressure, the copies to look back into)
 *     lives in the display's back buffer, which is free between frames.
 *
 * The camera looks down on the sheet. While the name is read it is close and
 * still, the name filling the panel; the particles come flying in, and when
 * they have reached the name it moves out, turns a little and follows the
 * point half way between them. Each LED shows the mix of the four cells it looks at.
 *
 * The particles, the camera and the timing run on the clock; the water
 * takes a step per frame, as many as the badge manages. Every cell also
 * leaks a little of its ink, so it all ends in black; then the name is
 * written afresh.
 *
 *   KEY1 short : write the name afresh
 *   KEY2 short : the next effect (Rocket)
 *   KEY2 long  : the menu
 */
/* (the rest of the firmware is built for size; this needs speed) */
#pragma GCC optimize ("O2")
#include "life.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "CH58x_common.h"
#include "CH58xBLE_LIB.h"
#include "button.h"
#include "leddrv.h"
#ifdef FLUID_TIMING
#include "usb/usb.h"
#endif

#define GW          60                     /* the sheet of ink: as large as the frame rate allows */
#define GH          20
#include "fluid_text.h"                    /* fluid_text[GH][GW] */
/* The particles fly in a space three sheets wide and high, so that they are
 * not seen again and again as the water is. */
#define PW          (3 * GW)
#define PH          (3 * GH)
#define OWN_ROWS    13                     /* rows of ink in Fluid's own memory, */
                                           /* ... the rest in the memory of Life's board, after the velocity */

#define FRAME_MS    2
#define HOLD_TICKS  (3 * 1600)             /* 3 s for reading the name ... */
#define STIR_TICKS  (HOLD_TICKS + 5 * 1600)  /* ... 5 s of stirring ... */
#define FADE_TICKS  (1600 * 4)             /* ... and 4 s in which the name comes back and then the camera down */
#define LINGER      2400                   /* of those, the camera stays up for 1.5 s */
#define VW          (GW / 2)               /* velocity grid: cells of 2 x 2 ink cells */
#define VH          (GH / 2)
#define VN          (VW * VH)
#define ONE         32                     /* velocity 1.0: a velocity cell a step */
#ifndef SPIN
#define SPIN        10                     /* of 32: how much of a cell's spin is put back each step */
#endif
#ifndef KEEP
#define KEEP        234                    /* of 256: the motion that is left after a step */
#endif
#define WEAR        250                    /* of 256: the ink that is left after a step in moving water */
#define LEAK        63                     /* of 64: the ink that is left after a leak */
#ifndef SIDE
#define SIDE        7                      /* of 8: how much of its speed a particle gives the cells beside it */
#endif
#define RELAX       3                      /* turns of the pressure relaxation */
#ifndef CALM
#define CALM        32                     /* of 256 cells a step: slower water does not move ink */
#endif
#define REACH       3                      /* how many cells back the ink looks at most */

void return_to_menu(void);

static uint8_t  ink_own[OWN_ROWS][GW];     /* how much ink, 0..255: the first rows ... */
static uint8_t *ink_lent;                  /* ... and the rest, in Life's memory */
static uint32_t hit_at;                    /* when the first particle reached the letters (0: not yet) */
static int8_t  *vel;                       /* x then y, VN each, in 1/ONE velocity cell a step */
static uint32_t age, last_clock;           /* ticks of 1/1600 s since the name was written */
static uint32_t cam_clock;                 /* the camera's own time: it never starts afresh */
static uint8_t  written, frame_no;
#define NPART       3                      /* at most */
static int      nparts = 2;                /* how many there are this time: 1 to 3 */
static int      part[NPART][2], part_was[NPART][2];    /* the particles: ink cells, Q8 */
static uint16_t heading[NPART];            /* where each is flying: turns, Q16 */
/* How heavy each is: a heavy one drags more water along and is harder to
 * turn; the camera follows the heaviest. */
static const uint8_t weight[NPART] = { 4, 3, 1 };
static uint16_t swing[NPART][2];           /* where in its two rhythms each one's swinging starts */
/* The middle of the sheet that is shown, the middle one of the particles'
 * space (Q8): where the letters are and where the camera looks at first.
 * Later it follows the particles. */
#define CAM_X       ((GW << 8) + (GW << 7))
#define CAM_Y       ((GH << 8) + (GH << 7))
static int      cam[2];

/* The display's back buffer, borrowed between frames. The steps use its
 * first 2 * VN bytes; after that comes a map with a bit per velocity cell:
 * where the water moves or a neighbour's does. Most of
 * the sheet is still most of the time, and still water costs nothing. */
#define SCRATCH ((void *)gray_back)
#define ACTIVE  ((uint8_t *)gray_back + 2 * VN)
#define BIT(map, n)  ((map)[(n) >> 3] >> ((n) & 7) & 1)
static int any_active;

static int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }
static inline int wrap(int v, int n) { return v < 0 ? v + n : v >= n ? v - n : v; }   /* one step out at most */
static inline int wrap_any(int v, int n) { v %= n; return v < 0 ? v + n : v; }
static inline uint8_t *ink_row(int y)
{
	return y < OWN_ROWS ? ink_own[y] : ink_lent + (y - OWN_ROWS) * GW;
}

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

/* Velocity at cell (i, j), which may be one step outside the grid. */
static inline int vat(const int8_t *f, int i, int j)
{
	return f[wrap(j, VH) * VW + wrap(i, VW)];
}

/* Velocity at a point given in velocity cells (Q8), mixed from the four round it. */
static int sample_vel(const int8_t *f, int x, int y)
{
	x = wrap_any(x - 128, VW << 8);        /* cell centres are at .5 */
	y = wrap_any(y - 128, VH << 8);
	int i = x >> 8, j = y >> 8, fx = x & 255, fy = y & 255;
	int a = vat(f, i, j), b = vat(f, i + 1, j), c = vat(f, i, j + 1), d = vat(f, i + 1, j + 1);
	return ((a * (256 - fx) + b * fx) * (256 - fy) + (c * (256 - fx) + d * fx) * fy + (dither() << 8)) >> 16;
}

static void birds_start(void);

/* v - w the short way round a sheet n wide (all Q8). */
static inline int short_way(int d, int n)
{
	d = wrap_any(d + n / 2, n) - n / 2;
	return d;
}


/* The name, once, filling the sheet, at twice the font's size; the camera
 * starts close, so the letters are larger than the panel is high. Dimmer
 * than the particles. */
static void write_name(void)
{
	for (int y = 0; y < GH; y++)                           /* the name, once, in the middle */
		for (int x = 0; x < GW; x++)
			ink_row(y)[x] = (uint8_t)(fluid_text[y][x] * 5 / 8);
	memset(vel, 0, 2 * VN);
	age = 0;
	hit_at = 0;
	cam[0] = CAM_X;
	cam[1] = CAM_Y - 128;                  /* (so that an LED looks at exactly one cell) */
	birds_start();
}

/* The particles fly like fighter jets: fast and straight for long
 * stretches, then a hard banked turn, then straight again; each with a
 * rhythm of its own, and each drawn towards the other and towards the
 * letters, so that they keep chasing and crossing there. They come flying
 * in when the name has been read, from another side and distance every
 * time. Their space has no edges either. */
static void birds_start(void)
{
	static uint32_t turn;
	/* Another way in every time: the whole formation is turned by a random
	 * angle, and each one's swinging starts at a random point of its
	 * rhythm, so that no two rounds go the same way. */
	turn = (turn + TMOS_GetSystemClock()) * 2654435761u + (uint32_t)rand() * 40503u + RTC_GetCycle32k();
	for (int i = 0; i < NPART; i++) {
		swing[i][0] = (uint16_t)(rand() * 7 + (turn >> (3 + i)));
		swing[i][1] = (uint16_t)(rand() * 13 + (turn >> (7 + i)));
	}
	/* But the very first round after switching on is always the same one,
	 * a particularly good one: what the earlier way of choosing gave at
	 * that moment (the clock then stands at 16). */
	static uint8_t begun;
	if (!begun) {
		begun = 1;
		turn = 16u * 2654435761u;
		for (int i = 0; i < NPART; i++) {
			swing[i][0] = (uint16_t)(i * 20000);
			swing[i][1] = (uint16_t)(i * 9000);
		}
	}
	nparts = 1 + (int)((turn >> 9) % 3);               /* one, two or three of them */
	for (int i = 0; i < nparts; i++) {
		/* out of sight, a third of the way round from the last, give or take;
		 * 34 to 46 cells out; flying at the letters, give or take 20 degrees */
		uint32_t from = (turn >> 16) + (uint32_t)i * (65536u / (unsigned)nparts) + (uint32_t)dither() * 40;
		int far = 34 + dither() * 12 / 256;
		part[i][0] = CAM_X + isin16(from + 16384u) * far / 4;
		part[i][1] = CAM_Y + isin16(from) * far / 4;
		heading[i] = (uint16_t)(from + 32768u + (uint32_t)(dither() - 128) * 28);
	}
}

static void birds_fly(uint32_t ticks, uint32_t dt)
{
	static const uint8_t pace[NPART][2] = { { 37, 23 }, { 53, 29 }, { 43, 19 } };  /* periods, tenths of a second */
	if (ticks < HOLD_TICKS)                        /* the name is left alone at first */
		return;
	/* the first one to reach the letters lets the camera go */
	for (int i = 0; i < nparts && !hit_at; i++)
		if (abs(short_way(part[i][0] - CAM_X, PW << 8)) < 16 << 8 && abs(short_way(part[i][1] - CAM_Y, PH << 8)) < 6 << 8)
			hit_at = ticks;
	uint32_t t = ticks * 41;                       /* turns of a second, Q16 (65536 / 1600) */
	for (int i = 0; i < nparts; i++) {
		/* how hard it banks, in turns a second Q10: nothing most of the
		 * time, hard for a moment (the fifth power of a slow swing, and
		 * the cube of another) */
		int a = isin16(t * 10 / pace[i][0] + swing[i][0]);
		int b = isin16(t * 10 / pace[i][1] + swing[i][1]);
		int a5 = ((((a * a) >> 10) * ((a * a) >> 10)) >> 10) * a >> 10;
		int b3 = ((b * b) >> 10) * b >> 10;
		int bank = a5 + (b3 >> 1);                 /* up to 1.5 turns a second */
		int fx = isin16(heading[i] + 16384u), fy = isin16(heading[i]);      /* forward, Q10 */
		/* drawn to the other one: banks towards it, harder the more it is off to the side */
		int o = (i + 1) % nparts;
		int ox = short_way(part[o][0] - part[i][0], PW << 8), oy = short_way(part[o][1] - part[i][1], PH << 8);
		int side = (fx * (oy >> 4) - fy * (ox >> 4)) >> 10;                 /* cells to the left / right, Q4 */
		int pull = 0;                              /* what draws it aside */
		pull += clampi(side * 3, -400, 400);
		/* and to where the letters are (were): the same, and hard when it is far off */
		int hx = short_way(CAM_X - part[i][0], PW << 8), hy = short_way(CAM_Y - part[i][1], PH << 8);
		int off = (fx * (hy >> 4) - fy * (hx >> 4)) >> 10;
		pull += clampi(off * 4, -450, 450);
		bank = (bank * (7 - weight[i]) + pull * (6 - weight[i])) / 4;      /* a light one turns more easily */
		if (abs(hx) > 26 << 8 || abs(hy) > 12 << 8)
			bank = off > 0 ? 800 : -800;
		heading[i] = (uint16_t)(heading[i] + bank * (int)dt / 25);          /* Q10 turns/s * ticks / 1600 * 64 */
		fx = isin16(heading[i] + 16384u); fy = isin16(heading[i]);
		int speed = 34 - (abs(bank) >> 7);             /* cells a second: 34 flat out, 22 in the hardest turn */
		part[i][0] = wrap_any(part[i][0] + fx * speed * (int)dt / 6400, PW << 8);   /* Q10 * cells/s * ticks / 1600 -> Q8 */
		part[i][1] = wrap_any(part[i][1] + fy * speed * (int)dt / 6400, PH << 8);
	}
}

/* A particle drags the water it flies through along: the cell it is in
 * takes up its speed, the cells round it most of it. The water it pushes
 * ahead has to come back round its sides: a pair of whirls. */
static void push(const int p[2], const int was[2], int heavy)
{
	int vx = clampi(short_way(p[0] - was[0], PW << 8) * ONE / 512, -100, 100);    /* velocity cells a step */
	int vy = clampi(short_way(p[1] - was[1], PH << 8) * ONE / 512, -100, 100);
	if (p[0] < GW << 8 || p[0] >= 2 * GW << 8 || p[1] < GH << 8 || p[1] >= 2 * GH << 8)
		return;                                            /* not over the sheet */
	int ci = (p[0] >> 9) - VW, cj = (p[1] >> 9) - VH;
	for (int j = cj - 1; j <= cj + 1; j++)
		for (int i = ci - 1; i <= ci + 1; i++) {
			int w = ((i == ci && j == cj) ? 8 : (i == ci || j == cj) ? SIDE : SIDE / 2) * heavy / 4;   /* of 8 */
			int n = wrap(j, VH) * VW + wrap(i, VW);
			int8_t *u = &vel[n], *v = &vel[VN + n];
			*u = (int8_t)clampi(*u + (vx - *u) * w / 8, -127, 127);
			*v = (int8_t)clampi(*v + (vy - *v) * w / 8, -127, 127);
		}
}

static void find_active(void)
{
	memset(ACTIVE, 0, (VN + 7) / 8);
	any_active = 0;
	for (int j = 0, n = 0; j < VH; j++)
		for (int i = 0; i < VW; i++, n++) {
			if (abs(vel[n]) < 3 && abs(vel[VN + n]) < 3)
				continue;
			any_active = 1;
			for (int dj = -1; dj <= 1; dj++)               /* it and the eight round it */
				for (int di = -1; di <= 1; di++) {
					int m = wrap(j + dj, VH) * VW + wrap(i + di, VW);
					ACTIVE[m >> 3] |= (uint8_t)(1 << (m & 7));
				}
		}
	for (int n = 0; n < VN; n++)
		if (!BIT(ACTIVE, n))
			vel[n] = vel[VN + n] = 0;                      /* nothing near: quite still */
}

/* Stam's project(): find the pressure whose slope, taken off the velocity,
 * leaves no cell gaining or losing water. */
static void project(void)
{
	int16_t *p = SCRATCH;
	memset(p, 0, VN * sizeof(int16_t));
	for (int turn = 0; turn < RELAX; turn++) {
		int n = 0;
		for (int j = 0; j < VH; j++) {
			int ju = wrap(j - 1, VH) * VW, jd = wrap(j + 1, VH) * VW, jj = j * VW;
			for (int i = 0; i < VW; i++, n++) {
				int il = wrap(i - 1, VW), ir = wrap(i + 1, VW);
				/* what flows out of the cell (x4 for precision) */
				int div = (vel[jj + ir] - vel[jj + il] + vel[VN + jd + i] - vel[VN + ju + i]) * 4;
				p[n] = (int16_t)((p[jj + il] + p[jj + ir] + p[ju + i] + p[jd + i] - div) >> 2);
			}
		}
	}
	/* the slope is taken from p while the velocity is rewritten: that is
	 * all right, p is not touched here */
	for (int j = 0; j < VH; j++) {
		int ju = wrap(j - 1, VH) * VW, jd = wrap(j + 1, VH) * VW, jj = j * VW;
		for (int i = 0; i < VW; i++) {
			int n = jj + i;
			int gx = p[jj + wrap(i + 1, VW)] - p[jj + wrap(i - 1, VW)];
			int gy = p[jd + i] - p[ju + i];
			vel[n] = (int8_t)clampi((vel[n] * 16 - gx + (dither() >> 4)) >> 4, -127, 127);
			vel[VN + n] = (int8_t)clampi((vel[VN + n] * 16 - gy + (dither() >> 4)) >> 4, -127, 127);
		}
	}
}

/* Vorticity confinement: find how much the water spins in each cell, and
 * push it round the places where it spins most. */
static void keep_spinning(void)
{
	int16_t *w = SCRATCH;
	for (int j = 0; j < VH; j++)
		for (int i = 0; i < VW; i++)
			w[j * VW + i] = (int16_t)(vat(vel + VN, i + 1, j) - vat(vel + VN, i - 1, j)
			                        - vat(vel, i, j + 1) + vat(vel, i, j - 1));
	for (int j = 0; j < VH; j++) {
		int ju = wrap(j - 1, VH) * VW, jd = wrap(j + 1, VH) * VW, jj = j * VW;
		for (int i = 0; i < VW; i++) {
			int n = jj + i;
			if (!w[n] || !BIT(ACTIVE, n))
				continue;
			int gx = abs(w[jj + wrap(i + 1, VW)]) - abs(w[jj + wrap(i - 1, VW)]);
			int gy = abs(w[jd + i]) - abs(w[ju + i]);
			int lx = abs(gx), ly = abs(gy);
			int len = lx > ly ? lx + ly / 2 : ly + lx / 2;     /* near enough, and no square root */
			if (!len)
				continue;
			/* towards the middle of the spin is (gx, gy) / len; the push is across that */
			int fx = gy * w[n] * (2 * SPIN) / len, fy = -gx * w[n] * (2 * SPIN) / len;        /* x 64 */
			vel[n] = (int8_t)clampi(vel[n] + ((fx + (dither() >> 2)) >> 6), -127, 127);
			vel[VN + n] = (int8_t)clampi(vel[VN + n] + ((fy + (dither() >> 2)) >> 6), -127, 127);
		}
	}
}

static uint32_t motion(void)
{
	uint32_t e = 0;
	for (int n = 0; n < 2 * VN; n++)
		e += (uint32_t)(vel[n] * vel[n]);
	return e;
}

/* Stam's advect() for the velocity itself. Looking back and mixing four
 * cells wears the motion down far faster than water would lose it (a whirl
 * here is only a few cells wide), so afterwards all of it is made stronger
 * by the same factor, until what is lost in a step is what KEEP says. */
static void advect_velocity(void)
{
	int8_t *old = SCRATCH;
	uint32_t before = motion();
	if (!before)
		return;
	memcpy(old, vel, 2 * VN);
	for (int j = 0; j < VH; j++)
		for (int i = 0; i < VW; i++) {
			int n = j * VW + i;
			if (!BIT(ACTIVE, n))
				continue;                                  /* still water stays as it is */
			int x = (i << 8) + 128 - old[n] * 256 / ONE;       /* where this water was */
			int y = (j << 8) + 128 - old[VN + n] * 256 / ONE;
			vel[n] = (int8_t)sample_vel(old, x, y);
			vel[VN + n] = (int8_t)sample_vel(old + VN, x, y);
		}
	/* On a sheet without edges every push leaves the whole of the water
	 * drifting a little, and nothing ever stops that: take the drift out. */
	for (int k = 0; k < 2; k++) {
		int8_t *f = vel + k * VN;
		int sum = 0;
		for (int n = 0; n < VN; n++)
			sum += f[n];
		int mean = (sum * 256) / VN;                       /* Q8 */
		if (mean)
			for (int n = 0; n < VN; n++)
				if (f[n])
					f[n] = (int8_t)clampi((f[n] * 256 - mean + dither()) >> 8, -127, 127);
	}
	uint32_t after = motion();
	if (after > 16 && after < before) {
		uint32_t r = (uint32_t)(((uint64_t)before << 8) / after);      /* Q8; the factor is its root */
		if (r > 640) r = 640;
		int f = isqrt((int)(r << 8)) * KEEP >> 8;          /* Q8 */
		for (int n = 0; n < 2 * VN; n++)
			vel[n] = (int8_t)clampi((vel[n] * f + dither()) >> 8, -127, 127);
	}
}

/* ... and for the ink, cell by cell and in place, to save memory: a row is
 * worked out into a spare one and only then written, and the REACH rows
 * above, already rewritten but still looked back into, are kept in copies.
 * So the ink never looks back more than REACH cells up or down.
 *
 * The water goes round, but the ink does not: what is carried out over an
 * edge of the sheet is gone, and what comes in over one is clear water.
 * Otherwise the sheet would fill up with ink from its own other side. */
static void advect_ink(void)
{
	uint8_t (*ring)[GW] = SCRATCH, *spare = (uint8_t *)(ring + REACH), *clear = spare + GW;
	int leak = (++frame_no & 15) == 0 && age >= HOLD_TICKS;   /* every cell leaks a little, every 16th
	                                                             step: slowly it all ends in black */
	memset(clear, 0, GW);
	for (int y = 0; y < GH; y++) {
		const uint8_t *here = ink_row(y);
		int moved = 0;
		for (int x = 0; x < GW; x++) {
			if (!BIT(ACTIVE, (y >> 1) * VW + (x >> 1))) {      /* still water: the ink stays */
				spare[x] = (uint8_t)(leak ? here[x] * LEAK / 64 : here[x]);
				continue;
			}
			/* the flow here: the mix of the four velocity cells round it, with
			 * weights in quarters (an ink cell sits at .25 or .75 of one) */
			int ci = (x - 1) >> 1, cj = (y - 1) >> 1;
			int wx = (x & 1) ? 1 : 3, wy = (y & 1) ? 1 : 3;    /* share of the cell to the right / below */
			int w00 = (4 - wx) * (4 - wy), w10 = wx * (4 - wy), w01 = (4 - wx) * wy, w11 = wx * wy;
			int u = vat(vel, ci, cj) * w00 + vat(vel, ci + 1, cj) * w10
			      + vat(vel, ci, cj + 1) * w01 + vat(vel, ci + 1, cj + 1) * w11;
			int v2 = vat(vel + VN, ci, cj) * w00 + vat(vel + VN, ci + 1, cj) * w10
			       + vat(vel + VN, ci, cj + 1) * w01 + vat(vel + VN, ci + 1, cj + 1) * w11;
			/* Water that hardly moves leaves the ink where it is: looking back
			 * a fraction of a cell and mixing would blur the names away in a
			 * few seconds, all over the sheet. */
			if (abs(u) < CALM && abs(v2) < CALM) {
				spare[x] = (uint8_t)(leak ? here[x] * LEAK / 64 : here[x]);
				continue;
			}
			moved = 1;
			int sx = x * 256 - u;                              /* u / 16 / ONE velocity cells = u ink cells / 256 */
			int sy = y * 256 - clampi(v2, -(REACH << 8) + 1, (REACH << 8) - 256);
			int i = sx >> 8, fx = sx & 255, fy = sy & 255;     /* (>> rounds down, also below zero) */
			int j = sy >> 8;                                   /* y - REACH .. y + REACH - 1 */
			const uint8_t *r0 = clear, *r1 = clear;
			for (int k = 0; k < 2; k++) {
				int r = j + k;
				const uint8_t *row = (r < 0 || r >= GH) ? clear        /* beyond the edge */
				                   : r >= y ? ink_row(r)               /* not rewritten yet */
				                   : ring[r % REACH];                  /* a row just above */
				if (k) r1 = row; else r0 = row;
			}
			int a0 = (i >= 0 && i < GW), a1 = (i + 1 >= 0 && i + 1 < GW);
			int v = (((a0 ? r0[i] : 0) * (256 - fx) + (a1 ? r0[i + 1] : 0) * fx) * (256 - fy)
			       + ((a0 ? r1[i] : 0) * (256 - fx) + (a1 ? r1[i + 1] : 0) * fx) * fy + 32768) >> 16;
			spare[x] = (uint8_t)((v * WEAR + dither()) >> 8);  /* ink that is stirred thins out */
		}
		memcpy(ring[y % REACH], here, GW);                     /* the row as it was */
		if (moved || leak)
			memcpy(ink_row(y), spare, GW);
	}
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

/* The camera floats above the sheet. While the name is read it is still and
 * close, one name filling the panel; then it moves out, turned a little one
 * way and then the other, and follows the particles. */
static void show(void)
{
	uint32_t t = cam_clock * 41;                           /* turns of a second, Q16 */
	/* how far out the camera is, 0..1024: close and still while the name is
	 * read and until the particles have reached it (1.2 s after they set
	 * off), then moving out a little over two seconds */
	int since = hit_at ? (int)(age - hit_at) : 0;
	int out = since >= 8000 ? 1024 : since * 1024 / 8000;
	out = out * out / 1024 * (3 * 1024 - 2 * out) / 1024;  /* setting off gently, and slowing at the end */
	int fade = age >= 1600 || written == 2 ? 256 : (int)age * 256 / 1600;  /* the first time the name comes
	                                                                          up out of the dark in a second */
	if (age >= STIR_TICKS + LINGER) {                      /* at the end the camera comes back down */
		int back = age >= STIR_TICKS + FADE_TICKS - 400 ? 1024
		         : (int)(age - STIR_TICKS - LINGER) * 1024 / (FADE_TICKS - LINGER - 400);
		back = back * back / 1024 * (3 * 1024 - 2 * back) / 1024;
		out = out * (1024 - back) / 1024;
	}
	int cx = cam[0], cy = cam[1];                          /* looks at: cells, Q8 */
	/* An LED a cell at first, so that the name is shown as the font has it.
	 * Then up and a little round its own axis: to 1.5 cells an LED and 12
	 * degrees. From there the LEDs at the ends look past the sheet. */
	int zoom = 256 + (128 * out >> 10);                    /* cells an LED, Q8 */
	uint32_t turn = (uint32_t)(2185 * out >> 10);
	(void)t;
	int ax = (zoom * isin16(turn + 16384)) >> 10;          /* one LED to the right, in cells Q8 */
	int ay = (zoom * isin16(turn)) >> 10;

	memset(gray_back, 0, sizeof(gray_back));
	for (int y = 0; y < LED_ROWS; y++) {
		int ry = 2 * y - (LED_ROWS - 1);                   /* from the middle of the panel, in half LEDs */
		int rx = -(LED_COLS - 1);
		/* where the first LED of the row looks (a cell's middle is at .5);
		 * each next one looks a step (ax, ay) further */
		int px = wrap_any(cx + (rx * ax - ry * ay) / 2 - 128, PW << 8);     /* in the particles' space */
		int py = wrap_any(cy + (rx * ay + ry * ax) / 2 - 128, PH << 8);
		int gx = px % (GW << 8), gy = py % (GH << 8);                       /* on the sheet */
		for (int x = 0; x < LED_COLS; x++) {
			int i = gx >> 8, j = gy >> 8, fx = gx & 255, fy = gy & 255;
			const uint8_t *r0 = ink_row(j), *r1 = ink_row(j + 1 < GH ? j + 1 : 0);
			int i1 = i + 1 < GW ? i + 1 : 0;
			int v = 0;                                     /* the sheet is shown once: round it is nothing */
			if (px >= (GW << 8) - 128 && px < (2 * GW << 8) - 128 && py >= (GH << 8) - 128 && py < (2 * GH << 8) - 128)
			{
				if (r0[i] | r0[i1] | r1[i] | r1[i1])
					v = ink_look[((r0[i] * (256 - fx) + r0[i1] * fx) * (256 - fy)
					            + (r1[i] * (256 - fx) + r1[i1] * fx) * fy) >> 16] * fade >> 8;
			}
			int level = (v * v + 127) / 255;               /* as seen -> light */
			for (int k = 0; level; k++, level >>= 1)
				if (level & 1) gray_back[k][x] |= (uint16_t)(1u << y);
			gx += ax; if (gx >= GW << 8) gx -= GW << 8; else if (gx < 0) gx += GW << 8;
			gy += ay; if (gy >= GH << 8) gy -= GH << 8; else if (gy < 0) gy += GH << 8;
			px += ax; if (px >= PW << 8) px -= PW << 8; else if (px < 0) px += PW << 8;
			py += ay; if (py >= PH << 8) py -= PH << 8; else if (py < 0) py += PH << 8;
		}
	}
	/* the particles: each on the one LED that looks at it */
	int z2 = ax * ax + ay * ay;
	for (int k = 0; k < nparts && age >= HOLD_TICKS && age < STIR_TICKS && z2; k++) {
		int dx = short_way(part[k][0] - cx, PW << 8), dy = short_way(part[k][1] - cy, PH << 8);
		int x2 = (dx * ax + dy * ay) * 2 + LED_COLS * z2, y2 = (dy * ax - dx * ay) * 2 + LED_ROWS * z2;
		if (x2 < 0 || y2 < 0)
			continue;
		int x = x2 / (2 * z2), y = y2 / (2 * z2);
		if (x >= LED_COLS || y >= LED_ROWS)
			continue;
		int v = 195 + 15 * weight[k];                      /* the heavier, the brighter */
		int level = (v * v + 127) / 255;
		for (int b = 0; b < 8; b++)
			gray_back[b][x] = (uint16_t)((gray_back[b][x] & ~(1u << y)) | ((level >> b & 1u) << y));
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
		written = 2;                                       /* (it is there already: no coming up out of the dark) */
	}
	memcpy(part_was, part, sizeof(part));
	birds_fly(age, dt);
	if (age >= STIR_TICKS) {
		/* the water comes to rest, and the ink goes back to where it was:
		 * the name grows out of what is left of it */
		memset(vel, 0, 2 * VN);
		for (int y = 0; y < GH; y++) {
			uint8_t *row = ink_row(y);
			for (int x = 0; x < GW; x++) {
				int want = fluid_text[y][x] * 5 / 8, d = want - row[x];
				row[x] = (uint8_t)(row[x] + (d > 0 ? (d + 15) / 16 : d < 0 ? -((-d + 15) / 16) : 0));
			}
		}
	}
	if (age >= HOLD_TICKS && age < STIR_TICKS)
		for (int i = 0; i < nparts; i++)
			push(part[i], part_was[i], weight[i]);
#ifdef FLUID_TIMING
	{
		static uint32_t acc[5], n;
		uint32_t t0 = RTC_GetCycle32k(), t1;
		find_active();
		if (any_active) { keep_spinning();   t1 = RTC_GetCycle32k(); acc[0] += t1 - t0; t0 = t1;
		project();         t1 = RTC_GetCycle32k(); acc[1] += t1 - t0; t0 = t1;
		advect_velocity(); t1 = RTC_GetCycle32k(); acc[2] += t1 - t0; t0 = t1; }
		advect_ink();      t1 = RTC_GetCycle32k(); acc[3] += t1 - t0; t0 = t1;
		show();            t1 = RTC_GetCycle32k(); acc[4] += t1 - t0;
		if (++n == 8) {
			char msg[64];
			int len = snprintf(msg, sizeof(msg), "T spin=%lu proj=%lu adv=%lu ink=%lu show=%lu\r\n",
					(unsigned long)(acc[0] * 30 / 8), (unsigned long)(acc[1] * 30 / 8), (unsigned long)(acc[2] * 30 / 8),
					(unsigned long)(acc[3] * 30 / 8), (unsigned long)(acc[4] * 30 / 8));
			cdc_tx_poll((uint8_t *)msg, len, 2);
			memset(acc, 0, sizeof(acc)); n = 0;
		}
		return;
	}
#endif
	find_active();
	if (any_active) {
		if (frame_no & 1)                                  /* every other step, twice as hard */
			keep_spinning();
		project();
		advect_velocity();
	}
	advect_ink();
	show();
}

static void to_next(void) { fx_stop(); rocket_start(); }
static void fluid_exit(void)
{
	fx_stop();
	gray_off();
	return_to_menu();
}

void fluid_start(void)
{
	/* Life's board is borrowed (and so is no longer Life's when Fluid
	 * comes back to it: the name is written afresh every time). */
	uint8_t *lent = life_lend_grid();
	vel = (int8_t *)lent;
	ink_lent = lent + 2 * VN;
	written = 1;
	write_name();
	last_clock = TMOS_GetSystemClock();
	gray_on();
	show();

	btn_onOnePress(KEY1, write_name);
	btn_onLongPress(KEY1, NULL);
	btn_onOnePress(KEY2, to_next);
	btn_onLongPress(KEY2, fluid_exit);

	fx_start(fluid_frame, FRAME_MS);
}
