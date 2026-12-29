/* Teapot (it was called March: the file and its functions still are): a
 * spinning teapot (or cube), raymarched, lit by a single light.
 *
 * The shape is described by a distance function: for any point in space, how
 * far it is to the surface. For every LED a ray is cast from the camera,
 * turned into the object's own coordinates (so the object need not move),
 * moved up to a bounding sphere, and then sphere-traced: step forward by the
 * distance to the surface until that distance is tiny (hit) or the ray has
 * left the sphere (miss). A hit is shaded with one light: ambient + diffuse
 * (surface normal . light direction). Rays that pass close by without hitting
 * get a share of the brightness, which softens the outline.
 *
 * Fixed point, Q12, no floating point.
 *
 *   KEY1 short : stop / continue spinning
 *   KEY1 long  : teapot in lines / solid teapot (raymarched) / cube
 *   KEY2 short : switch to Road
 *   KEY2 long  : back to the menu
 */
#include "life.h"

#include <string.h>

#include "CH58x_common.h"
#include "CH58xBLE_LIB.h"
#include "button.h"
#include "leddrv.h"

#define FRAME_MS      40
#define MS_TO_TMOS(ms) ((uint32_t)(ms) * 1000 / 625)
#define EVT_TICK      (1 << 0)

#define F12           4096                 /* 1.0 in Q12                     */
#define CAM_DIST      (6 * F12)            /* camera to object centre        */
#define FOCAL_PX      27                   /* focal length in LED pitches    */
#define BOUND_R2      ((F12 * 7) / 2)      /* bounding sphere radius^2 (Q12) */
#define HIT_EPS       (F12 / 32)
#define MAX_STEPS     20
#define TURN_TICKS    8000                 /* 5 s a turn (system ticks of 625 us) */
#define AMBIENT       4                    /* brightness of an unlit surface, of 63 */
#define WIRE_DIST     ((F12 * 29) / 10)    /* line teapot: middle camera distance, close up */
#define WIRE_DIST_AMP ((F12 * 6) / 10)     /* ... moving in and out by this much: 2.3 to 3.5 */
#define TILT_AMP      5000                 /* camera swings above / below by ~27 deg */
#define DOLLY_TICKS   8500                 /* in/out cycle: 5.3 s            */
#define TILT_TICKS    13000                /* up/down cycle: 8.1 s           */
#define ROLL_TICKS    8000                 /* the camera leans to and fro about its axis in 5 s */
#define WIRE_SHIFT    600                  /* moves the pot down so it is centred */
#define WIRE_NEAR     20                   /* line brightness at the front, of 63 */
#define WIRE_FAR      2                    /* ... and at the back            */
#define NORMAL_EPS    (F12 / 16)

void return_to_menu(void);

static uint32_t   ang, ph_dolly, ph_tilt, ph_roll, last_clock;
static int        wire_dist;               /* camera distance for the line teapot */
static int        spinning, shape;         /* 0: teapot in lines, 1: solid teapot, 2: cube */

static uint32_t isqrt32(uint32_t x)
{
	uint32_t r = 0, b = 1u << 30;
	while (b > x) b >>= 2;
	while (b) {
		if (x >= r + b) { x -= r + b; r = (r >> 1) + b; }
		else r >>= 1;
		b >>= 2;
	}
	return r;
}

static inline int mul12(int a, int b) { return (a * b) >> 12; }
static inline int iabs(int v) { return v < 0 ? -v : v; }
static inline int imin(int a, int b) { return a < b ? a : b; }
static inline int imax(int a, int b) { return a > b ? a : b; }

/* Length of a Q12 vector (components up to about +-8). */
static int len3(int x, int y, int z)
{
	return (int)isqrt32((uint32_t)(x * x) + (uint32_t)(y * y) + (uint32_t)(z * z));
}

/* ---- distance functions (Q12, y points down, so "up" is -y) ------------- */

static int sd_cube(int x, int y, int z)
{
	int qx = iabs(x) - 3400, qy = iabs(y) - 3400, qz = iabs(z) - 3400;
	int m = imax(qx, imax(qy, qz));
	if (m <= 0) return m;
	return len3(imax(qx, 0), imax(qy, 0), imax(qz, 0));
}

/* A teapot from four simple shapes:
 *   body   flattened ball with a flat base
 *   knob   small ball on top
 *   spout  slanted rod on the +x side, rising outwards
 *   handle ring standing on the -x side (its inner half is inside the body) */
