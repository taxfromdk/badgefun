/* Rocket: a firework, seen by a camera that follows it up.
 *
 * A flat ground with nothing on it but a grid of lines, and a rocket
 * standing on it, somewhere within 7 units of the middle - one time in
 * three, two of them, one time in ten, three, at least 6 units apart, the
 * later ones doing all that the first does 50 to 1500 ms later. Each:
 *   0.0 s  the rocket stands there, hardly to be seen
 *   0.5 s  the fuse is lit: a flickering glow at its foot
 *   1.5 s  it goes up, bright, faster and faster (28 units/s/s), leaving
 *          glows behind in the air that fade within a second - not
 *          straight up but leaning up to 25 degrees, any way
 *   3.0 s  it bursts into parts, flying apart and falling. How that goes
 *          is drawn for each rocket within a budget of 80 parts at the
 *          end (the rockets share it, not evenly): it may burst once,
 *          into up to 80, or its parts may burst
 *          again 0.4 to 1.2 seconds later, and theirs again, up to
 *          four bursts deep - then every burst is into two to four, and
 *          the last into what the budget leaves. One part in ten is a
 *          dud and fades away where it should have burst. The parts of
 *          one burst in three glimmer: dim, with sparks. The parts of
 *          the last burst fade away in 1 to 2.2 seconds. Those times are
 *          drawn for each burst of a rocket, and each part keeps to its
 *          burst's time within 15 %. Every burst lights up the whole
 *          picture for a sixth of a second: the rocket's own fully, those
 *          of its parts together half as much, and so on.
 * Half a second after the last of them has gone dark - 4.4 to 11.5 seconds
 * after the start, as it turns out - the next rocket stands ready. The camera stands 18 units
 * from the middle, 3 above the ground, walking slowly round one way or the other, and looks at
 * it: it follows it up with a little lag, and backs away as the parts
 * spread. It is held in the hand: it sways and trembles by a degree
 * each way. In the sky are a few stars.
 *
 * Units: one grid square is 4 units; positions are in 1/64 unit, time in
 * ticks of 1/1600 s. Nothing is moved step by step and nothing is kept
 * about the parts (there can be 256 of them): where a part is follows from
 * when and how it and its forebears set off, and those follow from one
 * number drawn for the rocket, so every frame goes through the whole
 * family again. The picture is put together in a buffer of one byte of
 * light per LED, in memory borrowed from Life (as Fluid does).
 *
 * KEY1 short: another rocket     KEY2 short: on to Link     KEY2 long: the menu
 */
#include "life.h"

#include <stdlib.h>
#include <string.h>

#include "CH58x_common.h"
#include "CH58xBLE_LIB.h"
#include "button.h"
#include "leddrv.h"

#define FRAME_MS   2
#define ONE        64                      /* a unit */
#define T_LIT      800                     /* ticks: the fuse is lit        */
#define T_GO       (T_LIT + 1600)          /* it leaves the ground          */
#define T_BANG     (T_GO + 2400)           /* it bursts                     */
#define ACCEL      (28 * ONE)              /* of the rocket, per s per s    */
#define GRAVITY    (9 * ONE)
#define ROCKETS    3
#define GLOWS      30                      /* behind each rocket */
#define STARS      36
#define BUDGET     80                      /* parts at the end, at the most, of all rockets together */
#define FLASH_T    280                     /* ticks: a burst lights up everything for so long, fading */
#define GLIMMER    3                       /* the parts of one burst in so many glimmer */
#define DUD        10                      /* one part in so many does not burst though it should */
#define GLOW_EVERY ((T_BANG - T_GO) / GLOWS)
#define GLOW_LIFE  1600
#define FOCAL      20                      /* pixels: the panel sees 95 degrees across, 31 up and down */
#define CAM_NEAR   (18 * ONE)
#define CAM_FAR    (40 * ONE)
#define CAM_HIGH   (3 * ONE)
#define FAR        (56 * ONE)              /* the grid fades out by here    */
#define GRID_LIGHT 28                      /* of 255                        */

