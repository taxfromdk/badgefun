/* Roto: a flat picture, tiled without end in both directions, with the view
 * sliding and turning over it (a "rotozoomer").
 *
 * For every LED the position in the picture is the view centre plus the LED's
 * offset from the panel centre, turned by the view angle and scaled by the
 * zoom. Along a row or column that position changes by a constant step, so a
 * frame costs only additions per pixel plus the look-up. The picture is kept
 * at four sizes; the two that best match the zoom are blended, each smoothed
 * between its neighbouring dots, so the image neither shimmers nor jumps.
 *
 *   KEY1 short : wandering view / steady turning and zooming
 *   KEY2 short : switch to Life
 *   KEY2 long  : back to the menu
 */
#include "life.h"

#include <string.h>

#include "CH58x_common.h"
#include "CH58xBLE_LIB.h"
#include "button.h"
#include "leddrv.h"
#ifdef ROTO_TEX_CUSTOM
#include "roto_tex.h"                      /* your own picture, see tools/badgefun */
#else
#include "roto_tex_default.h"              /* the built-in test pattern */
#endif

#define FRAME_MS      2                    /* draw again almost at once */
#define MS_TO_TMOS(ms) ((uint32_t)(ms) * 1000 / 625)
#define EVT_TICK      (1 << 0)

#define TEX_BITS      7                    /* picture is 128 x 128 dots      */
#define LEVELS        4
#define TURN_TICKS    11200                /* one full turn of the view: 7 s */
#define ZOOM_TICKS    9600                 /* zoom in/out cycle: 6 s         */
#define SWAY_TICKS    14400                /* sideways sway cycle: 9 s       */
#define ZOOM_MID      1920                 /* dots of picture per LED, Q8: 7.5 */
#define ZOOM_AMP      1150                 /* ... +- 4.5                     */
#define SPIN_TICKS    3200                 /* wandering mode: one turn in 2 s */
#define FACE_X        ROTO_FOCUS_X         /* the point the view turns around  */
#define FACE_Y        ROTO_FOCUS_Y
#define SWEEP_SPEED   14                   /* wander: slow steady drift, dots per second */
#define PAN_SPEED     70                   /* steady drift, dots per second  */

void return_to_menu(void);

static uint32_t   ang, ph_zoom, ph_sway, pan_q16, last_clock;
static uint32_t   sweep_q16;
static uint32_t   spin;                    /* fast turn, wandering mode      */
static uint32_t   ph[4];                   /* four slow waves of different length */
static int        running, mode;           /* mode 0: wandering, 1: turning and zooming */

/* Picture brightness (0..255) at a position (Q16 dots of the full-size
 * picture) in the copy of the given level, smoothed between dots. */
static int sample(int level, uint32_t u, uint32_t v)
{
	static const uint16_t offset[LEVELS] = { 0, 16384, 20480, 21504 };
	const uint8_t *t = roto_tex + offset[level];
	int bits = TEX_BITS - level, mask = (1 << bits) - 1;

	u = (u >> level) - 0x8000;             /* sample at dot centres; wraps   */
	v = (v >> level) - 0x8000;
	int x = (u >> 16) & mask, fx = (u >> 8) & 255;
	int y = (v >> 16) & mask, fy = (v >> 8) & 255;
	int x1 = (x + 1) & mask, y1 = (y + 1) & mask;

	int top = t[(y  << bits) + x] * (256 - fx) + t[(y  << bits) + x1] * fx;
	int bot = t[(y1 << bits) + x] * (256 - fx) + t[(y1 << bits) + x1] * fx;
	return (top * (256 - fy) + bot * fy) >> 16;
}