static int sd_teapot(int x, int y, int z)
{
	/* body: ellipsoid, radii 1.0 / 0.78 / 1.0, centre slightly below origin */
	int by = y - 400;
	int d = ((len3(x, (by * 21) >> 4, z) - F12) * 25) >> 5;
	d = imax(d, by - 2500);                       /* flat base            */

	/* knob */
	d = imin(d, len3(x, y + 3250, z) - 700);

	/* spout: from a = (0.75, 0.30) to b = (1.70, -0.50), radius 0.15 */
	{
		int pax = x - 3072, pay = y - 1229;
		const int bax = 3891, bay = -3277;        /* b - a                */
		int h = (pax * bax + pay * bay) >> 12;    /* dot(pa, ba)          */
		h = (h * 2594) >> 12;                     /* / dot(ba, ba)        */
		if (h < 0) h = 0;
		if (h > F12) h = F12;
		d = imin(d, len3(pax - mul12(bax, h), pay - mul12(bay, h), z) - 610);
	}

	/* handle: ring of radius 0.50, thickness 0.11, centre (-0.98, 0.05) */
	{
		int r = len3(x + 4014, y - 205, 0) - 2048;
		d = imin(d, len3(r, z, 0) - 450);
	}
	return d;
}

static int sdf(int x, int y, int z)
{
	return shape == 2 ? sd_cube(x, y, z) : sd_teapot(x, y, z);
}

/* ---- teapot drawn as lines ----------------------------------------------- */

static int Rm[3][3];                       /* object -> world rotation, Q12  */

static int get_px(int x, int y)
{
	int v = 0;
	for (int k = 0; k < 6; k++)
		v |= ((gray_back[k + 2][x] >> y) & 1) << k;
	return v;
}

/* Light the pixel to at least this level (0..63). */
static void plot(int x, int y, int level)
{
	if (x < 0 || x >= LED_COLS || y < 0 || y >= LED_ROWS || level <= 0)
		return;
	if (level > 63) level = 63;
	if (level <= get_px(x, y))
		return;
	for (int k = 0; k < 6; k++) {
		if (level & (1 << k)) gray_back[k + 2][x] |= 1u << y;
		else                  gray_back[k + 2][x] &= ~(1u << y);
	}
}

/* Line between two screen points (Q8 pixels), smoothed: at each step the
 * brightness is shared between the two pixels the line passes between. */
static void line(int x0, int y0, int x1, int y1, int level)
{
	int dx = x1 - x0, dy = y1 - y0;
	if (iabs(dx) >= iabs(dy)) {
		if (dx < 0) { int t = x0; x0 = x1; x1 = t; t = y0; y0 = y1; y1 = t; dx = -dx; dy = -dy; }
		for (int xi = (x0 + 128) >> 8; xi <= (x1 + 127) >> 8; xi++) {
			int y = dx ? y0 + dy * ((xi << 8) - x0) / dx : y0;
			int f = y & 255;
			plot(xi, y >> 8, (level * (256 - f)) >> 8);
			plot(xi, (y >> 8) + 1, (level * f) >> 8);
		}
	} else {
		if (dy < 0) { int t = x0; x0 = x1; x1 = t; t = y0; y0 = y1; y1 = t; dx = -dx; dy = -dy; }
		for (int yi = (y0 + 128) >> 8; yi <= (y1 + 127) >> 8; yi++) {
			int x = x0 + dx * ((yi << 8) - y0) / dy;
			int f = x & 255;
			plot(x >> 8, yi, (level * (256 - f)) >> 8);
			plot((x >> 8) + 1, yi, (level * f) >> 8);
		}
	}
}

static int roll_s, roll_c = 1024;          /* the camera's turn about its own axis, Q10 */

/* Turn an object point (Q12) into a screen point (Q8) and a depth. */
static void project(int x, int y, int z, int *sx, int *sy, int *depth)
{
	int wx = (Rm[0][0] * x + Rm[0][1] * y + Rm[0][2] * z) >> 12;
	int wy = (Rm[1][0] * x + Rm[1][1] * y + Rm[1][2] * z) >> 12;
	int wz = (Rm[2][0] * x + Rm[2][1] * y + Rm[2][2] * z) >> 12;
	int d = wz + wire_dist;
	int px = (wx * FOCAL_PX * 64) / (d >> 2);
	int py = ((wy + WIRE_SHIFT) * FOCAL_PX * 64) / (d >> 2);
	/* the camera turns steadily about the direction it looks in */
	*sx = (LED_COLS - 1) * 128 + ((roll_c * px - roll_s * py) >> 10);
	*sy = (LED_ROWS - 1) * 128 + ((roll_s * px + roll_c * py) >> 10);
	*depth = wz;
}

static int pen_x, pen_y, pen_z, pen_down;

