/* Skim: fly low over the outside of a Menger sponge.
 *
 * The sponge is one cube with square holes cut through it at three sizes
 * (1/3, 1/9 and 1/27 of the cube); around it is empty space. The ship circles
 * it at a height of about a tenth of the cube: straight over a face, then
 * round the edge on a wide curve to the next face, drifting slowly from side
 * to side so that the track is never the same twice and regularly passes over
 * the large hole in the middle of a face. The pilot looks ahead and down at
 * the surface.
 *
 * At random moments (and whenever KEY1 is tapped) the ship fires a pair of
 * lights forward. The sponge pulls them in: they fall towards its middle,
 * bounce on the surface - or drop into a hole and rattle around inside - and
 * light the walls around them, until they have bounced seven times or burn
 * out.
 *
 *   KEY1 short : fire a pair
 *   KEY2 short : switch to Ship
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

/* the track round the sponge, 65536 = one cube */
#define HEIGHT        5900                 /* 0.09 cube above a face         */
#define ROUND         22938                /* edges are rounded at radius 0.35 */
#define FLAT          (32768 + HEIGHT - ROUND)     /* half the straight part */
#define ARC           ((ROUND * 201) / 128)        /* a quarter circle       */
#define QUARTER       (2 * FLAT + ARC)
#define LOOK_AHEAD    17000                /* the view leads the ship by 0.26 cube */
#define SPEED         12                   /* per tick: 0.3 cubes/s          */

#define SHOTS         4
#define SHOT_TICKS    6400                 /* a shot lives 4 s at most       */
#define SHOT_BOUNCES  6                    /* ... or until its seventh bounce */
#define SHOT_FADE     480
#define GRAVITY       18                   /* Q8 per tick^2: 2.8 cubes/s^2   */

void return_to_menu(void);

static uint32_t last_clock;
static uint32_t ph[4];
static uint32_t track;                     /* distance into the present lap  */
static int      laps;
static int      psi_view;                  /* which way is up, eased; 16384 = a quarter turn */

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
		/* Hit the surface: bounce off the face that was hit (the axis the
		 * distance changes fastest along), losing some speed. */
		int g[3];
		g[0] = sponge_dist(q[0] + 400, q[1], q[2]) - sponge_dist(q[0] - 400, q[1], q[2]);
		g[1] = sponge_dist(q[0], q[1] + 400, q[2]) - sponge_dist(q[0], q[1] - 400, q[2]);
		g[2] = sponge_dist(q[0], q[1], q[2] + 400) - sponge_dist(q[0], q[1], q[2] - 400);
		int face = abs(g[0]) >= abs(g[1]) ? (abs(g[0]) >= abs(g[2]) ? 0 : 2)
		                                  : (abs(g[1]) >= abs(g[2]) ? 1 : 2);
		for (int i = 0; i < 3; i++) q[i] -= (uint32_t)step[i];
		if (sponge_dist(q[0], q[1], q[2]) < 0) { shots[k].dying = 1; break; }   /* stuck */
		if ((v[face] > 0) != (g[face] > 0))            /* moving into the wall */
			v[face] = -(v[face] * 13) / 16;
		for (int i = 0; i < 3; i++)
			if (i != face) v[i] = (v[i] * 15) / 16;
		if (++shots[k].bounces > SHOT_BOUNCES) shots[k].dying = 1;
	}
}

