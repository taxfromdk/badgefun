/* Bulb: fly low round a ball cut out of a Menger sponge, while it warps.
 *
 * The ball has a radius of 0.72 cube and sits where the sponge's three large
 * tunnels cross, so it is pierced by three square shafts and covered in
 * smaller holes. It warps all the time: it twists about its axis, one way and
 * then the other, and its pattern of holes swells and shrinks.
 *
 * The ship circles it a tenth of a cube above the surface, on a circle that
 * slowly tips over so that in time it passes over all of the ball. The pilot
 * looks ahead and down at the surface.
 *
 * At random moments (and whenever KEY1 is tapped) the ship fires a pair of
 * lights forward. The ball pulls them in: they fall towards its middle,
 * bounce on the surface - or drop into a hole and rattle around inside - and
 * light the walls around them, until they have bounced seven times or burn
 * out.
 *
 *   KEY1 short : fire a pair
 *   KEY2 short : switch to Skim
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
#define FOCAL2        44                   /* as in sponge.c */

#define ORBIT         53740                /* fly at 0.82 cube from the middle: 0.1 above the ball */
#define LAP_TICKS     24000                /* once round in 15 s             */
#define TIP_TICKS     96000                /* the circle tips right over in 60 s */

#define SHOTS         4
#define SHOT_TICKS    6400                 /* a shot lives 4 s at most       */
#define SHOT_BOUNCES  6                    /* ... or until its seventh bounce */
#define SHOT_FADE     480
#define GRAVITY       18                   /* Q8 per tick^2: 2.8 cubes/s^2   */

void return_to_menu(void);

static uint32_t last_clock;
static uint32_t ph[4];
static uint32_t phi, tip;                  /* round the circle; how far it has tipped */

static struct {
	uint32_t pos[3];
	int      vel[3];                       /* Q8 per tick                    */
	int      age, dying, bounces, power;
} shots[SHOTS];
static int      next_shot = 1600;
static int      pair_wait, pair_side;
static volatile uint8_t fire_request;

static int isqrt(uint32_t v)
{
	uint32_t r = 0, b = 1u << 30;
	while (b) {
		if (v >= r + b) { v -= r + b; r = (r >> 1) + b; }
		else r >>= 1;
		b >>= 2;
	}
	return (int)r;
}

static void move_shot(int k, int dt)
{
	uint32_t *q = shots[k].pos;
	int *v = shots[k].vel;
	while (dt > 0 && !shots[k].dying) {
		int sub = dt > 12 ? 12 : dt;
		dt -= sub;
		/* the pull of the sponge: towards its middle */
		int r[3] = { ((int)q[0] - 32768) >> 7, ((int)q[1] - 32768) >> 7, ((int)q[2] - 32768) >> 7 };
		int len = isqrt((uint32_t)(r[0] * r[0] + r[1] * r[1] + r[2] * r[2])) + 1;
		int step[3];
		for (int i = 0; i < 3; i++) {
			v[i] -= (r[i] * GRAVITY * sub) / len;
			step[i] = (v[i] * sub) >> 8;
			q[i] += (uint32_t)step[i];
		}
		if (sponge_dist(q[0], q[1], q[2]) >= 500) continue;
		/* Hit the surface: bounce off it, losing some speed. The surface
		 * faces the way the distance grows fastest. */
		int g[3];
		g[0] = sponge_dist(q[0] + 400, q[1], q[2]) - sponge_dist(q[0] - 400, q[1], q[2]);
		g[1] = sponge_dist(q[0], q[1] + 400, q[2]) - sponge_dist(q[0], q[1] - 400, q[2]);
		g[2] = sponge_dist(q[0], q[1], q[2] + 400) - sponge_dist(q[0], q[1], q[2] - 400);
		int gl = isqrt((uint32_t)(g[0] * g[0] + g[1] * g[1] + g[2] * g[2])) + 1;
		for (int i = 0; i < 3; i++) q[i] -= (uint32_t)step[i];
		if (sponge_dist(q[0], q[1], q[2]) < 0) { shots[k].dying = 1; break; }   /* stuck */
		int into = (v[0] >> 4) * g[0] / gl + (v[1] >> 4) * g[1] / gl + (v[2] >> 4) * g[2] / gl;   /* v.n / 16 */
		if (into < 0)
			for (int i = 0; i < 3; i++)
				v[i] -= (into * 29 * g[i]) / gl;           /* 29/16: back out at 0.8 of the speed */
		for (int i = 0; i < 3; i++) v[i] = (v[i] * 31) / 32;
		if (++shots[k].bounces > SHOT_BOUNCES) shots[k].dying = 1;
	}
}

