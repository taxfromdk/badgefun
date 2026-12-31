/* Hole: a rocket flies past the camera and falls into a black hole.
 *
 * The camera floats in space, held in the hand. Behind everything are
 * stars, drifting slowly by. To the right of the middle is a black hole:
 * nothing of it can be seen but what it does to the light that passes it.
 * A star at the distance b from it (as seen without the hole) shows up
 * twice, on the line through the hole and the star: at
 *     (b + sqrt(b*b + 4*E*E)) / 2      on the star's own side, and at
 *     (sqrt(b*b + 4*E*E) - b) / 2      on the other side, inside the ring,
 * E being the radius of the ring that a star straight behind the hole would
 * be drawn out to (3.5 LEDs). Both are brighter the nearer they are to that
 * ring; within 1.5 LEDs of the middle nothing gets out.
 *
 *   0.9 s  the rocket comes in from the left, close by and large: a fat
 *          hull, checkered, on three legs, turning about its own axis, its
 *          engine leaving glows behind that fade within a second
 *   ...    it swings round the hole on a narrowing spiral, getting smaller
 *          as it gets farther away, and more and more bent by the hole:
 *          for every LED the line of sight is turned back by E*E/r towards
 *          the hole before it is asked what of the rocket it meets
 *   7.0 s  it is gone
 *   8.0 s  the same again, with other stars
 *
 * The rocket is no picture but a shape given by its distance function: the
 * hull is a circular arc spun round the axis, the legs are capsules that
 * widen towards the foot. Each LED's line of sight is marched along until
 * the distance is nothing; the light there follows from the way the surface
 * faces a lamp up to the left behind the camera.
 *
 * Positions on the panel are in 1/16 LED, the rocket's own in 1/1024 of its
 * unit (it is 3.1 units long and 1.2 across the hull), time in ticks of
 * 1/1600 s. Nothing is kept from frame to frame: all follows from the time.
 * The picture is put together in a buffer of one byte of light per LED, in
 * memory borrowed from Life.
 *
 * KEY1 short: from the start     KEY2 short: on to Link     KEY2 long: the menu
 */
#include "life.h"

#include <stdlib.h>
#include <string.h>

#include "CH58x_common.h"
#include "CH58xBLE_LIB.h"
#include "button.h"
#include "leddrv.h"

#define FRAME_MS   2
#define TICKS      12800                   /* 8 s */
#define T_IN       1400                    /* the rocket comes in           */
#define T_OUT      11200                   /* it is gone                    */
#define RING       56                      /* E, in 1/16 LED                */
#define RING2      (RING * RING)
#define SHADOW     24                      /* nothing gets out from within  */
#define HOLE_X     (30 * 16 + 8)
#define HOLE_Y     (5 * 16)
#define STARS      40
#define DRIFT      40                      /* of the stars: 1/16 LED per 16 ticks */
#define GLOWS      26
#define GLOW_EVERY 56                      /* ticks                         */
#define GLOW_LIFE  1440
#define NEAR       1075                    /* size of the rocket when it comes in: 1/256 LED per unit */
#define BOUND      2000                    /* all of the rocket is within this of its middle */

void return_to_menu(void);

struct mem {
	uint8_t light[LED_ROWS][LED_COLS];
	int     u[3], a[3], v[3];              /* the rocket's axes as the camera sees them: a is its nose */
	int     lamp[3];                       /* where the light comes from, in the rocket's own axes */
};
static struct mem *m;
static uint32_t began, seed;
static int16_t  hx, hy;                    /* where the hole is on the panel now */

static uint32_t isqrt(uint32_t v)
{
	uint32_t r = 0, b = 1u << 30;
	while (b > v) b >>= 2;
	for (; b; b >>= 2) {
		if (v >= r + b) { v -= r + b; r = (r >> 1) + b; }
		else r >>= 1;
	}
	return r;
}

/* Something random, the same every time for the same h. */
static uint32_t mix(uint32_t h, uint32_t salt)
{
	h = (h ^ salt * 0x9e3779b9u) * 0x85ebca6bu;
	return h ^ h >> 15;
}

