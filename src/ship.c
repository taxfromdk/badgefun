/* Ship: fly a spaceship through the endless Menger sponge of sponge.c.
 *
 * Space is filled with unit cubes, each with the square tunnels of a Menger
 * sponge cut through it at three sizes (1/3, 1/9 and 1/27 of the cube). The
 * large tunnels form a grid that meets in the middle of every cube. The ship
 * flies along them by itself, weaving inside the tunnel at a speed that rises
 * and falls, and at about two crossings in three it banks into a side tunnel
 * - left, right, up or down - on a rounded curve. All the while the view
 * turns steadily about the direction of flight, once in 5 s.
 *
 * The ship has a weak headlamp. At random moments (and whenever KEY1 is
 * tapped) it shoots a pair of lights, one from each side and angled a little
 * outwards: bright points that race down the tunnel lighting the walls
 * around them and bounce off the walls they hit, until they have hit four or
 * burn out.
 *
 *   KEY1 short : shoot a light
 *   KEY2 short : switch to Sponge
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
#define SPEED         25                   /* 1/65536 cube per tick: 0.6 cubes/s */
#define SPIN_TICKS    8000                 /* the view turns about the nose once in 5 s */
#define TURN_R        18350                /* radius of a turn: 0.28 cube    */
#define LEAD          13107                /* the view starts turning 0.2 cube early */
#define EV_LEN        (2 * LEAD + (TURN_R * 201) / 128)    /* lead + quarter circle + lead */
#define SHOT_SPEED    100                  /* 2.4 cubes/s                    */
#define SHOT_TICKS    3600                 /* a shot lives 2.25 s at most    */
#define SHOT_BOUNCES  3                    /* ... or until its fourth wall   */
#define SHOT_FADE     480                  /* ... and dies out in 0.3 s      */

void return_to_menu(void);

static uint32_t last_clock;
static uint32_t ph[4];

/* the ship's course */
static int      node[3];                   /* cube we last passed the middle of */
static int      F[3], U[3], R[3];          /* heading, up, right: unit axes  */
static int      N[3];                      /* heading after the turn         */
static int      along;                     /* distance past the node, 65536 = cube */
static int      turning;
static uint32_t theta;                     /* how far round the curve, 16384 = done */
static int      decided, will_turn;        /* about the crossing ahead       */
/* the turn as the view sees it: from LEAD before the curve to LEAD after */
static int      ev_active, ev_p;           /* ev_p: distance since it began  */
static int      ev_F[3], ev_U[3], ev_R[3], ev_N[3];   /* axes when it began  */

static uint32_t wv[4];                     /* the weave: quicker waves       */
static int      speed_now = SPEED;
static uint32_t spin;

/* the shots: fired in pairs, up to two pairs in the air */
#define SHOTS 4
static struct {
	uint32_t pos[3];
	int      dir[3];                       /* Q10 */
	int      speed;                        /* 1/65536 cube per tick          */
	int      age;                          /* ticks; < 0: none               */
	int      dying;                        /* ticks since it began to die    */
	int      bounces;
	int      power;
} shots[SHOTS];
static int      next_shot = 800;
static int      pair_wait, pair_speed, pair_lift, pair_side;   /* the pair being fired */
static volatile uint8_t fire_request;

/* Coming up to a crossing: carry on, or turn into a side tunnel? */
static void choose_turn(void)
{
	static uint8_t just_turned;
	int r = (rand() >> 4) % 6;                         /* a die: */
	decided = 1;
	will_turn = 0;
	if (just_turned || r < 4) {                        /* 1 to 4: straight on - and always after a turn */
		just_turned = 0;
		return;
	}
	just_turned = 1;
	const int *side = r < 5 ? R : U;                   /* 5: left or right; 6: up or down */
	int sign = (rand() & 1) ? 1 : -1;
	for (int i = 0; i < 3; i++) {
		N[i] = sign * side[i];
		ev_F[i] = F[i]; ev_U[i] = U[i]; ev_R[i] = R[i]; ev_N[i] = N[i];
	}
	will_turn = 1;
	ev_active = 1;                                     /* the nose starts to come round */
	ev_p = 0;
}

