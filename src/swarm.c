/* Swarm: a shooter in the classic "rows of aliens march down on you" genre,
 * with its own sprites and rules, played on a flat virtual grid seen from
 * straight above by a drifting camera.
 *
 * The playing field is 48 cells wide and 32 deep. It is shown turned on its
 * side, so the ship is on the left of the panel and the aliens march up and
 * down on the right, coming one step closer each time they reach an edge.
 * The camera follows the ship with a lag, sways, leans a little and moves
 * closer and farther; each LED takes its brightness from the cells it lies
 * between.
 *
 * The ship fires by itself. Left alone it also steers by itself (it lines up
 * with the aliens and sidesteps bombs).
 *   KEY1 short : take over: the ship glides sideways, each tap turns it round
 *                (hands back after 8 s without a tap)
 *   KEY2 short : switch to Picture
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
#define STEP_TICKS    80                   /* game step: 50 ms (ticks of 625 us) */

#define FW            48                   /* field width, cells             */
#define FH            32                   /* field depth, cells             */
#define SHIP_Y        3                    /* ship occupies depth 3..5       */
#define COLS          6                    /* aliens per row                 */
#define ROWS          3
#define PITCH_X       7                    /* alien spacing                  */
#define PITCH_Y       5
#define BOMBS         3

void return_to_menu(void);

static uint64_t field[FH];                 /* field[y] bit x: cell lit       */

static uint8_t  alive[ROWS];               /* bit c: alien in column c       */
static int      ax, ay, adir, aframe;      /* formation corner, direction    */
static int      ship, ship_dir, manual;    /* ship centre x; manual: steps left */
static int      shot_x, shot_y;            /* shot_y < 0: none               */
static int      bomb_x[BOMBS], bomb_y[BOMBS];
static int      dead;                      /* steps of blinking left         */
static uint32_t steps, last_clock, acc;
static uint32_t ph[4];                     /* slow waves for the camera      */

/* ---- sprites (own designs), rows from far to near, bit 4 = left ---------- */
static const uint8_t spr_alien[2][2][4] = {
	{ { 0x0a, 0x1f, 0x15, 0x0a }, { 0x11, 0x1f, 0x15, 0x11 } },   /* far rows  */
	{ { 0x04, 0x0e, 0x1b, 0x15 }, { 0x04, 0x0e, 0x1b, 0x0a } },   /* near row  */
};
static const uint8_t spr_ship[3] = { 0x04, 0x0e, 0x1f };

static void put(int x, int y)
{
	if (x >= 0 && x < FW && y >= 0 && y < FH)
		field[y] |= 1ull << x;
}
static void sprite(const uint8_t *rows, int h, int x0, int y0)
{
	for (int r = 0; r < h; r++)
		for (int c = 0; c < 5; c++)
			if (rows[r] & (0x10 >> c))
				put(x0 + c, y0 + h - 1 - r);
}

static void new_wave(void)
{
	for (int r = 0; r < ROWS; r++) alive[r] = (1 << COLS) - 1;
	ax = 3; ay = 17; adir = 1; aframe = 0;
	shot_y = -1;
	for (int b = 0; b < BOMBS; b++) bomb_y[b] = -1;
	dead = 0;
}

static int aliens_left(void)
{
	return __builtin_popcount(alive[0]) + __builtin_popcount(alive[1])
	     + __builtin_popcount(alive[2]);
}

/* Left-most and right-most column that still has an alien. */
static void column_span(int *lo, int *hi)
{
	int any = alive[0] | alive[1] | alive[2];
	*lo = 0; *hi = COLS - 1;
	while (*lo < COLS - 1 && !(any & (1 << *lo))) (*lo)++;
	while (*hi > 0 && !(any & (1 << *hi))) (*hi)--;
}

static void steer(void)
{
	if (manual) {
		manual--;
		ship += ship_dir;
		if (ship < 2)      { ship = 2;      ship_dir = 1; }
		if (ship > FW - 3) { ship = FW - 3; ship_dir = -1; }
		return;
	}
	/* Sidestep a bomb that is about to land on the ship ... */
	for (int b = 0; b < BOMBS; b++) {
		if (bomb_y[b] >= 0 && bomb_y[b] < SHIP_Y + 9 && abs(bomb_x[b] - ship) <= 3) {
			int d = bomb_x[b] >= ship ? -1 : 1;
			if (ship + d < 2 || ship + d > FW - 3) d = -d;
			ship += d;
			return;
		}
	}
	/* ... otherwise line up with the nearest column that has an alien. */
	int any = alive[0] | alive[1] | alive[2], best = ship, bd = 1000;
	for (int c = 0; c < COLS; c++) {
		if (!(any & (1 << c))) continue;
		int x = ax + c * PITCH_X + 2 + adir * 2;
		if (abs(x - ship) < bd) { bd = abs(x - ship); best = x; }
	}
	if (best > ship && ship < FW - 3) ship++;
	else if (best < ship && ship > 2) ship--;
}