static void bulb_frame(void)
{
	uint32_t now = TMOS_GetSystemClock();
	uint32_t dt = now - last_clock;
	last_clock = now;
	if (dt > 320) dt = 320;
	static const uint16_t wave_ticks[4] = { 36800, 14880, 10400, 7200 };   /* 23, 9.3, 6.5, 4.5 s */
	for (int k = 0; k < 4; k++)
		ph[k] += (dt << 16) / wave_ticks[k];

	/* The ball warps: it twists one way and the other (up to about 50
	 * degrees between its middle and its top), and its holes swell and
	 * shrink by an eighth. */
	bulb_twist = (49 * isin16(ph[1] * 2)) >> 10;
	bulb_scale = 1024 + ((130 * isin16(ph[2])) >> 10);
	bulb_inv = (1 << 20) / bulb_scale;

	/* round the circle, which tips over slowly; the speed rises and falls */
	phi += ((dt << 16) / LAP_TICKS) * (uint32_t)(1024 + ((250 * isin16(ph[2])) >> 10)) >> 10;
	tip += (dt << 16) / TIP_TICKS;
	int sp = isin16(phi), cp = isin16(phi + 16384);
	int st = isin16(tip), ct = isin16(tip + 16384);
	int n[3] = { cp, (sp * ct) >> 10, (sp * st) >> 10 };           /* up: away from the middle */
	int t[3] = { -sp, (cp * ct) >> 10, (cp * st) >> 10 };          /* along the circle */
	int w[3] = { 0, -st, ct };                                     /* to the right */

	struct sponge_view vw;
	memset(&vw, 0, sizeof(vw));
	vw.finite = 2;
	for (int i = 0; i < 3; i++)
		vw.pos[i] = (uint32_t)(32768 + ((n[i] * (ORBIT >> 2)) >> 8));

	/* the nose wanders a little from side to side; the pilot looks
	 * down at the surface by about 40 degrees (the ball curves away quickly) */
	int yaw = (150 * isin16(ph[0]) + 110 * isin16(ph[3])) >> 10;           /* Q10 */
	uint32_t down = (uint32_t)(7300 + ((900 * isin16(ph[2]) + 400 * isin16(ph[3])) >> 10));
	int sd = isin16(down), cd = isin16(down + 16384);
	uint32_t roll = (uint32_t)((500 * isin16(ph[1]) + 300 * isin16(ph[3])) >> 10);
	int sr = isin16(roll), cr = isin16(roll + 16384);
	int level[3];                                      /* ahead, level with the surface */
	for (int i = 0; i < 3; i++) {
		level[i] = t[i] + ((w[i] * yaw) >> 10);
		int right0 = w[i] - ((t[i] * yaw) >> 10);
		int up0 = (n[i] * cd + level[i] * sd) >> 10;
		vw.fwd[i]   = (level[i] * cd - n[i] * sd) >> 10;
		vw.right[i] = (cr * right0 + sr * up0) >> 10;
		vw.up[i]    = (cr * up0 - sr * right0) >> 10;
	}

	/* firing: pairs at random moments, one side a moment after the other */
	int launch = 0;
	next_shot -= (int)dt;
	if (next_shot <= 0 || fire_request) {
		int nfree = 0;
		for (int k = 0; k < SHOTS; k++)
			if (shots[k].age < 0) nfree++;
		if (nfree >= 2 && !pair_wait) {
			pair_side = (rand() & 1) ? 1 : -1;
			launch = 1;
			pair_wait = 130 + rand() % 130;
		}
		fire_request = 0;
		int r = rand() % 100;
		next_shot = r < 30 ? 500 + rand() % 700
		          : r < 70 ? 1600 + rand() % 3000
		          :          4000 + rand() % 5000;
	}
	if (pair_wait && !launch) {
		pair_wait -= (int)dt;
		if (pair_wait <= 0) { pair_wait = 0; pair_side = -pair_side; launch = 1; }
	}
	if (launch) {
		for (int k = 0; k < SHOTS; k++) {
			if (shots[k].age >= 0) continue;
			int speed = 34 + rand() % 22;              /* 0.8 to 1.4 cubes/s */
			for (int i = 0; i < 3; i++) {
				shots[k].pos[i] = vw.pos[i];
				/* ahead, a little outwards and a little upwards */
				int d = level[i] + ((pair_side * vw.right[i] * 150 + n[i] * 160) >> 10);
				shots[k].vel[i] = (d * speed) >> 2;
			}
			shots[k].age = 0; shots[k].dying = 0; shots[k].bounces = 0;
			break;
		}
	}
	sponge_finite = 2;
	for (int k = 0; k < SHOTS; k++) {
		shots[k].power = 0;
		if (shots[k].age < 0) continue;
		shots[k].age += (int)dt;
		if (!shots[k].dying) {
			move_shot(k, (int)dt);
			if (shots[k].age > SHOT_TICKS) shots[k].dying = 1;
		} else {
			shots[k].dying += (int)dt;
		}
		shots[k].power = 256;
		if (shots[k].dying) shots[k].power = 256 - (shots[k].dying * 256) / SHOT_FADE;
		if (shots[k].power <= 0) { shots[k].power = 0; shots[k].age = -1; }
	}

	/* the lights: the ship's lamp, and the shots */
	for (int i = 0; i < 3; i++) vw.light[0].pos[i] = vw.pos[i];
	vw.light[0].power = 256; vw.light[0].reach2 = 260000; vw.light[0].ambient = 30;
	for (int k = 0; k < SHOTS; k++) {
		for (int i = 0; i < 3; i++) vw.light[1 + k].pos[i] = shots[k].pos[i];
		vw.light[1 + k].power = shots[k].power; vw.light[1 + k].reach2 = 30000;
	}

	memset(gray_back, 0, sizeof(gray_back));
	sponge_render(&vw);

	/* the shots themselves, as bright points */
	for (int k = 0; k < SHOTS; k++) {
		if (shots[k].power <= 100) continue;
		int zc = 0, xc = 0, yc = 0;
		for (int i = 0; i < 3; i++) {
			int rel = (int)(shots[k].pos[i] - vw.pos[i]) >> 6;
			zc += rel * vw.fwd[i]; xc += rel * vw.right[i]; yc += rel * vw.up[i];
		}
		zc >>= 10; xc >>= 10; yc >>= 10;
		if (zc > 20) {
			int px = (FOCAL2 * xc / zc + LED_COLS) >> 1;
			int py = (-FOCAL2 * yc / zc + LED_ROWS) >> 1;
			if (px >= 0 && px < LED_COLS && py >= 0 && py < LED_ROWS)
				for (int j = 0; j < 8; j++) gray_back[j][px] |= 1u << py;
		}
	}
	gray_publish();
}

static void on_fire(void) { fire_request = 1; }
static void to_skim(void) { fx_stop(); skim_start(); }
static void bulb_exit(void)
{
	fx_stop();
	gray_off();
	return_to_menu();
}

void bulb_start(void)
{
	static uint8_t started;                /* later starts pick up where it was */
	if (!started) {
		started = 1;
		phi = 0; tip = 0; pair_wait = 0;
		for (int k = 0; k < SHOTS; k++) shots[k].age = -1;
	}
	last_clock = TMOS_GetSystemClock();
	gray_on();
	bulb_frame();

	btn_onOnePress(KEY1, on_fire);
	btn_onLongPress(KEY1, NULL);
	btn_onOnePress(KEY2, to_skim);
	btn_onLongPress(KEY2, bulb_exit);

	fx_start(bulb_frame, FRAME_MS);
}
