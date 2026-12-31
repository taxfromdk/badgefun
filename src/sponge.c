/* Sponge: a flight through an endless Menger sponge.
 *
 * Space is filled with unit cubes, each with the square tunnels of a Menger
 * sponge cut through it at three sizes (1/3, 1/9 and 1/27 of the cube). The
 * camera flies down one of the large tunnels, swaying from side to side,
 * looking around and rolling on slow waves of different lengths. At every
 * cube it crosses the side tunnels.
 *
 * Each LED casts a ray that is marched through the sponge using a distance
 * bound: at each of the three sizes, a point is in a tunnel when at least two
 * of its coordinates are within the middle third of the cell, and the middle
 * one of the three margins says how far it is to that tunnel's wall. There
 * is one light, flying ahead of the camera down the tunnel: a wall is lit by
 * how squarely the light falls on it and dims with its distance from the
 * light.
 *
 *   KEY1 short : stop / continue
 *   KEY2 short : switch to Gasket
 *   KEY2 long  : back to the menu
 */

#include "life.h"

#include <stdlib.h>
#include <string.h>

#include "CH58x_common.h"
#include "CH58xBLE_LIB.h"
#include "button.h"
#include "leddrv.h"


#ifndef __HIGH_CODE
#define __HIGH_CODE
#endif

#define BULB_R        47186                /* the ball of bulb.c: radius 0.72 cube */
#define FRAME_MS      2
#define FOCAL2        44                   /* 2 * focal length in LEDs: 90 deg wide */
#define MAX_STEPS     26
#define MAX_DIST      (5 * 65536 / 2)      /* see 2.5 cubes far              */
#define SPEED         20                   /* 1/65536 cube per tick: 0.5 cubes/s */

void return_to_menu(void);

static uint32_t last_clock;
static uint32_t travel;                    /* along the tunnel, 65536 = one cube */
static uint32_t ph[4];
static int      paused;

/* Distance to the nearest wall (a lower bound), 65536 = one cube. Positive in
 * the open, negative inside the material. */
/* 0: the sponge fills all of space. 1: it is a single cube (see skim.c).
 * 2: it is a ball cut out of the sponge, twisted about its axis and with the
 * pattern of holes growing and shrinking (see bulb.c). */
int sponge_finite;
int bulb_twist;                            /* turn per height, 16-bit angle per 256 units */
int bulb_scale = 1024;                     /* size of the pattern of holes, Q10 */
int bulb_inv = 1024;                       /* 2^20 / bulb_scale              */

static int sponge_cells(uint32_t x, uint32_t y, uint32_t z);

/* The ball: radius 0.72 cube round the middle of a cube, where the three
 * large tunnels cross. A lower bound on the distance, like sponge_dist(). */
/* A quick sine for the twist: a parabola per half turn, within 6%. Q10. */
static inline int quick_sin(uint32_t a)
{
	int x = (int16_t)a;                                /* -32768..32767 = one turn */
	return (x * (32768 - abs(x))) >> 18;
}

/* (from flash: Bulb is not in the reel, and the RAM is needed elsewhere) */
static int bulb_dist(uint32_t x, uint32_t y, uint32_t z)
{
	int qx = (int)x - 32768, qy = (int)y - 32768, qz = (int)z - 32768;
	int ax = qx >> 7, ay = qy >> 7, az = qz >> 7;      /* 512 = one cube */
	int r2 = ax * ax + ay * ay + az * az;
	if (r2 > 431 * 431) {
		/* More than 1/8 cube above the ball: the ball is all that
		 * matters, and its distance is worth a square root. */
		uint32_t v = (uint32_t)r2, r = 0, b = 1u << 22;
		while (b) {
			if (v >= r + b) { v -= r + b; r = (r >> 1) + b; }
			else r >>= 1;
			b >>= 2;
		}
		return (((int)(r << 7) - BULB_R) * 3) >> 2;
	}
	/* Near or inside the ball: (r^2 - R^2) / (2R + 1/8) is a lower bound on
	 * r - R here, without the square root. */
	int ball = ((r2 - 135895) * 41) >> 8;

	/* twist about the z axis, more the higher up */
	uint32_t a = (uint32_t)((qz * bulb_twist) >> 8);
	int sn = quick_sin(a), cs = quick_sin(a + 16384);
	int tx = (cs * qx - sn * qy) >> 10, ty = (sn * qx + cs * qy) >> 10;
	/* the pattern of holes, larger or smaller */
	tx = (tx * bulb_scale) >> 10; ty = (ty * bulb_scale) >> 10;
	int tz = (qz * bulb_scale) >> 10;
	int holes = (sponge_cells((uint32_t)(tx + 32768), (uint32_t)(ty + 32768), (uint32_t)(tz + 32768))
	             * bulb_inv) >> 10;
	if (ball > holes) holes = ball;
	return (holes * 3) >> 2;                           /* the twist stretches distances */
}

