/* Road: racing down a corridor with text painted on both walls.
 *
 * The camera looks straight ahead and moves forward fast. Left and right are
 * walls that carry a line of text each; below is the road with a dashed
 * centre line. For every LED a ray is cast from the camera: it either meets a
 * wall (then the text is looked up at the depth and height where it hits) or
 * the floor. Distant things are dimmer.
 *
 * Text on the left wall reads towards the distance, text on the right wall
 * reads towards the camera, so both read left to right on the panel, the way
 * signs along a real road do.
 *
 * The walls are 32 units high and 28 apart; one dot of the 3x5 font is 4
 * units, so a letter is 20 units tall. Fixed point, Q8.
 *
 *   KEY1 short : change speed (fast / faster / slow)
 *   KEY2 short : switch to Roto
 *   KEY2 long  : back to the menu
 */
#include "life.h"

#include <string.h>

#include "CH58x_common.h"
#include "CH58xBLE_LIB.h"
#include "button.h"
#include "leddrv.h"
#include "font3x5.h"

#define FRAME_MS      30
#define MS_TO_TMOS(ms) ((uint32_t)(ms) * 1000 / 625)
#define EVT_TICK      (1 << 0)

static const char text_left[]  = "BADGE MAGIC  *  ROAD  *  ";
static const char text_right[] = "FASTER  >>>  FOSSASIA  >>>  ";

#define WALL_X        14                   /* walls at x = +-14 dots         */
#define HALF_H        16                   /* floor / ceiling at y = +-16    */
#define TEXT_SCALE     4                   /* one font dot is 4 units wide and high */
#define TEXT_TOP      6                    /* the text starts 6 units below the ceiling */
#define FOCAL2        32                   /* 2 * focal length in LED pitches */
#define FOG_NEAR      40                   /* full brightness up to this depth (dots) */
#define SPEEDS        { 120, 240, 40 }     /* units per second               */

void return_to_menu(void);

static uint32_t   cam_z;                   /* distance travelled, Q8 dots    */
static uint32_t   last_clock;
static int        speed_idx;

/* One dot of a wall: 1 if lit. u = position along the wall, v = dot row
 * from the ceiling. */
static int wall_dot(const char *text, int len, int u, int v)
{
	if (v < 0 || v > 4)
		return 0;
	int col = u & 3;                       /* 3 dots of letter, 1 of gap     */
	int ch = text[((u >> 2) % len + len) % len];
	if (ch < 0x20 || ch > 0x7e)
		return 0;
	return (font3x5[ch - 0x20][col] >> v) & 1;
}

/* Text brightness (0..256) at a point on a wall, smoothed between dots. */
static int wall_sample(const char *text, int len, int uq, int vq)
{
	uq -= 128; vq -= 128;                  /* sample at dot centres          */
	int u = uq >> 8, fu = uq & 255;
	int v = vq >> 8, fv = vq & 255;
	int top = wall_dot(text, len, u, v)     * (256 - fu) + wall_dot(text, len, u + 1, v)     * fu;
	int bot = wall_dot(text, len, u, v + 1) * (256 - fu) + wall_dot(text, len, u + 1, v + 1) * fu;
	return (top * (256 - fv) + bot * fv) >> 8;
}

static void render(void)
{
	const int len_l = sizeof(text_left) - 1, len_r = sizeof(text_right) - 1;

	memset(gray_back, 0, sizeof(gray_back));

	for (int px = 0; px < LED_COLS; px++) {
		int dx = 2 * px - (LED_COLS - 1);  /* half-pitch units, never 0      */
		int adx = dx < 0 ? -dx : dx;
		for (int py = 0; py < LED_ROWS; py++) {
			int dy = 2 * py - (LED_ROWS - 1);
			int ady = dy < 0 ? -dy : dy;
			int val, zq;

			if (adx * HALF_H >= ady * WALL_X) {
				/* the ray meets a wall first */
				zq = (FOCAL2 * WALL_X * 256) / adx;        /* depth, Q8 */
				int vq = ((zq * dy) / FOCAL2 + (HALF_H - TEXT_TOP) * 256) / TEXT_SCALE;
				int uq = (int)((cam_z + zq) & 0x3fffffff) / TEXT_SCALE;
				val = dx < 0 ? wall_sample(text_left, len_l, uq, vq)
				             : wall_sample(text_right, len_r, -uq, vq);
			} else if (dy > 0) {
				/* the floor: dashed centre line */
				zq = (FOCAL2 * HALF_H * 256) / ady;
				int xq = (zq * dx) / FOCAL2;
				int axq = xq < 0 ? -xq : xq;
				int along = (int)(((cam_z + zq) >> 8) & 63);
				val = (axq < 800 && along < 32) ? 256 - (axq * 256) / 800 : 0;
			} else {
				continue;                                   /* open sky  */
			}
			if (val <= 0)
				continue;

			/* dimmer with distance */
			int fog = (FOG_NEAR * 256 * 256) / zq;
			if (fog > 256) fog = 256;
			int level = (((val * val) >> 8) * 63 * fog) >> 16;
			if (level <= 0)
				continue;
			if (level > 63) level = 63;

			uint16_t bit = 1u << py;
			for (int k = 0; k < 6; k++)
				if (level & (1 << k)) gray_back[k + 2][px] |= bit;
		}
	}
	gray_publish();
}

static void road_frame(void)
{
	static const uint8_t speeds[] = SPEEDS;
	/* Move by the time that really passed (ticks of 625 us). */
	uint32_t now = TMOS_GetSystemClock();
	cam_z += ((now - last_clock) * speeds[speed_idx] * 256) / 1600;
	last_clock = now;
	render();
}

static void road_stop(void) { fx_stop(); }
static void on_speed(void) { speed_idx = (speed_idx + 1) % 3; }
static void to_roto(void) { road_stop(); roto_start(); }
static void road_exit(void)
{
	road_stop();
	gray_off();
	return_to_menu();
}

void road_init(void) { }

void road_start(void)
{
	static uint8_t started;                /* later starts pick up where it was */
	if (!started) { started = 1; speed_idx = 0; }
	last_clock = TMOS_GetSystemClock();
	gray_on();
	render();

	btn_onOnePress(KEY1, on_speed);
	btn_onLongPress(KEY1, NULL);
	btn_onOnePress(KEY2, to_roto);
	btn_onLongPress(KEY2, road_exit);

	fx_start(road_frame, FRAME_MS);
}