void return_to_menu(void);

struct rocket {
	uint32_t seed;                         /* all that is random about its parts */
	uint16_t delay;                        /* its fuse is lit so long after the first one's, ticks */
	int16_t  base[2];                      /* where it stands */
	int16_t  lean[3];                      /* the way it flies, length 1024 */
	uint8_t  depth;                        /* how many bursts deep it goes, 1..4 */
	uint8_t  fan[4];                       /* into how many, at each of those bursts */
	uint16_t burn[4];                      /* how long the parts of each burst last, ticks: till they burst, or (the last) are dark */
};
/* All of it is in memory borrowed from Life: the badge has next to no RAM
 * of its own left. */
struct mem {
	uint8_t     light[LED_ROWS][LED_COLS];
	int8_t      sky[STARS][3];             /* where the stars are: directions, length 127 */
	struct rocket rk[ROCKETS];
	int32_t     aim[3];                    /* what the camera looks at: it lags */
	int32_t     cam[3], fwd[3], right[3], up[3];   /* the camera: where it is, and its three directions (Q10) */
	int         mid[3];                    /* the parts seen in this frame: their places added up */
};
static struct mem *m;
#define rk    (m->rk)
#define aim   (m->aim)
#define cam   (m->cam)
#define fwd   (m->fwd)
#define right (m->right)
#define up    (m->up)
#define mid   (m->mid)
_Static_assert(sizeof(struct mem) <= 1024, "Life lends 1024 bytes");

static uint32_t began, last_clock;
static uint32_t azimuth;                   /* where the camera stands, 65536 a turn, with 8 more bits */
static int32_t  spin;                      /* which way round the camera walks and how fast: -1000..1000 */
static int32_t  cam_far;                   /* how far the camera stands off: it lags */
static struct rocket *r;                   /* the one being dealt with */
static int      flash;                     /* light added everywhere in this frame, from the bursts just gone off */
static uint8_t  rockets;                   /* how many there are this time: 1, 2 one time in three, 3 one time in ten */
static uint32_t all_over;                  /* when the last part is dark, ticks from the start */
static int      mid_n;                     /* the parts seen in this frame: their number */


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

/* How far the rocket has flown at time t (it stands until T_GO), and where that is. */
static int rocket_way(uint32_t t)
{
	if (t <= T_GO) return 0;
	int s = (int)(t - T_GO) * 1024 / 1600;                 /* seconds, Q10 */
	return (((s * s) >> 10) * (ACCEL / 2)) >> 10;
}

static void rocket_at(uint32_t t, int p[3])
{
	int way = rocket_way(t);
	for (int i = 0; i < 3; i++) p[i] = (r->lean[i] * way) >> 10;
	p[0] += r->base[0]; p[1] += r->base[1];
	p[2] += ONE;
}

/* Something random, the same every time for the same h. */
static uint32_t mix(uint32_t h, uint32_t salt)
{
	h = (h ^ salt * 0x9e3779b9u) * 0x85ebca6bu;
	return h ^ h >> 15;
}

