/* Link: where this firmware lives, rolling by from right to left, once.
 *
 * The line is in the font of FOSSASIA's Badge Magic app (link_text.h, made
 * by tools/badgefun/make_scroll_text.py). It moves a fraction of an LED
 * per frame: an LED between two columns of the text shows a mix of them,
 * so the roll is smooth and not a column at a time.
 *
 * It does not reach the left edge: in the leftmost 20 columns the letters
 * are ground down. Each lit dot of the text breaks off at a column of its
 * own, somewhere from the 20th down to the 9th, and falls out of the
 * bottom of the panel - still going left at first, some with a little hop.
 * Nothing is remembered about the falling dots: where one is follows from
 * how far the text has moved since it broke off.
 *
 * KEY1 short: from the start again     KEY2 short: on to Julia
 * KEY2 long: back to the menu
 */
#include "life.h"

#include <string.h>

#include "CH58x_common.h"
#include "CH58xBLE_LIB.h"
#include "button.h"
#include "leddrv.h"

#include "link_text.h"

#define FRAME_MS    2
#define SPEED       30                     /* LEDs a second */
#define BRIGHT      210                    /* of 255, as seen */

void return_to_menu(void);

static uint32_t start_clock;

/* How long one pass takes, in ticks of 1/1600 s: for the reel. */
uint32_t link_pass_ticks(void)
{
	return (uint32_t)(LINK_COLS + LED_COLS + 4) * 1600 / SPEED;
}

#define GRIND   20                         /* the leftmost columns, where the letters come apart */
#define GRAVITY 50                         /* LEDs a second, a second         */
#define FALLEN  6000                       /* text travel (Q8 LEDs) after which a dot is long gone */

static uint32_t dot_hash(int i, int r)
{
	uint32_t h = (uint32_t)i * 73856093u ^ (uint32_t)r * 19349663u;
	h *= 2654435761u;
	return h ^ h >> 15;
}

/* The column (Q8) at which the dot in text column i, row r breaks off. */
static inline int breaks_at(uint32_t h) { return (GRIND - (int)(h % 12)) << 8; }

/* The rows of text column i that are still whole, the column being at xq (Q8). */
static uint16_t whole(int i, int xq)
{
	if (i < 0 || i >= LINK_COLS)
		return 0;
	uint16_t c = link_text[i], m = 0;
	for (int r = 0; r < LED_ROWS; r++)
		if ((c >> r & 1) && xq > breaks_at(dot_hash(i, r)))
			m |= (uint16_t)(1u << r);
	return m;
}

static void dot(int x, int y, int v)
{
	if (x < 0 || x >= LED_COLS || y < 0 || y >= LED_ROWS || v <= 0)
		return;
	int level = (v * v + 127) / 255;                       /* as seen -> light */
	for (int k = 0; level; k++, level >>= 1)
		if (level & 1) gray_back[k][x] |= (uint16_t)(1u << y);
}

static void link_frame(void)
{
	uint32_t pass = link_pass_ticks();
	uint32_t t = (TMOS_GetSystemClock() - start_clock) % pass;
	int pos = (int)(t * SPEED * 256 / 1600) - (LED_COLS << 8);     /* column of the text at the left edge, Q8 */
	int first = pos >> 8, f = pos & 255;

	memset(gray_back, 0, sizeof(gray_back));
	for (int x = 0; x < LED_COLS; x++) {
		int i = first + x;
		uint16_t a = whole(i, (x << 8) - f);
		uint16_t b = whole(i + 1, ((x + 1) << 8) - f);
		if (!(a | b))
			continue;
		/* three kinds of LED in this column: lit in both, only in a, only in b */
		int v[3] = { BRIGHT, BRIGHT * (256 - f) >> 8, BRIGHT * f >> 8 };
		uint16_t rows[3] = { (uint16_t)(a & b), (uint16_t)(a & ~b), (uint16_t)(b & ~a) };
		for (int n = 0; n < 3; n++) {
			int level = (v[n] * v[n] + 127) / 255;         /* as seen -> light */
			for (int k = 0; level; k++, level >>= 1)
				if (level & 1) gray_back[k][x] |= rows[n];
		}
	}

	/* the dots that have broken off and are on their way down */
	for (int i = first - 20; i <= first + GRIND; i++) {
		if (i < 0 || i >= LINK_COLS || !link_text[i])
			continue;
		int xq = (i << 8) - pos;
		for (int r = 0; r < LED_ROWS; r++) {
			if (!(link_text[i] >> r & 1))
				continue;
			uint32_t h = dot_hash(i, r);
			int at = breaks_at(h);
			int d = at - xq;                               /* how far the text has gone since, Q8 */
			if (d < 0 || d > FALLEN)
				continue;
			int keep = 60 + (int)(h >> 8 & 127);           /* of the leftward speed it keeps, of 256 */
			int hop = (int)(h >> 16 & 127);                /* upward to begin with, likewise */
			int px = at - (d * keep >> 8);
			int py = (r << 8) - (d * hop >> 8) + GRAVITY * (d >> 2) * (d >> 2) / (32 * SPEED * SPEED);
			int fy = py & 255, y = py >> 8;
			int v = BRIGHT - (BRIGHT - 90) * d / FALLEN;   /* a little dimmer on the way */
			dot((px + 128) >> 8, y, v * (256 - fy) >> 8);
			dot((px + 128) >> 8, y + 1, v * fy >> 8);
		}
	}
	gray_publish();
}

static void again(void) { start_clock = TMOS_GetSystemClock(); }
static void to_next(void) { fx_stop(); julia_start(); }
static void link_exit(void)
{
	fx_stop();
	gray_off();
	return_to_menu();
}

void link_start(void)
{
	again();
	gray_on();
	link_frame();

	btn_onOnePress(KEY1, again);
	btn_onLongPress(KEY1, NULL);
	btn_onOnePress(KEY2, to_next);
	btn_onLongPress(KEY2, link_exit);

	fx_start(link_frame, FRAME_MS);
}