__HIGH_CODE
int sponge_dist(uint32_t x, uint32_t y, uint32_t z)
{
	if (sponge_finite == 2) return bulb_dist(x, y, z);
	int best = sponge_cells(x, y, z);
	if (sponge_finite == 1) {
		/* only the cube from 0 to 1 is there: outside it all is open */
		int bx = abs((int)x - 32768), by = abs((int)y - 32768), bz = abs((int)z - 32768);
		int box = (bx > by ? (bx > bz ? bx : bz) : (by > bz ? by : bz)) - 32768;
		if (box > best) best = box;
	}
	return best;
}

/* The endless sponge alone. */
__HIGH_CODE
static int sponge_cells(uint32_t x, uint32_t y, uint32_t z)
{
	int best = -1000000;
	for (int w = 9; w; w /= 3) {
		int a = 10923 - abs((int)(x & 0xffff) - 32768);
		int b = 10923 - abs((int)(y & 0xffff) - 32768);
		int c = 10923 - abs((int)(z & 0xffff) - 32768);
		int lo = a < b ? a : b, hi = a < b ? b : a;
		int m = c < hi ? c : hi;                       /* the middle of the three */
		if (m < lo) m = lo;
		m *= w;
		if (m > best) best = m;
		x *= 3; y *= 3; z *= 3;
	}
	return (best * 7282) >> 16;                        /* / 9 */
}

__HIGH_CODE
static int isqrt32(uint32_t v)
{
	uint32_t r = 0, b = 1u << 20;
	while (b) {
		if (v >= r + b) { v -= r + b; r = (r >> 1) + b; }
		else r >>= 1;
		b >>= 2;
	}
	return (int)r;
}

/* How brightly (0..255, as seen) a light shows a wall. l: from the wall to the
 * light (512 = one cube); the wall faces along the axis `face`, towards
 * `sign`. */
__HIGH_CODE
static int lit(const int l[3], const int nrm[3], const struct sponge_light *lt)
{
	int r2 = l[0] * l[0] + l[1] * l[1] + l[2] * l[2];
	int r = isqrt32((uint32_t)r2) + 1;
	int facing = (l[0] * nrm[0] + l[1] * nrm[1] + l[2] * nrm[2]) / r;      /* Q10 */
	if (facing < 0) facing = 0;
	int reach = (lt->power * lt->reach2) / (lt->reach2 + r2);
	return ((lt->ambient + (((255 - lt->ambient) * facing) >> 10)) * reach) >> 8;
}

/* Draw the sponge as seen from vw into gray_back, lit by up to five lights. */
__HIGH_CODE
void sponge_render(const struct sponge_view *vw)
{
	sponge_finite = vw->finite;
	for (int py = 0; py < LED_ROWS; py++) {
		int sy = 2 * py - (LED_ROWS - 1);
		uint16_t bit = 1u << py;
		for (int px = 0; px < LED_COLS; px++) {
			int sx = 2 * px - (LED_COLS - 1);
			int len = isqrt32((uint32_t)(FOCAL2 * FOCAL2 + sx * sx + sy * sy) << 8);   /* Q4 */
			int n[3];                                          /* direction, Q10 */
			for (int i = 0; i < 3; i++)
				n[i] = ((FOCAL2 * vw->fwd[i] + sx * vw->right[i] - sy * vw->up[i]) * 16) / len;

			uint32_t x = vw->pos[0], y = vw->pos[1], z = vw->pos[2];
			int t = 0, steps = 0, hit = 0, d = 0;
			while (steps < MAX_STEPS && t < MAX_DIST) {
				d = sponge_dist(x, y, z);
				if (d < 40 + (t >> 6)) { hit = 1; break; }
				x += (uint32_t)((n[0] * d) >> 10);
				y += (uint32_t)((n[1] * d) >> 10);
				z += (uint32_t)((n[2] * d) >> 10);
				t += d;
				steps++;
			}

			int level = 0;
			if (hit || steps >= MAX_STEPS) {
				/* Which way does the wall face? Walls are square to the
				 * axes, so the normal is the axis the distance changes
				 * fastest along. */
				int h = 60 + (t >> 6);
				int g[3];
				g[0] = sponge_dist(x + h, y, z) - sponge_dist(x - h, y, z);
				g[1] = sponge_dist(x, y + h, z) - sponge_dist(x, y - h, z);
				g[2] = sponge_dist(x, y, z + h) - sponge_dist(x, y, z - h);
				int gx = abs(g[0]), gy = abs(g[1]), gz = abs(g[2]);
				int face = gx >= gy ? (gx >= gz ? 0 : 2) : (gy >= gz ? 1 : 2);
				int nrm[3] = { 0, 0, 0 };                      /* which way the wall faces, Q10 */
				if (vw->finite == 2) {
					/* curved and twisted: use the slope itself */
					int gl = isqrt32((uint32_t)(g[0] * g[0] + g[1] * g[1] + g[2] * g[2])) + 1;
					for (int i = 0; i < 3; i++) nrm[i] = (g[i] * 1024) / gl;
				} else {
					nrm[face] = g[face] < 0 ? -1024 : 1024;
				}

				int near = 256 - (t * 256) / MAX_DIST;         /* fade into the distance */
				if (near < 0) near = 0;
				for (int k = 0; k < 5; k++) {
					const struct sponge_light *lt = &vw->light[k];
					if (!lt->power) continue;
					int l[3] = { (int)(lt->pos[0] - x) >> 7, (int)(lt->pos[1] - y) >> 7,
					             (int)(lt->pos[2] - z) >> 7 };
					int v = lit(l, nrm, lt) * (128 + near / 2) >> 8;
					level += v * v;                            /* light adds up */
				}
				level = (level + 127) / 255;
				if (level > 255) level = 255;
			}
			for (int k = 0; k < 8; k++)
				if (level & (1 << k)) gray_back[k][px] |= bit;
		}
	}
}