static void render(void)
{
	int zoom = ZOOM_MID + ((ZOOM_AMP * isin16(ph_zoom)) >> 10);    /* Q8 */
	int s = isin16(ang), c = isin16(ang + 16384);                   /* Q10 */
	if (mode == 0) {
		/* Wander: the size and a slight tilt both drift on two slow waves
		 * each, so nothing repeats in an obvious rhythm. Around "picture
		 * as wide as the panel". */
		zoom = (128 * 256) / LED_COLS;
		zoom += (zoom * (5 * isin16(ph[3]) + 3 * isin16(ph[0]))) >> 14;
		/* ... while the view spins round the focus point, fast. */
		s = isin16(spin); c = isin16(spin + 16384);
	}

	/* Step in the picture for one LED to the right / one LED down, Q16. */
	int ax = (c * zoom) >> 2, ay = (s * zoom) >> 2;
	int bx = -ay, by = ax;

	/* View centre: steady drift plus a slow sway across it. */
	uint32_t cu = pan_q16;
	uint32_t cv = (uint32_t)((90 * isin16(ph_sway)) << 6);
	if (mode == 0) {
		/* The centre circles the picture's focus point on a looping,
		 * never quite repeating path. */
		cu = (FACE_X << 16) + (uint32_t)((8 * isin16(ph[0]) + 5 * isin16(ph[1])) << 6);
		cv = (FACE_Y << 16) + (uint32_t)((8 * isin16(ph[2]) + 5 * isin16(ph[3])) << 6);
	}

	/* Which two picture sizes to blend. */
	int level = 0, z = zoom, blend;
	while (z >= 512 && level < LEVELS - 1) { z >>= 1; level++; }
	blend = z - 256;
	if (blend < 0) blend = 0;
	if (blend > 256 || level == LEVELS - 1) blend = level == LEVELS - 1 ? 0 : 256;

	/* Position of the top-left LED (half-LED units keep the centre between
	 * the middle LEDs). */
	uint32_t row_u = cu - (uint32_t)(ax * (LED_COLS - 1) + bx * (LED_ROWS - 1)) / 2;
	uint32_t row_v = cv - (uint32_t)(ay * (LED_COLS - 1) + by * (LED_ROWS - 1)) / 2;

	memset(gray_back, 0, sizeof(gray_back));

	for (int py = 0; py < LED_ROWS; py++) {
		uint32_t u = row_u, v = row_v;
		uint16_t bit = 1u << py;
		for (int px = 0; px < LED_COLS; px++) {
			int a = sample(level, u, v);
			if (blend)
				a += ((sample(level + 1, u, v) - a) * blend) >> 8;
			/* a is 255 * sqrt(light), so light in 255 steps is: */
			int duty = (a * a + 127) / 255;
			for (int k = 0; k < 8; k++)
				if (duty & (1 << k)) gray_back[k][px] |= bit;
			u += ax; v += ay;
		}
		row_u += bx; row_v += by;
	}
	gray_publish();
}

static void roto_frame(void)
{
	/* Advance by the time that really passed (ticks of 625 us). */
	uint32_t now = TMOS_GetSystemClock();
	if (running) {
		uint32_t dt = now - last_clock;
		ang     += (dt << 16) / TURN_TICKS;
		ph_zoom += (dt << 16) / ZOOM_TICKS;
		ph_sway += (dt << 16) / SWAY_TICKS;
		pan_q16 += (dt * PAN_SPEED * 4096) / 100;      /* 65536/1600 */
		sweep_q16 += (dt * SWEEP_SPEED * 4096) / 100;
		spin += (dt << 16) / SPIN_TICKS;
		static const uint16_t wave_ticks[4] = { 8480, 4960, 12320, 6880 }; /* 5.3, 3.1, 7.7, 4.3 s */
		for (int k = 0; k < 4; k++)
			ph[k] += (dt << 16) / wave_ticks[k];
	}
	last_clock = now;
	render();
}

static void roto_stop(void) { fx_stop(); }
static void on_mode(void) { mode = !mode; }
static void to_life(void) { roto_stop(); life_start(NULL); }
static void roto_exit(void)
{
	roto_stop();
	gray_off();
	return_to_menu();
}

void roto_init(void) { }

void roto_start(void)
{
	running = 1;
	last_clock = TMOS_GetSystemClock();
	gray_on();
	render();

	btn_onOnePress(KEY1, on_mode);
	btn_onLongPress(KEY1, NULL);
	btn_onOnePress(KEY2, to_life);
	btn_onLongPress(KEY2, roto_exit);

	fx_start(roto_frame, FRAME_MS);
}