static void skim_frame(void)
{
	uint32_t now = TMOS_GetSystemClock();
	uint32_t dt = now - last_clock;
	last_clock = now;
	if (dt > 320) dt = 320;
	static const uint16_t wave_ticks[4] = { 36800, 14880, 10400, 7200 };   /* 23, 9.3, 6.5, 4.5 s */
	for (int k = 0; k < 4; k++)
		ph[k] += (dt << 16) / wave_ticks[k];

	/* along the track; the speed rises and falls a little */
	track += dt * (uint32_t)(SPEED + ((3 * isin16(ph[2])) >> 10));
	while (track >= 4 * QUARTER) { track -= 4 * QUARTER; laps++; }
	int k4 = (int)(track / QUARTER), s = (int)(track % QUARTER);

	/* this quarter of the lap: straight up the +x face, then round the
	 * edge towards the +y face */
	int lx, ly, th = 0;
	if (s < 2 * FLAT) {
		lx = FLAT + ROUND; ly = s - FLAT;
	} else {
		th = ((s - 2 * FLAT) * 16384) / ARC;
		lx = FLAT + ((ROUND * isin16((uint32_t)th + 16384)) >> 10);
		ly = FLAT + ((ROUND * isin16((uint32_t)th)) >> 10);
	}
	for (int i = 0; i < k4; i++) { int t = lx; lx = -ly; ly = t; }

	/* drift from side to side across the face */
	int drift = (14000 * isin16(ph[0]) + 4500 * isin16(ph[1])) >> 10;

	struct sponge_view vw;
	memset(&vw, 0, sizeof(vw));
	vw.finite = 1;
	vw.pos[0] = (uint32_t)(32768 + lx);
	vw.pos[1] = (uint32_t)(32768 + ly);
	vw.pos[2] = (uint32_t)(32768 + drift);

	/* Which way is up: away from the face below, turning with the track
	 * round an edge, eased so the view swings over an edge gently. */
	/* (taken a little ahead on the track, so the pilot looks over an edge
	 * before the ship gets there, at the face that is coming) */
	uint32_t ahead = track + LOOK_AHEAD;
	int ka = (int)(ahead / QUARTER), sa = (int)(ahead % QUARTER);
	int psi = (laps * 4 + ka) * 16384 + (sa < 2 * FLAT ? 0 : ((sa - 2 * FLAT) * 16384) / ARC);
	int ease = (int)dt * 1024 / 720;                   /* 0.45 s */
	if (ease > 1024) ease = 1024;
	psi_view += ((psi - psi_view) * ease) >> 10;
	int nx = isin16((uint32_t)psi_view + 16384), ny = isin16((uint32_t)psi_view);
	int n[3] = { nx, ny, 0 };                          /* up, Q10 */
	int t[3] = { -ny, nx, 0 };                         /* along the track */

	/* the nose follows the drift and wanders a little; the pilot looks
	 * down at the surface by about 20 degrees */
	int yaw = (199 * isin16(ph[0] + 16384) + 160 * isin16(ph[1] + 16384)
	         + 90 * isin16(ph[3])) >> 10;                              /* Q10 */
	uint32_t down = (uint32_t)(3700 + ((1100 * isin16(ph[2]) + 500 * isin16(ph[3])) >> 10));
	int sd = isin16(down), cd = isin16(down + 16384);
	uint32_t roll = (uint32_t)((1500 * isin16(ph[1]) + 900 * isin16(ph[3])) >> 10);
	int sr = isin16(roll), cr = isin16(roll + 16384);
	int level[3];                                      /* ahead, level with the surface */
	for (int i = 0; i < 3; i++) {
		int ez = (i == 2) ? 1024 : 0;
		level[i] = t[i] + ((ez * yaw) >> 10);
		int right0 = ez - ((t[i] * yaw) >> 10);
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
	sponge_finite = 1;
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
	vw.light[0].power = 230; vw.light[0].reach2 = 160000; vw.light[0].ambient = 25;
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
static void to_ship(void) { fx_stop(); ship_start(); }
static void skim_exit(void)
{
	fx_stop();
	gray_off();
	return_to_menu();
}

void skim_start(void)
{
	static uint8_t started;                /* later starts pick up where it was */
	if (!started) {
		started = 1;
		track = 0; laps = 0; psi_view = 0; pair_wait = 0;
		for (int k = 0; k < SHOTS; k++) shots[k].age = -1;
	}
	last_clock = TMOS_GetSystemClock();
	gray_on();
	skim_frame();

	btn_onOnePress(KEY1, on_fire);
	btn_onLongPress(KEY1, NULL);
	btn_onOnePress(KEY2, to_ship);
	btn_onLongPress(KEY2, skim_exit);

	fx_start(skim_frame, FRAME_MS);
}