/* Draw from the previous point to this one. Nearer lines are brighter. */
static void line_to(int x, int y, int z)
{
	int sx, sy, sz;
	project(x, y, z, &sx, &sy, &sz);
	if (pen_down) {
		int mid = (sz + pen_z) / 2;                 /* about -1.8 .. 1.8  */
		int level = WIRE_NEAR - ((mid + 7400) * (WIRE_NEAR - WIRE_FAR)) / 14800;
		if (level < WIRE_FAR) level = WIRE_FAR;
		if (level > WIRE_NEAR) level = WIRE_NEAR;
		line(pen_x, pen_y, sx, sy, level);
	}
	pen_x = sx; pen_y = sy; pen_z = sz; pen_down = 1;
}

/* Outline of the pot: radius and height (Q12, up is -y) from knob to base. */
static const int16_t profile[][2] = {
	{    0, -4000 }, {  620, -3700 }, {  450, -3250 }, { 1900, -2950 },
	{ 2870, -2250 }, { 3900, -1000 }, { 4096,   300 }, { 3600,  1900 },
	{ 3070,  2870 },
};
#define PROFILE_N ((int)(sizeof(profile) / sizeof(profile[0])))
static const int8_t ring_at[] = { 4, 6, 8 };        /* rim, belly, base    */
static const int16_t spout[][2] = {                 /* x, y in the z=0 plane */
	{ 3700,  1500 }, { 5500,   600 }, { 6960, -2050 },
	{ 6350, -2050 }, { 5300,  -600 }, { 3950,  -400 },
};
static const int16_t handle[][2] = {
	{ -3700, -1250 }, { -5500, -1650 }, { -6550,  -400 },
	{ -6150,  1250 }, { -3900,  1650 },
};

static void render_wire(void)
{
	memset(gray_back, 0, sizeof(gray_back));

	/* six outlines round the pot */
	for (int m = 0; m < 6; m++) {
		uint32_t a = m * (65536 / 6);
		int s = isin16(a) << 2, c = isin16(a + 16384) << 2;
		pen_down = 0;
		for (int i = 0; i < PROFILE_N; i++)
			line_to(mul12(profile[i][0], c), profile[i][1], mul12(profile[i][0], s));
	}
	/* rings */
	for (unsigned r = 0; r < sizeof(ring_at); r++) {
		int rad = profile[ring_at[r]][0], y = profile[ring_at[r]][1];
		pen_down = 0;
		for (int i = 0; i <= 16; i++) {
			uint32_t a = i * 4096;
			line_to(mul12(rad, isin16(a + 16384) << 2), y, mul12(rad, isin16(a) << 2));
		}
	}
	/* spout and handle */
	pen_down = 0;
	for (unsigned i = 0; i < sizeof(spout) / sizeof(spout[0]); i++)
		line_to(spout[i][0], spout[i][1], 0);
	pen_down = 0;
	for (unsigned i = 0; i < sizeof(handle) / sizeof(handle[0]); i++)
		line_to(handle[i][0], handle[i][1], 0);

	gray_publish();
}

