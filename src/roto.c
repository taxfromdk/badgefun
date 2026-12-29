/* Picture (it was called Roto: the file and its functions still are): a
 * flat picture with the view travelling over it, from its bottom up to
 * the eyes and then in on one of them. A tap on KEY1 gives the older
 * view instead: the picture tiled without end in both directions, turning
 * and zooming (a "rotozoomer").
 *
 * For every LED the position in the picture is the view centre plus the LED's
 * offset from the panel centre, turned by the view angle and scaled by the
 * zoom. Along a row or column that position changes by a constant step, so a
 * frame costs only additions per pixel plus the look-up. The picture is kept
 * at four sizes; the two that best match the zoom are blended, each smoothed
 * between its neighbouring dots, so the image neither shimmers nor jumps.
 *
 *   KEY1 short : the tour / steady turning and zooming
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
static uint32_t   seq;                     /* the tour: ticks since it began */
#define PAN_TICKS     5600                 /* 3.5 s from the bottom up to the eyes */
#define DIVE_TICKS    5600                 /* 3.5 s in on the eye             */
#define REST_TICKS    3200                 /* 2 s there                       */
#define BACK_TICKS    3200                 /* 2 s back out                    */
#define SEQ_TICKS     (PAN_TICKS + DIVE_TICKS + REST_TICKS + BACK_TICKS)
#define ZOOM_OUT      512                  /* dots an LED, Q8: 88 dots across the panel */
#define ZOOM_EYE      110                  /* the eye fills the panel         */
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
	int wu = 0, wv = 0;                                             /* the tour: where the view looks, dots Q8 */
	if (mode == 0) {
		/* The tour: far enough out to see most of the picture's width, the
		 * view travels from its bottom up to the eyes; then it goes in on
		 * the focus point (one eye) until that fills the panel, rests
		 * there, and comes back out to the bottom. All of it eased. */
		int t = (int)(seq % SEQ_TICKS), e;
		int bottom = (127 - 12) << 8, mid = 64 << 8;
		int eye_u = (int)(FACE_X << 8), eye_v = (int)(FACE_Y << 8), top = eye_v;   /* the pan ends at the eyes */
#define EASE(x, n) (e = (x) * 1024 / (n), e = e * e / 1024 * (3 * 1024 - 2 * e) / 1024)
		if (t < PAN_TICKS) {
			EASE(t, PAN_TICKS);
			zoom = ZOOM_OUT; wu = mid; wv = bottom + (top - bottom) * e / 1024;
		} else if (t < PAN_TICKS + DIVE_TICKS) {
			EASE(t - PAN_TICKS, DIVE_TICKS);
			zoom = ZOOM_OUT - (ZOOM_OUT - ZOOM_EYE) * e / 1024;
			wu = mid + (eye_u - mid) * e / 1024; wv = top + (eye_v - top) * e / 1024;
		} else if (t < PAN_TICKS + DIVE_TICKS + REST_TICKS) {
			zoom = ZOOM_EYE; wu = eye_u; wv = eye_v;
		} else {
			EASE(t - PAN_TICKS - DIVE_TICKS - REST_TICKS, BACK_TICKS);
			zoom = ZOOM_EYE + (ZOOM_OUT - ZOOM_EYE) * e / 1024;
			wu = eye_u + (mid - eye_u) * e / 1024; wv = eye_v + (bottom - eye_v) * e / 1024;
		}
#undef EASE
		/* ... leaning a little to one side and the other, 3 degrees. */
		uint32_t lean = (uint32_t)((isin16(ph[1]) * 5) >> 3);
		s = isin16(lean); c = isin16(lean + 16384);
	}

	/* Step in the picture for one LED to the right / one LED down, Q16. */
	int ax = (c * zoom) >> 2, ay = (s * zoom) >> 2;
	int bx = -ay, by = ax;

	/* View centre: steady drift plus a slow sway across it. */
	uint32_t cu = pan_q16;
	uint32_t cv = (uint32_t)((90 * isin16(ph_sway)) << 6);
	if (mode == 0) {
		/* The view stays inside the picture: it is not seen twice. */
		int ac = c < 0 ? -c : c, as = s < 0 ? -s : s;
		int hx = (zoom * (LED_COLS * ac + LED_ROWS * as)) >> 19;       /* half the view, dots */
		int hy = (zoom * (LED_COLS * as + LED_ROWS * ac)) >> 19;
		int lo_u = (hx + 1) << 8, hi_u = (127 - hx) << 8, lo_v = (hy + 1) << 8, hi_v = (127 - hy) << 8;
		if (lo_u > hi_u) lo_u = hi_u = 64 << 8;
		if (lo_v > hi_v) lo_v = hi_v = 64 << 8;
		wu = wu < lo_u ? lo_u : wu > hi_u ? hi_u : wu;
		wv = wv < lo_v ? lo_v : wv > hi_v ? hi_v : wv;
		cu = (uint32_t)wu << 8;
		cv = (uint32_t)wv << 8;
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
		seq += dt;
		static const uint16_t wave_ticks[4] = { 17600, 11200, 25600, 14400 }; /* 11, 7, 16, 9 s */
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

/* For the reel: the tour as far as the rest on the eye. */
uint32_t roto_tour_ticks(void) { return PAN_TICKS + DIVE_TICKS + REST_TICKS; }

void roto_start(void)
{
	running = 1;
	seq = 0;                               /* the tour begins at the bottom every time */
	last_clock = TMOS_GetSystemClock();
	gray_on();
	render();

	btn_onOnePress(KEY1, on_mode);
	btn_onLongPress(KEY1, NULL);
	btn_onOnePress(KEY2, to_life);
	btn_onLongPress(KEY2, roto_exit);

	fx_start(roto_frame, FRAME_MS);
}