/* Move the ship ds along its course: straight down the middle of a tunnel,
 * and round a quarter circle of radius TURN_R at a crossing where it turns.
 * The view turns over a longer stretch than the curve itself - it starts
 * LEAD before the curve and ends LEAD after it - so the nose swings into a
 * turn early and gently instead of snapping round. */
static void fly(int ds)
{
	if (ev_active) {
		ev_p += ds;
		if (ev_p >= EV_LEN) ev_active = 0;
	}
	if (!turning) {
		along += ds;
		if (!decided && along >= 65536 - TURN_R - LEAD)
			choose_turn();
		if (along >= 65536 - TURN_R) {
			if (will_turn) {
				turning = 1;
				theta = 0;
			} else {                                   /* through the crossing */
				for (int i = 0; i < 3; i++) node[i] += F[i];
				along -= 65536;
				decided = 0;
			}
		}
	} else {
		theta += (uint32_t)((ds * 10430) / TURN_R);    /* ds / TURN_R, as an angle */
		if (theta >= 16384) {                          /* round the corner */
			/* The axis that pointed along the new heading now points
			 * against the old one (and the other way round). */
			int su = U[0] * N[0] + U[1] * N[1] + U[2] * N[2];
			int sr = R[0] * N[0] + R[1] * N[1] + R[2] * N[2];
			for (int i = 0; i < 3; i++) {
				node[i] += F[i];
				if (su) U[i] = -su * F[i];
				if (sr) R[i] = -sr * F[i];
			}
			for (int i = 0; i < 3; i++) F[i] = N[i];
			turning = 0;
			will_turn = 0;
			decided = 0;
			along = TURN_R;
		}
	}
}

