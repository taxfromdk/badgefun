/* CAL: test screens for the brightness steps.
 *
 * The on-times behind the 256 steps were measured with a camera (see
 * gray_cal.h and tools/badgefun/graycal/). These screens are for judging
 * the result by eye:
 *
 *   1  a ramp from off (left) to full (right), in even steps as the eye
 *      sees them (the brightness the effects work in);
 *   2  the same ramp in even steps of light;
 *   3  two blocks, both fully on: full height on the left, a single row on
 *      the right. They should look equally bright, although the LEDs of the
 *      single row share their driving pin with far fewer others.
 *
 *   KEY1 short : next screen
 *   KEY2       : back to the menu
 */
#include "life.h"

#include <string.h>

#include "CH58x_common.h"
#include "CH58xBLE_LIB.h"
#include "button.h"
#include "leddrv.h"

void return_to_menu(void);

static uint8_t screen;

static void put(int x, int y, int level)
{
	for (int k = 0; k < 8; k++)
		if (level & (1 << k)) gray_back[k][x] |= (uint16_t)(1u << y);
}

static void cal_frame(void)
{
	memset(gray_back, 0, sizeof(gray_back));
	for (int x = 0; x < LED_COLS; x++)
		for (int y = 0; y < LED_ROWS; y++) {
			int v = x * 255 / (LED_COLS - 1), level;
			if (screen == 0)
				level = (v * v + 127) / 255;
			else if (screen == 1)
				level = v;
			else
				level = (x < 20 || (x >= 24 && y == LED_ROWS / 2)) ? 255 : 0;
			put(x, y, level);
		}
	gray_publish();
}

static void on_next(void) { screen = (screen + 1) % 3; }
static void cal_exit(void)
{
	fx_stop();
	gray_off();
	return_to_menu();
}

void cal_start(void)
{
	screen = 0;
	gray_on();
	cal_frame();

	btn_onOnePress(KEY1, on_next);
	btn_onLongPress(KEY1, NULL);
	btn_onOnePress(KEY2, cal_exit);
	btn_onLongPress(KEY2, cal_exit);

	fx_start(cal_frame, 100);
}
