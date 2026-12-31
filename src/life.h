#ifndef __LIFE_H__
#define __LIFE_H__

#include <stdint.h>
#include "leddrv.h"

void life_init(void);
void life_start(uint16_t *fb);

void march_init(void);
void march_start(void);

void road_init(void);
void road_start(void);

void roto_init(void);
void roto_start(void);
uint32_t roto_tour_ticks(void);

void cal_start(void);
void swarm_start(void);
void gasket_start(void);
void sponge_start(void);
void ship_start(void);
void skim_start(void);
void bulb_start(void);
void mandel_start(void);
void fluid_start(void);
void link_start(void);
void mem_paint(void);
void wdog_arm(int on);
void frame_begins(void);
void prof(int i);
void julia_start(void);
void rocket_start(void);
void hole_start(void);
uint32_t rocket_ticks(void);
uint32_t link_pass_ticks(void);
int  mandel_tour(uint32_t ticks);
void show_start(void);
void show_stop(void);
extern int bulb_twist, bulb_scale, bulb_inv;
extern int sponge_finite;

/* The Menger sponge renderer of sponge.c, shared with ship.c. */
struct sponge_light {
	uint32_t pos[3];                       /* 65536 = one cube               */
	int      power;                        /* 0..256; 0: off                 */
	int      reach2;                       /* (distance of half strength)^2, 512 = one cube */
	int      ambient;                      /* 0..255: light on walls facing away */
};
struct sponge_view {
	uint32_t pos[3];
	int      fwd[3], right[3], up[3];      /* Q10 */
	struct sponge_light light[5];
	int      finite;                       /* 1: a single cube; 2: the warping ball */
};
void sponge_render(const struct sponge_view *vw);
int  sponge_dist(uint32_t x, uint32_t y, uint32_t z);


/* 256-step brightness display (life.c). Draw a frame into gray_back: a pixel
 * of brightness 0..255 (proportional to light output) has bit b of that
 * number in gray_back[b][x] bit y. gray_publish() shows it. Code that works
 * in 64 steps writes its six bits to planes 2..7. */
extern uint16_t gray_back[8][LED_COLS];
void gray_on(void);
void gray_off(void);
void gray_publish(void);
void *life_lend_grid(void);
void gray_cal(const uint8_t *p);
void gray_fill(const uint8_t *p);

/* One shared timer task for Teapot, Road, Picture and the later ones (the system only has room
 * for a few tasks): call frame() every ms milliseconds until fx_stop(). */
void fx_start(void (*frame)(void), int ms);
void fx_stop(void);

/* Sine in Q10 of a 16-bit angle (65536 = one turn). */
int isin16(uint32_t a);

#endif /* __LIFE_H__ */