static void ship_frame(void)
{
	uint32_t now = TMOS_GetSystemClock();
	uint32_t dt = now - last_clock;
	last_clock = now;
	if (dt > 320) dt = 320;
	static const uint16_t wave_ticks[4] = { 13280, 8160, 20960, 10720 };   /* 8.3, 5.1, 13.1, 6.7 s */
	for (int k = 0; k < 4; k++)
		ph[k] += (dt << 16) / wave_ticks[k];
	static const uint16_t weave_ticks[4] = { 4640, 7520, 5920, 9440 };     /* 2.9, 4.7, 3.7, 5.9 s */
	for (int k = 0; k < 4; k++)
		wv[k] += (dt << 16) / weave_ticks[k];
	/* the speed rises and falls: 0.35 to 0.85 cubes a second */
	speed_now = SPEED + ((7 * isin16(ph[1]) + 4 * isin16(wv[3])) >> 10);
	/* ... and it eases off through a turn (to 65% in the middle) */
	int evq = ev_active ? (ev_p * 1024) / EV_LEN : 0;          /* 0..1024 through the turn */
	int ds = (int)dt * speed_now;
	if (ev_active) ds -= (ds * ((358 * isin16((uint32_t)evq * 32)) >> 10)) >> 10;

	fly(ds);

	struct sponge_view vw;
	memset(&vw, 0, sizeof(vw));

	/* where the ship is */
	int c = 1024, sn = 0;
	if (turning) { sn = isin16(theta); c = isin16(theta + 16384); }
	for (int i = 0; i < 3; i++) {
		int centre = (node[i] << 16) + 32768;
		if (turning)
			vw.pos[i] = (uint32_t)(centre + F[i] * 65536
					+ F[i] * (((TURN_R * sn) >> 10) - TURN_R)
					+ N[i] * (TURN_R - ((TURN_R * c) >> 10)));
		else
			vw.pos[i] = (uint32_t)(centre + F[i] * along);
	}

	/* where its nose points: along the tunnel, or part of the way round to
	 * the side tunnel, easing in and out */
	int fwd[3], up[3], right[3], bank = 0;
	if (ev_active) {
		evq = (ev_p * 1024) / EV_LEN;
		if (evq > 1024) evq = 1024;
		uint32_t tv = (uint32_t)((evq * evq * (3 * 1024 - 2 * evq)) >> 16);   /* 0..16384, smooth */
		int vs = isin16(tv), vc = isin16(tv + 16384);
		int su = ev_U[0] * ev_N[0] + ev_U[1] * ev_N[1] + ev_U[2] * ev_N[2];
		int sr = ev_R[0] * ev_N[0] + ev_R[1] * ev_N[1] + ev_R[2] * ev_N[2];
		for (int i = 0; i < 3; i++) {
			fwd[i]   = vc * ev_F[i] + vs * ev_N[i];
			up[i]    = su ? su * (vc * ev_N[i] - vs * ev_F[i]) : ev_U[i] * 1024;
			right[i] = sr ? sr * (vc * ev_N[i] - vs * ev_F[i]) : ev_R[i] * 1024;
		}
		bank = (sr * 3600 * isin16(2 * tv)) >> 10;             /* lean into the curve */
	} else {
		for (int i = 0; i < 3; i++) {
			fwd[i] = F[i] * 1024; up[i] = U[i] * 1024; right[i] = R[i] * 1024;
		}
	}

	/* The ship weaves from side to side and up and down inside the tunnel
	 * (which is 1/3 cube wide; the weave stays within 0.07 of the middle).
	 * Its nose follows the weave, it leans into each swerve, and the pilot
	 * glances around on top of that. */
	int off_r = (2900 * isin16(wv[0]) + 1700 * isin16(wv[1])) >> 10;       /* 1/65536 cube */
	int off_u = (2400 * isin16(wv[2]) + 1500 * isin16(wv[3])) >> 10;
	int look_r = (164 * isin16(wv[0] + 16384) + 59 * isin16(wv[1] + 16384)
	            + 100 * isin16(ph[2]) + 60 * isin16(ph[3])) >> 10;         /* Q10 */
	int look_u = (106 * isin16(wv[2] + 16384) + 42 * isin16(wv[3] + 16384)
	            + 60 * isin16(ph[0]) + 40 * isin16(ph[1])) >> 10;
	spin += (dt << 16) / SPIN_TICKS;       /* the steady turn about the nose */
	uint32_t roll = spin + (uint32_t)(bank + ((2600 * isin16(wv[0]) + 1500 * isin16(wv[1])
	            + 1200 * isin16(ph[3])) >> 10));
	int sr = isin16(roll), cr = isin16(roll + 16384);
	for (int i = 0; i < 3; i++) {
		vw.pos[i]  += (uint32_t)((right[i] * off_r + up[i] * off_u) >> 10);
		vw.fwd[i]   = fwd[i] + ((right[i] * look_r + up[i] * look_u) >> 10);
		vw.right[i] = (cr * right[i] + sr * up[i]) >> 10;
		vw.up[i]    = (cr * up[i] - sr * right[i]) >> 10;
	}

	/* Shooting, at random: often a single shot after anything up to six
	 * seconds, sometimes a second one right behind the first. Each shot
	 * leaves a little off the nose and at its own speed. */
	next_shot -= (int)dt;
	int launch = 0;
	if (next_shot <= 0 || fire_request) {
		/* A pair: one from each side of the ship, the second a moment
		 * after the first, angled about 8 degrees outwards from the nose,
		 * both at the same speed. */
		int nfree = 0;
		for (int k = 0; k < SHOTS; k++)
			if (shots[k].age < 0) nfree++;
		if (nfree >= 2 && !pair_wait) {
			pair_speed = 140 + rand() % 140;           /* 3.4 to 6.8 cubes/s */
			pair_lift = rand() % 81 - 40;              /* a little up or down, Q10 */
			pair_side = (rand() & 1) ? 1 : -1;         /* which side goes first */
			launch = 1;
			pair_wait = 130 + rand() % 130;            /* the other 80 to 160 ms later */
		}
		fire_request = 0;
		int r = rand() % 100;
		next_shot = r < 45 ? 400 + rand() % 600        /* 0.25 to 0.6 s */
		          : r < 90 ? 1000 + rand() % 1400      /* 0.6 to 1.5 s  */
		          :          2400 + rand() % 2400;     /* 1.5 to 3 s    */
	}
	if (pair_wait && !launch) {
		pair_wait -= (int)dt;
		if (pair_wait <= 0) { pair_wait = 0; pair_side = -pair_side; launch = 1; }
	}
	if (launch) {
		for (int k = 0; k < SHOTS; k++) {
			if (shots[k].age >= 0) continue;
			for (int i = 0; i < 3; i++) {
				shots[k].pos[i] = vw.pos[i] + (uint32_t)((pair_side * vw.right[i] * 1300) >> 10);
				shots[k].dir[i] = vw.fwd[i]
					+ ((pair_side * vw.right[i] * 145 + vw.up[i] * pair_lift) >> 10);
			}
			shots[k].speed = pair_speed;
			shots[k].age = 0; shots[k].dying = 0; shots[k].bounces = 0;
			break;
		}
	}
	sponge_finite = 0;
	for (int k = 0; k < SHOTS; k++) {
		shots[k].power = 0;
		if (shots[k].age < 0) continue;
		shots[k].age += (int)dt;
		if (!shots[k].dying) {
			/* Move in steps of at most 1/32 cube, so that a fast shot
			 * cannot jump through a thin wall between two frames. */
			uint32_t *q = shots[k].pos;
			int dist = (int)dt * shots[k].speed;
			int parts = dist / 2048 + 1;
			for (int part = 0; part < parts && !shots[k].dying; part++) {
				int step[3];
				for (int i = 0; i < 3; i++) {
					step[i] = (shots[k].dir[i] * (dist / parts)) >> 10;
					q[i] += (uint32_t)step[i];
				}
				if (sponge_dist(q[0], q[1], q[2]) >= 600) continue;
				/* Hit a wall: bounce. Walls are square to the axes, so
				 * the shot turns back along the axis the wall faces
				 * (the one the distance changes fastest along). */
				int g[3];
				g[0] = abs(sponge_dist(q[0] + 400, q[1], q[2]) - sponge_dist(q[0] - 400, q[1], q[2]));
				g[1] = abs(sponge_dist(q[0], q[1] + 400, q[2]) - sponge_dist(q[0], q[1] - 400, q[2]));
				g[2] = abs(sponge_dist(q[0], q[1], q[2] + 400) - sponge_dist(q[0], q[1], q[2] - 400));
				int face = g[0] >= g[1] ? (g[0] >= g[2] ? 0 : 2) : (g[1] >= g[2] ? 1 : 2);
				for (int i = 0; i < 3; i++) q[i] -= (uint32_t)step[i];
				shots[k].dir[face] = -shots[k].dir[face];
				if (++shots[k].bounces > SHOT_BOUNCES) shots[k].dying = 1;
			}
			if (shots[k].age > SHOT_TICKS) shots[k].dying = 1;     /* burnt out */
		} else {
			shots[k].dying += (int)dt;
		}
		shots[k].power = 256;
		if (shots[k].dying) shots[k].power = 256 - (shots[k].dying * 256) / SHOT_FADE;
		if (shots[k].power <= 0) { shots[k].power = 0; shots[k].age = -1; }
	}

	/* the lights: the weak headlamp at the ship, and the shots */
	for (int i = 0; i < 3; i++) vw.light[0].pos[i] = vw.pos[i];
	vw.light[0].power = 190; vw.light[0].reach2 = 110000; vw.light[0].ambient = 20;
	for (int k = 0; k < SHOTS; k++) {
		for (int i = 0; i < 3; i++) vw.light[1 + k].pos[i] = shots[k].pos[i];
		vw.light[1 + k].power = shots[k].power; vw.light[1 + k].reach2 = 50000;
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
static void to_sponge(void) { fx_stop(); sponge_start(); }
static void ship_exit(void)
{
	fx_stop();
	gray_off();
	return_to_menu();
}

void ship_start(void)
{
	static uint8_t started;                /* later starts pick up where it was */
	if (!started) {
		started = 1;
		memset(node, 0, sizeof(node));
		memset(F, 0, sizeof(F)); memset(U, 0, sizeof(U)); memset(R, 0, sizeof(R));
		F[2] = 1; U[1] = 1; R[0] = 1;
		along = 0; turning = 0; decided = 0; will_turn = 0; ev_active = 0;
		for (int k = 0; k < SHOTS; k++) shots[k].age = -1;
	}
	last_clock = TMOS_GetSystemClock();
	gray_on();
	ship_frame();

	btn_onOnePress(KEY1, on_fire);
	btn_onLongPress(KEY1, NULL);
	btn_onOnePress(KEY2, to_sponge);
	btn_onLongPress(KEY2, ship_exit);

	fx_start(ship_frame, FRAME_MS);
}