/* A direction that follows from h, length 1024. */
static void way_of(uint32_t h, int d[3])
{
	for (;;) {
		for (int i = 0; i < 3; i++) {
			h = h * 1664525u + 1013904223u;
			d[i] = (int)(h >> 21) - 1024;
		}
		uint32_t l2 = (uint32_t)(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
		if (l2 > 1024 * 1024 || l2 < 64 * 64) continue;
		int l = (int)isqrt(l2);
		for (int i = 0; i < 3; i++) d[i] = d[i] * 1024 / l;
		return;
	}
}

/* Add light at a point of the panel given in 1/16 LED, shared out over the
 * four LEDs around it. */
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

/* A light in the world: where on the panel? With a halo if it is a strong one. */
static void star(const int p[3], int light, int halo)
{
	int v[3] = { p[0] - cam[0], p[1] - cam[1], p[2] - cam[2] };
	int depth = (v[0] * fwd[0] + v[1] * fwd[1] + v[2] * fwd[2]) >> 10;
	if (depth < ONE / 2 || light <= 0) return;
	int sx = (v[0] * right[0] + v[1] * right[1] + v[2] * right[2]) >> 10;
	int sy = (v[0] * up[0] + v[1] * up[1] + v[2] * up[2]) >> 10;
	int x16 = (LED_COLS - 1) * 8 + sx * (FOCAL * 16) / depth;
	int y16 = (LED_ROWS - 1) * 8 - sy * (FOCAL * 16) / depth;
	if (x16 < -32 || x16 > LED_COLS * 16 + 32 || y16 < -32 || y16 > LED_ROWS * 16 + 32) return;
	spot(x16, y16, light);
	if (halo) {
		spot(x16 - 16, y16, halo); spot(x16 + 16, y16, halo);
		spot(x16, y16 - 16, halo); spot(x16, y16 + 16, halo);
	}
}

/* The lines on the ground: for every LED, where its line of sight meets
 * the ground and how near a line of the grid that is. */
static void ground(void)
{
	for (int py = 0; py < LED_ROWS; py++) {
		int sy = (LED_ROWS - 1) - 2 * py;                  /* twice the row above the middle */
		int by[3];
		for (int i = 0; i < 3; i++) by[i] = 2 * fwd[i] * FOCAL + up[i] * sy;
		for (int px = 0; px < LED_COLS; px++) {
			int sx = 2 * px - (LED_COLS - 1);
			int dz = by[2] + right[2] * sx;                    /* twice the sight line's fall */
			if (dz > -16) continue;                            /* looking at the sky */
			int t = (cam[2] << 11) / -dz;                      /* to the ground: the width of an LED there, 1/64 unit */
			if (t >= FAR) continue;
			int gx = cam[0] + (((by[0] + right[0] * sx) * t) >> 11);
			int gy = cam[1] + (((by[1] + right[1] * sx) * t) >> 11);
			int ax = gx & (4 * ONE - 1), ay = gy & (4 * ONE - 1);      /* place within a square */
			if (ax > 2 * ONE) ax = 4 * ONE - ax;
			if (ay > 2 * ONE) ay = 4 * ONE - ay;
			if (ay < ax) ax = ay;                              /* the nearer of the two lines */
			int reach = t / 2 + 6;                             /* how near a line's middle still touches the LED */
			if (ax >= reach) continue;
			/* a line 0.2 units wide: seen whole close by, as its share of an LED far off, never less than a quarter */
			int cover = t <= 12 ? 256 : (12 + t / 4) * 256 / t;
			int light = (GRID_LIGHT * cover * ((FAR - t) * 256 / FAR)) >> 16;
			int part = (reach - ax) * 256 / t;                 /* all of the line, or what of it is in the LED */
			m->light[py][px] = (uint8_t)(part >= 256 ? light : (light * part) >> 8);
		}
	}
}

/* The stars: lights endlessly far off, each in its own direction. */
static void sky(void)
{
	for (int i = 0; i < STARS; i++) {
		const int8_t *d = m->sky[i];
		int depth = d[0] * fwd[0] + d[1] * fwd[1] + d[2] * fwd[2];     /* (127 * 1024 straight ahead) */
		if (depth < 127 * 600) continue;
		int sx = d[0] * right[0] + d[1] * right[1] + d[2] * right[2];
		int sy = d[0] * up[0] + d[1] * up[1] + d[2] * up[2];
		depth >>= 8; 
		int x16 = (LED_COLS - 1) * 8 + (sx >> 8) * (FOCAL * 16) / depth;
		int y16 = (LED_ROWS - 1) * 8 - (sy >> 8) * (FOCAL * 16) / depth;
		if (x16 < 0 || x16 >= (LED_COLS - 1) * 16 || y16 < 0 || y16 >= (LED_ROWS - 1) * 16) continue;
		spot(x16, y16, 14 + (int)(mix((uint32_t)i, 7) % 40));          /* some brighter than others */
	}
}

/* Something that wanders between -1024 and 1024, smoothly: a new aim every
 * `period` ticks. */
static int wander(uint32_t t, uint32_t period, uint32_t salt)
{
	uint32_t i = t / period;
	int f = (int)(t % period * 1024 / period);
	int a = (int)(mix(i, salt) & 2047) - 1024, b = (int)(mix(i + 1, salt) & 2047) - 1024;
	f = (f * f * (3 * 1024 - 2 * f)) >> 20;                /* eased */
	return a + (((b - a) * f) >> 10);
}

/* A burst lights up the whole picture: the rocket's own bursting (g = 0)
 * fully, the bursts of its parts (g = 1) half as much taken together, and
 * so on, halving every time. `flash` is in 1/16 of a level. */
static void flash_of(int g, uint32_t age)
{
	if (age >= FLASH_T) return;
	int left = (int)(FLASH_T - age) * 256 / FLASH_T;
	int share = (255 * 16) >> g;                           /* of all the bursts of this round together */
	for (int i = 0; i < g; i++) share /= r->fan[i];        /* of this one */
	flash += (share * left * left) >> 16;
}

/* Is all of a ball round c out of the picture? (With something to spare:
 * the lights have halos, and the camera's directions are not quite square
 * to each other when it sways.) */
static int unseen(const int c[3], int radius)
{
	int v[3] = { c[0] - cam[0], c[1] - cam[1], c[2] - cam[2] };
	int depth = (v[0] * fwd[0] + v[1] * fwd[1] + v[2] * fwd[2]) >> 10;
	if (depth + radius < ONE / 2) return 1;                /* behind */
	if (depth < 0) depth = 0;
	int sx = (v[0] * right[0] + v[1] * right[1] + v[2] * right[2]) >> 10;
	int sy = (v[0] * up[0] + v[1] * up[1] + v[2] * up[2]) >> 10;
	if (sx < 0) sx = -sx;
	if (sy < 0) sy = -sy;
	return sx > depth * (LED_COLS / 2 + 2) / FOCAL + radius * 2 + ONE
	    || sy > depth * (LED_ROWS / 2 + 2) / FOCAL + radius * 3 / 2 + ONE;
}

/* Where something is that set off from p at speed v, s seconds (Q10) later. */
static void thrown(const int p[3], const int v[3], int s, int q[3])
{
	for (int i = 0; i < 3; i++) q[i] = p[i] + ((v[i] * s) >> 10);
	q[2] -= (((s * s) >> 10) * (GRAVITY / 2)) >> 10;
}

/* A part and all that comes of it when none of it is in the picture: only
 * when they burst matters, for the flashes - not where they are. */
static void unseen_part(uint32_t born, uint32_t h, int more, uint32_t t)
{
	if (!more || mix(h, 3) % DUD == 0) return;             /* (as in part()) */
	uint32_t ends = born + (r->burn[r->depth - 1 - more] * (870 + mix(h, 1) % 309) >> 10);
	if (t < ends) return;
	flash_of(r->depth - more, t - ends);
	for (int c = 0, n = r->fan[r->depth - more]; c < n; c++)
		unseen_part(ends, mix(h, 16 + (uint32_t)c), more - 1, t);
}

/* One part and all that comes of it. It set off at `born` from p at speed
 * v; h is what is random about it; `more` bursts are still to come (0: it
 * is one of the last, and fades away). With draw = 0 nothing is shown and
 * t is ignored: the whole family is gone through to find when the last
 * part goes dark (all_over). */
static void part(const int p[3], const int v[3], uint32_t born, uint32_t h, int more, uint32_t t, int draw, int glimmer)
{
	int gen = r->depth - 1 - more;                            /* of which burst is it? */
	if (more && mix(h, 3) % DUD == 0) {                    /* a dud: it just fades away, as the last ones do */
		more = 0;
		gen = r->depth - 1;
	}
	uint32_t life = r->burn[gen] * (870 + mix(h, 1) % 309) >> 10;         /* as its fellows, 15 % more or less */
	uint32_t ends = born + life;                           /* it bursts, or is dark */
	if (!draw && !more) {
		if (ends + r->delay > all_over) all_over = ends + r->delay;
		return;
	}
	uint32_t at = draw && t < ends ? t : ends;             /* where is it now - or was, at the end */
	int s = (int)(at - born) * 1024 / 1600;                /* seconds, Q10 */
	int q[3];
	thrown(p, v, s, q);

	if (draw && t < ends) {                                /* there it is */
		int age = (int)(t - born), light = 200;
		if (!more) {
			int left = (int)((life - (uint32_t)age) * 256 / life);
			light = (220 * left * left) >> 16;
		}
		if (age < 160) light = 255;                        /* the bursting itself */
		if (glimmer && age >= 160)                         /* dim, with a spark now and then: anew every 25th of a second */
			light = mix(h, 1000 + t / 64) % 4 ? light / 5 : 255;
		else
			light = light * (192 + rand() % 64) >> 8;      /* they glitter */
		if (q[2] >= 0)
			star(q, light, age < 160 ? 100 : light / 6);
		for (int i = 0; i < 3; i++) mid[i] += q[i];
		mid_n++;
		return;
	}
	if (!more)
		return;                                            /* dark */
	/* it has burst, each part its own way */
	int n = r->fan[r->depth - more];
	int v0[3] = { v[0], v[1], v[2] - ((GRAVITY * s) >> 10) };  /* what it had fallen to by then */
	if (draw) {
		/* Whatever came of it is no further from where it would be itself
		 * by now than 6 units a second for every burst since: if all of
		 * that is out of the picture, only its flashes are left to find. */
		int since = (int)(t - ends) * 1024 / 1600, c[3];
		flash_of(r->depth - more, t - ends);
		thrown(q, v0, since, c);
		if (unseen(c, (6 * ONE * more * since) >> 10)) {
			for (int k = 0; k < n; k++)
				unseen_part(ends, mix(h, 16 + (uint32_t)k), more - 1, t);
			return;
		}
	}
	for (int c = 0; c < n; c++) {
		uint32_t hc = mix(h, 16 + (uint32_t)c);
		int d[3], w[3];
		way_of(hc, d);
		for (int i = 0; i < 3; i++) w[i] = v0[i] + ((d[i] * 6 * ONE) >> 10);
		part(q, w, ends, hc, more - 1, t, draw, mix(h, 5) % GLIMMER == 0);    /* (all of one burst alike) */
	}
}

/* The rocket's own bursting, at T_BANG. */
static void parts(uint32_t t, int draw)
{
	int p[3], v[3];
	rocket_at(T_BANG, p);
	int speed = ACCEL * (T_BANG - T_GO) / 1600 / 4;        /* a quarter of the rocket's own speed is kept */
	int n = r->fan[0];
	int v0[3];
	for (int i = 0; i < 3; i++) v0[i] = (r->lean[i] * speed) >> 10;
	if (draw) {                                            /* as in part(): is any of it in the picture? */
		int since = (int)(t - T_BANG) * 1024 / 1600, c[3];
		flash_of(0, t - T_BANG);
		thrown(p, v0, since, c);
		if (unseen(c, ((9 + 6 * (r->depth - 1)) * ONE * since) >> 10)) {
			for (int k = 0; k < n; k++)
				unseen_part(T_BANG, mix(r->seed, 16 + (uint32_t)k), r->depth - 1, t);
			return;
		}
	}
	for (int c = 0; c < n; c++) {
		uint32_t hc = mix(r->seed, 16 + (uint32_t)c);
		int d[3];
		way_of(hc, d);
		for (int i = 0; i < 3; i++) v[i] = v0[i] + ((d[i] * 9 * ONE) >> 10);
		part(p, v, T_BANG, hc, r->depth - 1, t, draw, mix(r->seed, 5) % GLIMMER == 0);
	}
}

/* Load the rocket r with at most `budget` parts at the end, and say how
 * many it can come to. It goes one to four bursts deep: all but the last
 * burst are into two to four, the last into what is left of the budget,
 * or down to six tenths of that. So a rocket that bursts only once does
 * so into many, one that bursts four times ends in twos and threes. */
static int load(int budget)
{
	int all = 1;
	r->seed = (uint32_t)rand() * 2654435761u + began;
	r->depth = (uint8_t)(1 + rand() % 4);
	while (r->depth > 1 && (budget >> (r->depth - 1)) < 2)
		r->depth--;                                        /* not enough for so many bursts */
	for (int i = 0, left = budget; i < r->depth; i++) {
		int after = r->depth - 1 - i, n;
		if (after) {
			int most = left >> after;                      /* leaving two each for those to come */
			if (most > 4) most = 4;
			n = 2 + rand() % (most - 1);
		} else {
			n = left * (60 + rand() % 41) / 100;
			if (n < 2) n = 2;
		}
		r->fan[i] = (uint8_t)n;
		left /= n;
		all *= n;
		r->burn[i] = (uint16_t)(after ? 640 + rand() % 1281        /* 0.4 to 1.2 s to the next burst */
		                              : 1600 + rand() % 1921);      /* 1 to 2.2 s of fading */
	}
	int l[2];
	do {                                                   /* up, leaning as much as 25 degrees any way */
		l[0] = rand() % 961 - 480;
		l[1] = rand() % 961 - 480;
	} while (l[0] * l[0] + l[1] * l[1] > 480 * 480);
	int len = (int)isqrt((uint32_t)(l[0] * l[0] + l[1] * l[1] + 1024 * 1024));
	r->lean[0] = (int16_t)(l[0] * 1024 / len);
	r->lean[1] = (int16_t)(l[1] * 1024 / len);
	r->lean[2] = (int16_t)(1024 * 1024 / len);
	return all;
}

static void launch(void)
{
	began = TMOS_GetSystemClock();
	azimuth += (uint32_t)(rand() % 65536) << 8;            /* seen from another side every time */
	spin = rand() % 2001 - 1000;                           /* either way round, at up to a turn in 40 s */
	cam_far = CAM_NEAR;
	mid_n = 0;
	all_over = 0;
	memset(rk, 0, sizeof(rk));
	int die = rand() % 100;
	rockets = die < 10 ? 3 : die < 43 ? 2 : 1;             /* three one time in ten, two one time in three */
	/* They share the budget: each but the last gets its even share of what
	 * is left, or as little as six tenths or as much as fourteen tenths of
	 * that; the last gets what the others have not used. */
	int used = 0;
	for (int k = 0; k < rockets; k++) {
		r = &rk[k];
		int left = BUDGET - used, later = rockets - 1 - k;
		used += load(later ? left * (60 + rand() % 81) / 100 / (later + 1) : left);
		/* It stands anywhere within 7 units of the middle, which the camera
		 * walks round, at least 6 from the others; those after the first
		 * are lit 50 to 1500 ms later. */
		for (;;) {
			int x = rand() % (14 * ONE + 1) - 7 * ONE, y = rand() % (14 * ONE + 1) - 7 * ONE, near = 0;
			if (x * x + y * y > 49 * ONE * ONE) continue;
			for (int j = 0; j < k; j++) {
				int dx = x - rk[j].base[0], dy = y - rk[j].base[1];
				if (dx * dx + dy * dy < 36 * ONE * ONE) near = 1;
			}
			if (near) continue;
			r->base[0] = (int16_t)x; r->base[1] = (int16_t)y;
			break;
		}
		if (k) r->delay = (uint16_t)(80 + rand() % 2321);
		parts(0, 0);                                       /* when will it all be over? */
	}
	all_over += 800;                                       /* and half a second of the dark sky after it */
	for (int i = 0; i < 2; i++)                            /* looking at them from the start */
		aim[i] = (rk[0].base[i] + rk[1].base[i] + rk[2].base[i]) / rockets;
	aim[2] = ONE;
}

static void rocket_frame(void)
{
	uint32_t now = TMOS_GetSystemClock();
	uint32_t dt = now - last_clock;
	last_clock = now;
	if (dt > 400) dt = 400;
	if (now - began >= all_over) launch();
	uint32_t t = now - began;
	uint32_t own[ROCKETS];                                 /* each rocket's own time */

	/* ---- the camera looks at the middle of it all: a rocket that stands
	 * counts as one, one that flies as eight, every part as one (those as
	 * the last frame showed them) ---- */
	int goal[3] = { mid[0], mid[1], mid[2] }, n = mid_n, far = CAM_NEAR;
	if (!n) goal[0] = goal[1] = goal[2] = 0;
	for (int k = 0; k < rockets; k++) {
		r = &rk[k];
		own[k] = t > r->delay ? t - r->delay : 0;
		if (own[k] < T_BANG) {
			int p[3], w = own[k] > T_GO ? 8 : 1;
			rocket_at(own[k], p);
			for (int i = 0; i < 3; i++) goal[i] += p[i] * w;
			n += w;
		}
	}
	for (int i = 0; i < 3; i++)
		goal[i] = n ? goal[i] / n : aim[i];                /* nothing left: it stays as it is */
	if (t >= T_BANG) {
		int s = (int)(t - T_BANG) * 1024 / 1600;
		if (goal[2] < 3 * ONE) goal[2] = 3 * ONE;
		far = CAM_NEAR + 7 * ONE * s / 1024;               /* backing away, 7 units a second */
		if (far > CAM_FAR) far = CAM_FAR;
	}
	/* a fifth of a second behind the rockets; calmer, a second behind, once
	 * the parts are falling */
	int k = (int)dt * 1024 / (t < T_BANG ? 320 : t < T_BANG + 800 ? 320 + (int)(t - T_BANG) * 1280 / 800 : 1600);
	if (k > 1024) k = 1024;
	for (int i = 0; i < 3; i++) aim[i] += ((goal[i] - aim[i]) * k) >> 10;
	cam_far += ((far - cam_far) * k) >> 10;
	azimuth += (uint32_t)((int32_t)(dt * (256u * 65536u / (40 * 1600))) * spin / 1000);
	cam[0] = (cam_far * isin16((azimuth >> 8) + 16384)) >> 10;
	cam[1] = (cam_far * isin16(azimuth >> 8)) >> 10;
	cam[2] = CAM_HIGH;
	int d[3] = { aim[0] - cam[0], aim[1] - cam[1], aim[2] - cam[2] };
	int len = (int)isqrt((uint32_t)(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]));
	if (len < 1) len = 1;
	for (int i = 0; i < 3; i++) fwd[i] = d[i] * 1024 / len;
	int flat = (int)isqrt((uint32_t)(fwd[0] * fwd[0] + fwd[1] * fwd[1]));
	if (flat < 1) flat = 1;
	right[0] = fwd[1] * 1024 / flat; right[1] = -fwd[0] * 1024 / flat; right[2] = 0;
	up[0] = (right[1] * fwd[2]) >> 10;
	up[1] = -(right[0] * fwd[2]) >> 10;
	up[2] = (right[0] * fwd[1] - right[1] * fwd[0]) >> 10;
	/* held in the hand: it sways a little to the side, up and down, and
	 * round its own line of sight - slowly, with a quicker tremble on top */
	int sway[3];
	static const uint8_t most[3] = { 18, 14, 20 };         /* of 1024 radians: about one degree */
	for (int i = 0; i < 3; i++)
		sway[i] = ((2 * wander(now, 2000, 40 + (uint32_t)i) + wander(now, 700, 50 + (uint32_t)i)) * most[i]) >> 11;
	for (int i = 0; i < 3; i++) {
		int f = fwd[i] + ((right[i] * sway[0] + up[i] * sway[1]) >> 10);
		int rr = right[i] - ((fwd[i] * sway[0]) >> 10) + ((up[i] * sway[2]) >> 10);
		int u = up[i] - ((fwd[i] * sway[1]) >> 10) - ((right[i] * sway[2]) >> 10);
		fwd[i] = f; right[i] = rr; up[i] = u;
	}

	/* ---- the picture ---- */
	prof(0);                                               /* (the camera and the rest so far) */
	memset(m->light, 0, sizeof(m->light));
	ground();
	sky();
	prof(1);                                               /* (the ground) */
	mid[0] = mid[1] = mid[2] = mid_n = 0;
	flash = 0;
	for (int j = 0; j < rockets; j++) {
		r = &rk[j];
		uint32_t lt = own[j];
		for (int i = 0; i < GLOWS; i++) {                      /* the glows it has left behind */
			uint32_t born = T_GO + (uint32_t)(i + 1) * GLOW_EVERY, h = mix(r->seed, 200 + (uint32_t)i);
			if (lt < born) break;
			if (lt - born >= GLOW_LIFE) continue;
			int left = (int)(GLOW_LIFE - (lt - born)) * 256 / GLOW_LIFE, p[3];
			rocket_at(born, p);
			p[0] += (int)(h & 31) - 16;                        /* not quite in a line */
			p[1] += (int)(h >> 5 & 31) - 16;
			star(p, (150 * left * left) >> 16, 0);
		}
		if (lt >= T_BANG) {
			parts(lt, 1);
			continue;
		}
		int head[3];
		rocket_at(lt, head);
		if (lt < T_GO) {
			int foot[3] = { head[0], head[1], ONE / 3 }, body[3] = { head[0], head[1], ONE * 3 / 4 };
			star(head, 10, 0);
			star(body, 10, 0);
			if (lt >= T_LIT) star(foot, 40 + rand() % 150, 0);     /* the fuse */
		} else {
			int back = ONE / 2 + rand() % ONE, flame[3];
			for (int i = 0; i < 3; i++) flame[i] = head[i] - ((r->lean[i] * back) >> 10);
			star(head, 255, 90);
			star(flame, 80 + rand() % 120, 0);
		}
	}
	if (flash) {                                           /* the bursts light up the night */
		flash >>= 4;
		if (flash > 255) flash = 255;
		for (int py = 0; py < LED_ROWS; py++)
			for (int px = 0; px < LED_COLS; px++) {
				int v = m->light[py][px] + flash;
				m->light[py][px] = (uint8_t)(v > 255 ? 255 : v);
			}
	}
	prof(2);                                               /* (the lights: glows, rockets, parts) */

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

/* How long the launch that has just begun takes, in ticks of 1/1600 s: for the reel. */
uint32_t rocket_ticks(void) { return all_over; }

static void again(void) { launch(); }
static void to_next(void) { fx_stop(); link_start(); }
static void rocket_exit(void)
{
	fx_stop();
	gray_off();
	return_to_menu();
}

void rocket_start(void)
{
	m = life_lend_grid();
	for (int i = 0; i < STARS; i++) {                      /* the same sky every time */
		int d[3];
		way_of(mix((uint32_t)i, 99), d);
		m->sky[i][0] = (int8_t)(d[0] * 127 / 1024);
		m->sky[i][1] = (int8_t)(d[1] * 127 / 1024);
		m->sky[i][2] = (int8_t)((d[2] < 0 ? -d[2] : d[2]) * 127 / 1024);       /* none below the ground */
	}
	last_clock = TMOS_GetSystemClock();
	launch();
	gray_on();
	rocket_frame();

	btn_onOnePress(KEY1, again);
	btn_onLongPress(KEY1, NULL);
	btn_onOnePress(KEY2, to_next);
	btn_onLongPress(KEY2, rocket_exit);

	fx_start(rocket_frame, FRAME_MS);
}