static void render(void)
{
	/* R = Rx(tilt) * Ry(spin), Q12. v_object = R^T * v_world. The cube also
	 * tumbles about x; the teapot keeps a fixed lean so its lid stays up. */
	uint32_t ax = shape == 2 ? (ang * 5) / 8
	            : (uint32_t)((TILT_AMP * isin16(ph_tilt)) >> 10);
	wire_dist = WIRE_DIST + ((WIRE_DIST_AMP * isin16(ph_dolly)) >> 10);
	int sy = isin16(ang) << 2, cy = isin16(ang + 16384) << 2;
	int sx = isin16(ax) << 2,  cx = isin16(ax + 16384) << 2;
	int R[3][3] = {
		{ cy,             0,  sy             },
		{ mul12(sx, sy),  cx, -mul12(sx, cy) },
		{ -mul12(cx, sy), sx, mul12(cx, cy)  },
	};
	if (shape == 0) {
		memcpy(Rm, R, sizeof(Rm));
		render_wire();
		return;
	}
#define TO_OBJ(o, vx, vy, vz) do { \
		(o)[0] = (R[0][0] * (vx) + R[1][0] * (vy) + R[2][0] * (vz)) >> 12; \
		(o)[1] = (R[0][1] * (vx) + R[1][1] * (vy) + R[2][1] * (vz)) >> 12; \
		(o)[2] = (R[0][2] * (vx) + R[1][2] * (vy) + R[2][2] * (vz)) >> 12; \
	} while (0)

	/* Camera on the -z axis looking at the object; screen y points down.
	 * Light: from the upper left, in front (unit vector from the surface
	 * towards the light). */
	int o[3], L[3];
	TO_OBJ(o, 0, 0, -CAM_DIST);
	TO_OBJ(L, -1954, -2732, -2343);

	int oo = (o[0] * o[0] + o[1] * o[1] + o[2] * o[2]) >> 12;
	int cterm = oo - BOUND_R2;

	memset(gray_back, 0, sizeof(gray_back));

	for (int px = 0; px < LED_COLS; px++) {
		for (int py = 0; py < LED_ROWS; py++) {
			/* Ray through the pixel centre, normalised. Half-pitch units
			 * keep the centre of the panel between the middle LEDs. */
			int wx = 2 * px - (LED_COLS - 1);
			int wy = 2 * py - (LED_ROWS - 1);
			int wz = 2 * FOCAL_PX;
			int len = (int)isqrt32((uint32_t)(wx * wx + wy * wy + wz * wz) << 8); /* Q4 */
			int d[3];
			TO_OBJ(d, (wx << 16) / len, (wy << 16) / len, (wz << 16) / len);

			/* Bounding sphere: |o + t d|^2 = r^2 */
			int b = (o[0] * d[0] + o[1] * d[1] + o[2] * d[2]) >> 12;
			int disc = mul12(b, b) - cterm;
			if (disc <= 0)
				continue;
			int sq = (int)isqrt32((uint32_t)disc << 12);
			int t = -b - sq, t_end = -b + sq;

			/* Sphere tracing; remember the closest approach. */
			int hit = 0, best = 1 << 30, bp[3] = { 0, 0, 0 };
			for (int n = 0; n < MAX_STEPS && t < t_end; n++) {
				int p0 = o[0] + mul12(t, d[0]);
				int p1 = o[1] + mul12(t, d[1]);
				int p2 = o[2] + mul12(t, d[2]);
				int dist = sdf(p0, p1, p2);
				if (dist < best) {
					best = dist;
					bp[0] = p0; bp[1] = p1; bp[2] = p2;
				}
				if (dist < HIT_EPS) { hit = 1; break; }
				t += dist;
			}

			/* Pixel footprint at that depth; a near miss covers part of it. */
			int foot = CAM_DIST / FOCAL_PX;
			int cover;
			if (hit) cover = F12;
			else if (best < foot) cover = ((foot - best) << 12) / foot;
			else continue;

			/* Surface normal = direction in which the distance grows,
			 * from four samples around the point. */
			const int e = NORMAL_EPS;
			int f0 = sdf(bp[0] + e, bp[1] - e, bp[2] - e);
			int f1 = sdf(bp[0] - e, bp[1] - e, bp[2] + e);
			int f2 = sdf(bp[0] - e, bp[1] + e, bp[2] - e);
			int f3 = sdf(bp[0] + e, bp[1] + e, bp[2] + e);
			int nx = f0 - f1 - f2 + f3;
			int ny = -f0 - f1 + f2 + f3;
			int nz = -f0 + f1 - f2 + f3;
			int nl = len3(nx, ny, nz);
			if (nl < 1) nl = 1;
			int ndl = (nx * L[0] + ny * L[1] + nz * L[2]) / nl;   /* Q12 */
			if (ndl < 0) ndl = 0;
			if (ndl > F12) ndl = F12;

			int level = AMBIENT + (((63 - AMBIENT) * ndl) >> 12);
			level = (level * cover + F12 / 2) >> 12;
			if (level > 63) level = 63;

			uint16_t bit = 1u << py;
			for (int k = 0; k < 6; k++)
				if (level & (1 << k)) gray_back[k + 2][px] |= bit;
		}
	}
	gray_publish();
}

static void march_frame(void)
{
	/* Turn by the time that really passed, so the spin speed does not
	 * depend on how long a frame takes to draw. */
	uint32_t now = TMOS_GetSystemClock();
	if (spinning) {
		uint32_t dt = (now - last_clock) << 16;
		ang      += dt / TURN_TICKS;
		ph_dolly += dt / DOLLY_TICKS;
		ph_tilt  += dt / TILT_TICKS;
		ph_roll  += dt / ROLL_TICKS;
		/* it leans to one side and the other, 40 degrees at most: the
		 * teapot is never seen upside down */
		uint32_t lean = (uint32_t)(isin16(ph_roll) * 7);
		roll_s = isin16(lean); roll_c = isin16(lean + 16384);
	}
	last_clock = now;
	render();
}

static void march_stop(void) { fx_stop(); }
static void on_spin_toggle(void) { spinning = !spinning; }
static void on_shape_toggle(void) { shape = (shape + 1) % 3; }
static void to_road(void) { march_stop(); road_start(); }
static void march_exit(void)
{
	march_stop();
	gray_off();
	return_to_menu();
}

void march_init(void) { }

void march_start(void)
{
	spinning = 1;
	last_clock = TMOS_GetSystemClock();
	gray_on();
	render();

	btn_onOnePress(KEY1, on_spin_toggle);
	btn_onLongPress(KEY1, on_shape_toggle);
	btn_onOnePress(KEY2, to_road);
	btn_onLongPress(KEY2, march_exit);

	fx_start(march_frame, FRAME_MS);
}