/* Something that wanders between -1024 and 1024, smoothly. */
static int wander(uint32_t t, uint32_t period, uint32_t salt)
{
	uint32_t i = t / period;
	int f = (int)(t % period * 1024 / period);
	int a = (int)(mix(i, salt) & 2047) - 1024, b = (int)(mix(i + 1, salt) & 2047) - 1024;
	f = (f * f * (3 * 1024 - 2 * f)) >> 20;
	return a + (((b - a) * f) >> 10);
}

/* Add light at a point of the panel, shared out over the four LEDs around it. */
static void spot(int x16, int y16, int light)
{
	int x = x16 >> 4, y = y16 >> 4, fx = x16 & 15, fy = y16 & 15;
	for (int j = 0; j < 2; j++)
		for (int i = 0; i < 2; i++) {
			int px = x + i, py = y + j;
			if (px < 0 || px >= LED_COLS || py < 0 || py >= LED_ROWS) continue;
			int v = m->light[py][px] + ((light * (i ? fx : 16 - fx) * (j ? fy : 16 - fy)) >> 8);
			m->light[py][px] = (uint8_t)(v > 255 ? 255 : v);
		}
}

/* A point of light behind the hole, at (x, y) if the hole were not there:
 * draw what the hole makes of it. */
static void bent(int x, int y, int light)
{
	int bx = x - hx, by = y - hy;
	if (bx > 1400 || bx < -1400 || by > 1400 || by < -1400 || light <= 0) return;
	if (!bx && !by) bx = 1;
	int b = (int)isqrt((uint32_t)(bx * bx + by * by));
	int s = (int)isqrt((uint32_t)(bx * bx + by * by + 4 * RING2));
	int far = (b + s) / 2, near = (s - b) / 2;

	int gain = 256;                                        /* outside the ring: u^4 / (u^4 - 1), u = far / E */
	int u2 = far * far * 256 / RING2;
	if (u2 < 2048) {
		int u4 = (u2 * u2) >> 8, over = u4 - 256;
		gain = u4 * 256 / (over < 64 ? 64 : over);
		if (gain > 1024) gain = 1024;
	}
	spot(hx + bx * far / b, hy + by * far / b, (light * gain) >> 8);

	if (near < SHADOW) return;                             /* inside it: u^4 / (1 - u^4) */
	u2 = near * near * 256 / RING2;
	int u4 = (u2 * u2) >> 8, under = 256 - u4;
	gain = u4 * 256 / (under < 64 ? 64 : under);
	if (gain > 1024) gain = 1024;
	spot(hx - bx * near / b, hy - by * near / b, (light * gain) >> 8);
}

/* How far along its way the rocket is at t: 0..1024. */
static int along(int t)
{
	int f = (t - T_IN) * 1024 / (T_OUT - T_IN);
	return f < 0 ? 0 : f > 1024 ? 1024 : f;
}

/* Where the rocket is at t, from the hole in 1/16 LED, and how large
 * (1/256 LED per unit): a spiral round the hole, seen from the side, that
 * starts 41 LEDs to the left and turns three quarters round. */
static void where(int t, int p[2], int *size)
{
	int f = along(t), q = 1024 - f, f2 = (f * f) >> 10;
	int rho = (656 * ((q * q) >> 10)) >> 10;
	uint32_t phi = 32768u + (uint32_t)((49152 * f2) >> 10);
	p[0] = (rho * isin16(phi + 16384)) >> 10;
	p[1] = (rho * isin16(phi) * 9) >> 15;
	*size = NEAR * 1024 / (1024 + 14 * ((f2 * f) >> 10));       /* it gets away faster and faster */
}

