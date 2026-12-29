/* Gasket: a flight over a plane tiled with Sierpinski triangles.
 *
 * On a triangular lattice with coordinates (u, v), the cell is part of the
 * gasket when u and v share no binary digit (u & v == 0). The camera roams
 * over the figure: its centre drifts along on a looping path, it turns steadily with
 * a varying speed, and it swoops in and out over a range of about 1 : 6.
 * Holes are drawn down to the size of two LEDs, and the next finer level
 * fades in as the camera comes closer, so detail never pops. Each LED is the
 * average of 2 x 2 samples.
 *
 *   KEY1 short : stop / continue
 *   KEY2 short : switch to Swarm
 *   KEY2 long  : back to the menu
 */
#include "life.h"

#include <string.h>

#include "CH58x_common.h"
#include "CH58xBLE_LIB.h"
#include "button.h"
#include "leddrv.h"

#define FRAME_MS      2
#define TURN_TICKS    28800                /* one turn in 18 s on average    */

void return_to_menu(void);

static uint32_t last_clock;
static uint32_t ang, drift;
static uint32_t ph[4];
static int      paused;

static void gasket_frame(void)
{
	uint32_t now = TMOS_GetSystemClock();
	uint32_t dt = paused ? 0 : now - last_clock;
	last_clock = now;
	static const uint16_t wave_ticks[4] = { 19680, 12320, 28640, 15520 };  /* 12.3, 7.7, 17.9, 9.7 s */
	for (int k = 0; k < 4; k++)
		ph[k] += (dt << 16) / wave_ticks[k];
	drift += dt * 640;                     /* 6 cells a second along u, 3 along v */
	/* turning: steady, but faster and slower in waves */
	ang += ((dt << 16) / TURN_TICKS) * (uint32_t)(1024 + ((700 * isin16(ph[3])) >> 10)) >> 10;

	/* Size: from about 1 to 6 cells per LED (log2: 0 to 2.6). */
	int lz = 1300 + ((1100 * isin16(ph[0]) + 250 * isin16(ph[1])) >> 10);  /* Q10 */
	int I = lz >> 10, f = lz & 1023;
	int p = 256 + ((f * 672 + ((f * f) >> 10) * 352) >> 12);   /* 256 * 2^f */
	int sh = 10 + I;                       /* holes of 2..4 LEDs and up      */
	int fade = 512 - p;                    /* ... and half that size fading in */
	if (fade > 255) fade = 255;

	/* the centre drifts steadily and loops around on top of that (cells, Q8) */
	int cu = (int)(drift >> 8) + ((40 * isin16(ph[2]) + 22 * isin16(ph[1])) >> 2);
	int cv = (int)(drift >> 9) + ((40 * isin16(ph[3] + 16384) + 22 * isin16(ph[0])) >> 2);

	int s = isin16(ang), c = isin16(ang + 16384);              /* Q10 */

	/* change of u and v per LED to the right / down (Q18 at I = 0) */
	int Xx = c * p, Yx = s * p, Xy = -Yx, Yy = Xx;
	int vx = (Yx >> 5) * 37, vy = (Yy >> 5) * 37;              /* * 2/sqrt(3) */
	int ux = Xx - vx / 2, uy = Xy - vy / 2;
	int down = 12 - I;

	memset(gray_back, 0, sizeof(gray_back));
	for (int py = 0; py < LED_ROWS; py++) {
		uint16_t bit = 1u << py;
		for (int px = 0; px < LED_COLS; px++) {
			int sum = 0;
			for (int q = 0; q < 4; q++) {
				int qx = 4 * px + 1 + 2 * (q & 1) - 2 * LED_COLS;
				int qy = 4 * py + 1 + (q & 2) - 2 * LED_ROWS;
				int u = cu + ((ux * qx + uy * qy) >> down);    /* Q8 */
				int v = cv + ((vx * qx + vy * qy) >> down);
				/* The plane is tiled with triangles 64 cells wide, pointing
				 * alternately up and down, each one a gasket. */
				u &= 0x3fff; v &= 0x3fff;
				if ((u >> 8) + (v >> 8) > 63) { u = 0x3fff - u; v = 0x3fff - v; }
				if ((u >> sh) & (v >> sh)) continue;
				sum += ((u >> (sh - 1)) & (v >> (sh - 1)) & 1) ? 255 - fade : 255;
			}
			int level = sum >> 2;
			for (int k = 0; k < 8; k++)
				if (level & (1 << k)) gray_back[k][px] |= bit;
		}
	}
	gray_publish();
}

static void on_turn(void) { paused = !paused; }
static void to_swarm(void) { fx_stop(); swarm_start(); }
static void gasket_exit(void)
{
	fx_stop();
	gray_off();
	return_to_menu();
}

void gasket_start(void)
{
	last_clock = TMOS_GetSystemClock();
	gray_on();
	gasket_frame();

	btn_onOnePress(KEY1, on_turn);
	btn_onLongPress(KEY1, NULL);
	btn_onOnePress(KEY2, to_swarm);
	btn_onLongPress(KEY2, gasket_exit);

	fx_start(gasket_frame, FRAME_MS);
}