static void sponge_frame(void)
{
	uint32_t now = TMOS_GetSystemClock();
	uint32_t dt = paused ? 0 : now - last_clock;
	last_clock = now;
	static const uint16_t wave_ticks[4] = { 13280, 8160, 20960, 10720 };   /* 8.3, 5.1, 13.1, 6.7 s */
	for (int k = 0; k < 4; k++)
		ph[k] += (dt << 16) / wave_ticks[k];
	/* speed rises and falls a little */
	travel += dt * (uint32_t)(SPEED + ((8 * isin16(ph[1])) >> 10));

	/* where we are: in the middle of the tunnel, swaying (it is 1/3 wide) */
	uint32_t cx = 32768 + ((4200 * isin16(ph[0]) + 2000 * isin16(ph[3])) >> 10);
	uint32_t cy = 32768 + ((3600 * isin16(ph[2]) + 2200 * isin16(ph[1])) >> 10);

	/* where we look: around, up and down, and rolling */
	uint32_t yaw   = (uint32_t)((9000 * isin16(ph[2]) + 4600 * isin16(ph[3])) >> 10);
	uint32_t pitch = (uint32_t)((4000 * isin16(ph[0]) + 2400 * isin16(ph[1])) >> 10);
	uint32_t roll  = (uint32_t)((9000 * isin16(ph[3]) + 5000 * isin16(ph[0])) >> 10);
	int sy_ = isin16(yaw), cy_ = isin16(yaw + 16384);
	int sp = isin16(pitch), cp = isin16(pitch + 16384);
	int sr = isin16(roll), cr = isin16(roll + 16384);

	int fwd[3] = { (sy_ * cp) >> 10, sp, (cy_ * cp) >> 10 };
	int r0[3]  = { cy_, 0, -sy_ };
	int u0[3]  = { -(sy_ * sp) >> 10, cp, -(cy_ * sp) >> 10 };
	int right[3], up[3];
	for (int i = 0; i < 3; i++) {
		right[i] = (cr * r0[i] + sr * u0[i]) >> 10;
		up[i]    = (cr * u0[i] - sr * r0[i]) >> 10;
	}

	memset(gray_back, 0, sizeof(gray_back));
	/* the light flies well ahead of us down the tunnel, weaving a little:
	 * as if we were chasing it */
	struct sponge_view vw;
	memset(&vw, 0, sizeof(vw));
	vw.pos[0] = cx; vw.pos[1] = cy; vw.pos[2] = travel;
	for (int i = 0; i < 3; i++) { vw.fwd[i] = fwd[i]; vw.right[i] = right[i]; vw.up[i] = up[i]; }
	vw.light[0].pos[0] = 32768 + ((3000 * isin16(ph[1] + 20000)) >> 10);
	vw.light[0].pos[1] = 32768 + ((3000 * isin16(ph[3] + 9000)) >> 10);
	vw.light[0].pos[2] = travel + 60000 + ((12000 * isin16(ph[2])) >> 10);
	vw.light[0].power = 256; vw.light[0].reach2 = 140000; vw.light[0].ambient = 30;
	sponge_render(&vw);
	gray_publish();
}

static void on_pause(void) { paused = !paused; }
static void to_gasket(void) { fx_stop(); gasket_start(); }
static void sponge_exit(void)
{
	fx_stop();
	gray_off();
	return_to_menu();
}

void sponge_start(void)
{
	last_clock = TMOS_GetSystemClock();
	gray_on();
	sponge_frame();

	btn_onOnePress(KEY1, on_pause);
	btn_onLongPress(KEY1, NULL);
	btn_onOnePress(KEY2, to_gasket);
	btn_onLongPress(KEY2, sponge_exit);

	fx_start(sponge_frame, FRAME_MS);
}