/* Which way it is heading on the panel at t: length 1024. */
static void heading(int t, int d[2])
{
	int p[2], q[2], s;
	where(t, p, &s);
	where(t + 24, q, &s);
	d[0] = q[0] - p[0];
	d[1] = q[1] - p[1];
	int l = (int)isqrt((uint32_t)(d[0] * d[0] + d[1] * d[1]));
	if (!l) { d[0] = 1024; d[1] = 0; return; }
	d[0] = d[0] * 1024 / l;
	d[1] = d[1] * 1024 / l;
}

/* The rocket: how far is p from its surface? If n is given, also which way
 * the surface faces there (length 1024) and, returned in n[3], how light
 * its paint is (0..255); `plain` leaves the checks out. The axis is y, the
 * nose at +1.56, the feet at -1.59. */
static int rocket(const int p[3], int *n, int plain)
{
	int x = p[0], y = p[1], z = p[2];
	int r = (int)isqrt((uint32_t)(x * x + z * z));
	int hy_ = y - 102, low = hy_ < 0;
	if (low) hy_ = (hy_ * 89) >> 6;                        /* the lower half is shorter */
	int qx = r + 1516;
	int len = (int)isqrt((uint32_t)(qx * qx + hy_ * hy_));
	int hull = ((len - 2130) * 3) >> 2;

	int leg = 1 << 20, k = 0, lx = 0, ly = 0, lz = 0, ll = 1, h = 0;
	if (y < 260) {
		/* the leg nearest of the three, 120 degrees apart */
		int c1 = (-512 * x + 887 * z) >> 10, c2 = (-512 * x - 887 * z) >> 10;
		int fx = x, fz = z;
		if (c1 > fx && c1 >= c2) { k = 1; fx = c1; fz = (-887 * x - 512 * z) >> 10; }
		else if (c2 > fx)        { k = 2; fx = c2; fz = (887 * x - 512 * z) >> 10; }
		/* from (0.40, -0.02) out and down to (0.75, -1.30), 0.10 thick growing to 0.26 */
		int ax = fx - 410, ay = y + 20;
		h = (ax * 358 - ay * 1310) / 1801;
		h = h < 0 ? 0 : h > 1024 ? 1024 : h;
		lx = ax - ((358 * h) >> 10);
		ly = ay + ((1310 * h) >> 10);
		lz = fz;
		ll = (int)isqrt((uint32_t)(lx * lx + ly * ly + lz * lz));
		leg = ((ll - 102 - ((164 * h) >> 10)) * 15) >> 4;
		if (!ll) ll = 1;
	}
	if (!n) return hull < leg ? hull : leg;

	if (leg < hull) {
		int nx = lx * 1024 / ll, nz = lz * 1024 / ll;
		static const int16_t turn[3][2] = { { 1024, 0 }, { -512, 887 }, { -512, -887 } };
		n[0] = (nx * turn[k][0] - nz * turn[k][1]) >> 10;
		n[1] = ly * 1024 / ll;
		n[2] = (nx * turn[k][1] + nz * turn[k][0]) >> 10;
		n[3] = h > 800 ? 255 : 130;                        /* light feet */
		return leg;
	}
	if (!r) r = 1;
	if (!len) len = 1;
	int gr = qx * 1024 / len, gy = hy_ * 1024 / len;
	if (low) gy = (gy * 89) >> 6;
	int gl = (int)isqrt((uint32_t)(gr * gr + gy * gy));
	if (!gl) gl = 1;
	n[0] = gr * x / r * 1024 / gl;
	n[1] = gy * 1024 / gl;
	n[2] = gr * z / r * 1024 / gl;
	n[3] = 170;
	if (!plain && y > -420 && y < 1020)                    /* checks round the middle, as on that other rocket */
		n[3] = (((y + 420) / 480) ^ (x > 0) ^ (z > 0)) & 1 ? 255 : 70;
	return hull;
}