static void game_step(void)
{
	steps++;
	if (dead) {
		if (--dead == 0) new_wave();
		return;
	}
	steer();

	/* the shot */
	if (shot_y < 0) {
		shot_x = ship; shot_y = SHIP_Y + 3;
	} else {
		shot_y += 2;
		if (shot_y >= FH) shot_y = -1;
	}
	for (int r = 0; r < ROWS && shot_y >= 0; r++) {
		int y0 = ay + r * PITCH_Y;
		if (shot_y < y0 || shot_y > y0 + 4) continue;
		int c = (shot_x - ax) / PITCH_X, off = (shot_x - ax) % PITCH_X;
		if (shot_x >= ax && c < COLS && off < 5 && (alive[r] & (1 << c))) {
			alive[r] &= ~(1 << c);
			shot_y = -1;
		}
	}
	if (!aliens_left()) { new_wave(); return; }

	/* bombs */
	if ((steps & 1) == 0) {
		for (int b = 0; b < BOMBS; b++) {
			if (bomb_y[b] < 0) continue;
			bomb_y[b]--;
			if (bomb_y[b] <= SHIP_Y + 2 && bomb_y[b] >= SHIP_Y && abs(bomb_x[b] - ship) <= 2)
				dead = 24;
		}
	}
	if ((rand() % 18) == 0) {
		int c = rand() % COLS;
		for (int r = 0; r < ROWS; r++) {
			if (!(alive[r] & (1 << c))) continue;
			for (int b = 0; b < BOMBS; b++) {
				if (bomb_y[b] < 0) {
					bomb_x[b] = ax + c * PITCH_X + 2;
					bomb_y[b] = ay + r * PITCH_Y - 1;
					break;
				}
			}
			break;
		}
	}

	/* the formation: faster the fewer are left */
	if (steps % (2 + aliens_left() / 3) == 0) {
		int lo, hi;
		column_span(&lo, &hi);
		aframe ^= 1;
		int nx = ax + adir;
		if (nx + lo * PITCH_X < 1 || nx + hi * PITCH_X + 5 > FW - 1) {
			adir = -adir;
			ay--;
			if (ay <= SHIP_Y + 4) dead = 24;
		} else {
			ax = nx;
		}
	}
}

static void draw_field(void)
{
	memset(field, 0, sizeof(field));
	for (int r = 0; r < ROWS; r++)
		for (int c = 0; c < COLS; c++)
			if (alive[r] & (1 << c))
				sprite(spr_alien[r == 0][aframe], 4, ax + c * PITCH_X, ay + r * PITCH_Y);
	if (!dead || (dead & 2))
		sprite(spr_ship, 3, ship - 2, SHIP_Y);
	if (shot_y >= 0) { put(shot_x, shot_y); put(shot_x, shot_y + 1); }
	for (int b = 0; b < BOMBS; b++)
		if (bomb_y[b] >= 0) put(bomb_x[b], bomb_y[b]);
}

static inline int cell(int x, int y)
{
	if (x < 0 || x >= FW || y < 0 || y >= FH) return 0;
	return (int)((field[y] >> x) & 1);
}

