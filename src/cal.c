/* CAL: measuring, by eye, how LED brightness depends on how many LEDs are lit
 * together.
 *
 * All LEDs of a double column are driven from one pin, so each is dimmer the
 * more of them are lit. The display makes up for that by shortening the
 * on-time of sparsely lit columns (life_gray_gain[n], 64 = full time).
 *
 * The screen shows two blocks, both "fully on":
 *   left   full height (22 LEDs lit per double column), always at full time
 *   right  a band 1, 2, 3 or 6 rows high (2, 4, 6 or 12 LEDs per double column)
 * and, at the far right, the band's row count (one digit, top) and its
 * on-time (two digits, 0..64). Adjust until both blocks look equally bright.
 *
 *   KEY1 short : brighter      KEY2 short : dimmer
 *   KEY1 long  : next band height
 *   (KEY2 long also dims: a slow press must not leave the screen)
 */
#include "life.h"

#include <string.h>

#include "CH58x_common.h"
#include "CH58xBLE_LIB.h"
#include "button.h"
#include "leddrv.h"
#include "font3x5.h"

void return_to_menu(void);

static const uint8_t band_rows[] = { 1, 2, 3, 6 };
static uint8_t band;                       /* index into band_rows           */

static void block(int x0, int x1, int y0, int y1)
{
	for (int x = x0; x <= x1; x++)
		for (int y = y0; y <= y1; y++)
			for (int k = 0; k < 8; k++)
				gray_back[k][x] |= 1u << y;
}

static void digit(int d, int x, int y)
{
	for (int c = 0; c < 3; c++)
		for (int r = 0; r < 5; r++)
			if ((font3x5['0' - 0x20 + d][c] >> r) & 1)
				block(x + c, x + c, y + r, y + r);
}

static void cal_frame(void)
{
	int rows = band_rows[band];
	int gain = life_gray_gain[rows * 2];
	int y0 = (LED_ROWS - rows) / 2;

	memset(gray_back, 0, sizeof(gray_back));
	block(0, 13, 0, LED_ROWS - 1);              /* reference: 22 per pair  */
	block(16, 29, y0, y0 + rows - 1);           /* band under test         */
	digit(rows, 32, 0);
	digit(gain / 10, 36, 6);
	digit(gain % 10, 40, 6);
	gray_publish();
}

static void adjust(int by)
{
	int n = band_rows[band] * 2;
	int g = life_gray_gain[n] + by;
	if (g < 1) g = 1;
	if (g > 64) g = 64;
	life_gray_gain[n] = g;
}
static void on_up(void)   { adjust(+1); }
static void on_down(void) { adjust(-1); }
static void on_next(void) { band = (band + 1) % sizeof(band_rows); }
static void cal_exit(void)
{
	fx_stop();
	gray_off();
	return_to_menu();
}

void cal_start(void)
{
	band = 0;
	gray_on();
	cal_frame();

	btn_onOnePress(KEY1, on_up);
	btn_onLongPress(KEY1, on_next);
	btn_onOnePress(KEY2, on_down);
	btn_onLongPress(KEY2, on_down);          /* a slow press dims too; no way out to the menu */
	(void)cal_exit;

	fx_start(cal_frame, 100);
}