static void hole_frame(void)
{
	uint32_t now = TMOS_GetSystemClock();
	if (now - began >= TICKS) { began = now; seed = (uint32_t)rand(); }
	int t = (int)(now - began);

	/* the hand that holds the camera */
	hx = (int16_t)(HOLE_X + ((2 * wander(now, 2600, 1) + wander(now, 900, 2)) >> 8));
	hy = (int16_t)(HOLE_Y + ((2 * wander(now, 2200, 3) + wander(now, 800, 4)) >> 9));

	memset(m->light, 0, sizeof(m->light));
	for (uint32_t i = 0; i < STARS; i++) {
		uint32_t h = mix(seed, i + 1);
		int x = (int)(((h & 1023) - (uint32_t)(t * DRIFT / 16)) & 1023) - 160;
		int y = (int)((h >> 10) % 272) - 48;
		bent(x + hx - HOLE_X, y + hy - HOLE_Y, h >> 29 ? 10 + (int)((h >> 20) % 36) : 150);
	}
	prof(0);                                               /* (the stars) */

	int f = along(t), on = t >= T_IN && t < T_OUT;
	int fade = f > 880 ? (1024 - f) * 256 / 144 : 256;     /* it goes dark as it goes in */
	if (on || t < T_OUT + GLOW_LIFE)
		for (int i = 0; i < GLOWS; i++) {                  /* what the engine left behind */
			int born = (t / GLOW_EVERY - i) * GLOW_EVERY, age = t - born;
			if (born < T_IN || born >= T_OUT - 640 || age >= GLOW_LIFE) continue;
			int p[2], d[2], s;
			where(born, p, &s);
			heading(born, d);
			uint32_t h = mix(seed ^ 0x51ed, (uint32_t)born);
			int j = s / 40 + 2;
			int x = hx + p[0] - ((d[0] * (s >> 4)) >> 10) + (int)(h % (uint32_t)(2 * j + 1)) - j;
			int y = hy + p[1] - ((d[1] * (s >> 4)) >> 10) + (int)((h >> 12) % (uint32_t)(2 * j + 1)) - j;
			int left = (GLOW_LIFE - age) * 256 / GLOW_LIFE;
			int light = 90 + s / 4;
			if (light > 255) light = 255;
			bent(x, y, (light * left) >> 8);
		}
	prof(1);                                               /* (the trail) */

	if (on) {
		int p[2], d[2], size;
		where(t, p, &size);
		heading(t, d);
		/* its axes: the nose points where it is heading and away from the
		 * camera, more and more; it turns about its axis once in 3 s */
		int az = 256 + ((560 * f) >> 10), ct = (int)isqrt((uint32_t)(1024 * 1024 - az * az));
		int *a = m->a, *u = m->u, *v = m->v;
		a[0] = (ct * d[0]) >> 10; a[1] = (ct * d[1]) >> 10; a[2] = az;
		int e1[3] = { -d[1], d[0], 0 };
		int e2[3] = { -(az * d[0]) >> 10, -(az * d[1]) >> 10, ct };
		uint32_t roll = (uint32_t)t * 65536u / 4800u;
		int cr = isin16(roll + 16384), sr = isin16(roll);
		static const int16_t lamp[3] = { -461, -614, -676 };
		for (int i = 0; i < 3; i++) {
			u[i] = (e1[i] * cr + e2[i] * sr) >> 10;
			v[i] = (-e1[i] * sr + e2[i] * cr) >> 10;
		}
		m->lamp[0] = (lamp[0] * u[0] + lamp[1] * u[1] + lamp[2] * u[2]) >> 10;
		m->lamp[1] = (lamp[0] * a[0] + lamp[1] * a[1] + lamp[2] * a[2]) >> 10;
		m->lamp[2] = (lamp[0] * v[0] + lamp[1] * v[1] + lamp[2] * v[2]) >> 10;

		int inv = (16384 << 10) / size;                    /* units (Q10) per 1/16 LED, Q10 */
		int pix = inv >> 6;                                /* one LED in the rocket's units */
		int eps = pix / 6 < 8 ? 8 : pix / 6;
		int pull = (f - 200) * 4;                          /* the hole's hold on its light grows as it gets near */
		pull = pull < 0 ? 0 : pull > 1024 ? 1024 : pull;
		int cx = hx + p[0], cy = hy + p[1];
		int plain = pix > 420;

		for (int py = 0; py < LED_ROWS; py++)
			for (int px = 0; px < LED_COLS; px++) {
				int sx = px * 16, sy = py * 16;
				if (pull) {
					int tx = sx - hx, ty = sy - hy, r2 = tx * tx + ty * ty;
					if (r2 < SHADOW * SHADOW) continue;
					int k = 1024 - pull * RING2 / r2;
					sx = hx + ((tx * k) >> 10);
					sy = hy + ((ty * k) >> 10);
				}
				int dx = sx - cx, dy = sy - cy;
				if (dx > 500 || dx < -500 || dy > 500 || dy < -500) continue;
				dx = (dx * inv) >> 10;
				dy = (dy * inv) >> 10;
				if (dx >= BOUND || dx <= -BOUND || dy >= BOUND || dy <= -BOUND) continue;
				int d2 = dx * dx + dy * dy;
				if (d2 >= BOUND * BOUND) continue;
				int half = (int)isqrt((uint32_t)(BOUND * BOUND - d2));
				int o[3] = {
					(dx * u[0] + dy * u[1] - half * u[2]) >> 10,
					(dx * a[0] + dy * a[1] - half * a[2]) >> 10,
					(dx * v[0] + dy * v[1] - half * v[2]) >> 10,
				};
				int q[3], least = 1 << 20, go = 0, hit = 0;
				for (int step = 0; step < 24 && go < 2 * half; step++) {
					q[0] = o[0] + ((u[2] * go) >> 10);
					q[1] = o[1] + ((a[2] * go) >> 10);
					q[2] = o[2] + ((v[2] * go) >> 10);
					int dist = rocket(q, NULL, 0);
					if (dist < least) least = dist;
					if (dist < eps) { hit = 1; break; }
					go += dist;
				}
				if (hit) {
					int n[4];
					rocket(q, n, plain);
					int facing = (n[0] * m->lamp[0] + n[1] * m->lamp[1] + n[2] * m->lamp[2]) >> 10;
					if (facing < 0) facing = 0;
					int light = (n[3] * (50 + ((206 * facing) >> 10))) >> 8;
					m->light[py][px] = (uint8_t)((light * fade) >> 8);
				} else if (least < pix / 2) {                  /* it passes close by: the edge, softly */
					int c = (256 - least * 512 / pix) * fade >> 8;
					m->light[py][px] = (uint8_t)((m->light[py][px] * (256 - c) + 90 * c) >> 8);
				}
			}

		/* the engine burns */
		if (t < T_OUT - 640) {
			int light = 60 + size / 4;
			if (light > 255) light = 255;
			bent(cx - ((d[0] * (size >> 4)) >> 10), cy - ((d[1] * (size >> 4)) >> 10),
			     light * (150 + rand() % 106) >> 8);
		}
	}
	prof(2);                                               /* (the rocket) */

	memset(gray_back, 0, sizeof(gray_back));
	for (int py = 0; py < LED_ROWS; py++)
		for (int px = 0; px < LED_COLS; px++) {
			int level = m->light[py][px];
			for (int b = 0; level; b++, level >>= 1)
				if (level & 1) gray_back[b][px] |= (uint16_t)(1u << py);
		}
	prof(3);                                               /* (from the buffer to the bit-planes) */
	gray_publish();
}

static void again(void) { began = TMOS_GetSystemClock(); seed = (uint32_t)rand(); }
static void to_next(void) { fx_stop(); link_start(); }
static void hole_exit(void)
{
	fx_stop();
	gray_off();
	return_to_menu();
}

void hole_start(void)
{
	m = life_lend_grid();
	again();
	gray_on();
	hole_frame();

	btn_onOnePress(KEY1, again);
	btn_onLongPress(KEY1, NULL);
	btn_onOnePress(KEY2, to_next);
	btn_onLongPress(KEY2, hole_exit);

	fx_start(hole_frame, FRAME_MS);
}