static void render(void)
{
	/* Seen from straight above and close by, the ship below and the aliens
	 * above: only a part of the field is in view at a time. The
	 * camera drifts on slow waves of different lengths: it follows the ship
	 * with a lag, sways, leans a little and moves closer and farther. */

	int zoom = 330 + ((60 * isin16(ph[0]) + 30 * isin16(ph[1])) >> 10);    /* cells per LED, Q8: 0.9 to 1.6 */
	/* turned a quarter: the ship at the bottom, shooting upward */
	uint32_t lean = 16384u + (uint32_t)((4000 * isin16(ph[2]) + 2000 * isin16(ph[3])) >> 10);
	int s = isin16(lean), c = isin16(lean + 16384);            /* Q10 */

	/* field step for one LED to the right / one LED down, Q8 */
	int dd_x = (c * zoom) >> 10, dw_x = (s * zoom) >> 10;
	int dd_y = -dw_x,            dw_y = dd_x;

	/* The camera floats over the point half way between the ship and the
	 * middle of the aliens that are left, going after it with a lag and
	 * swaying a little round it on slow waves. */
	int sx = 0, sy = 0, n = 0;
	for (int r = 0; r < ROWS; r++)
		for (int cidx = 0; cidx < COLS; cidx++)
			if (alive[r] & (1 << cidx)) {
				sx += ax + cidx * PITCH_X + 2;
				sy += ay + r * PITCH_Y + 2;
				n++;
			}
	static int mid_d = 14 * 256, mid_w = FW * 128;             /* Q8 */
	int want_d = SHIP_Y * 256 + 384, want_w = ship * 256 + 128;
	if (n) {
		want_d = (want_d + sy * 256 / n) / 2;
		want_w = (want_w + sx * 256 / n) / 2;
	}
	mid_d += (want_d - mid_d) / 16;
	mid_w += (want_w - mid_w) / 16;
	int cam_d = mid_d + ((3 * isin16(ph[1]) + 2 * isin16(ph[2] + ph[0])) >> 2);    /* depth, Q8 */
	int cam_w = mid_w + ((4 * isin16(ph[3]) + 2 * isin16(ph[0] + ph[2])) >> 2);    /* width, Q8 */

	memset(gray_back, 0, sizeof(gray_back));

	for (int py = 0; py < LED_ROWS; py++) {
		int oy = 2 * py - (LED_ROWS - 1);
		uint16_t bit = 1u << py;
		for (int px = 0; px < LED_COLS; px++) {
			int ox = 2 * px - (LED_COLS - 1);
			int dq = cam_d + (dd_x * ox + dd_y * oy) / 2 - 128;   /* depth */
			int wq = cam_w + (dw_x * ox + dw_y * oy) / 2 - 128;   /* width */
			int gy = dq >> 8, fy = dq & 255;
			int gx = wq >> 8, fx = wq & 255;
			int top = cell(gx, gy + 1) * (256 - fx) + cell(gx + 1, gy + 1) * fx;
			int bot = cell(gx, gy)     * (256 - fx) + cell(gx + 1, gy)     * fx;
			int val = (bot * (256 - fy) + top * fy) >> 8;        /* 0..256 */
			int level = (val * 255) >> 8;

			/* faint edges of the field */
			if (level < 8 && gy >= -1 && gy <= FH && (gx == -2 || gx == FW + 1))
				level = 8;
			for (int k = 0; k < 8; k++)
				if (level & (1 << k)) gray_back[k][px] |= bit;
		}
	}
	gray_publish();
}

static void swarm_frame(void)
{
	uint32_t now = TMOS_GetSystemClock();
	uint32_t dt = now - last_clock;
	static const uint16_t wave_ticks[4] = { 9920, 6240, 14720, 8160 };   /* 6.2, 3.9, 9.2, 5.1 s */
	for (int k = 0; k < 4; k++)
		ph[k] += (dt << 16) / wave_ticks[k];
	acc += dt;
	last_clock = now;
	if (acc > 8 * STEP_TICKS) acc = 8 * STEP_TICKS;
	while (acc >= STEP_TICKS) { acc -= STEP_TICKS; game_step(); }
	draw_field();
	render();
}

static void on_turn(void)
{
	if (manual) ship_dir = -ship_dir;
	else if (!ship_dir) ship_dir = 1;
	manual = 160;
}
static void to_roto(void) { fx_stop(); roto_start(); }
static void swarm_exit(void)
{
	fx_stop();
	gray_off();
	return_to_menu();
}

void swarm_start(void)
{
	static uint8_t started;                /* later starts pick up where it was */
	if (!started) {
		started = 1;
		ship = FW / 2; ship_dir = 1; manual = 0; steps = 0; acc = 0;
		new_wave();
	}
	last_clock = TMOS_GetSystemClock();
	gray_on();
	swarm_frame();

	btn_onOnePress(KEY1, on_turn);
	btn_onLongPress(KEY1, NULL);
	btn_onOnePress(KEY2, to_roto);
	btn_onLongPress(KEY2, swarm_exit);

	fx_start(swarm_frame, FRAME_MS);
}
