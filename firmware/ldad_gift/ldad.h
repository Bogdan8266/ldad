#ifndef LDAD_H
#define LDAD_H

#include <avr/io.h>
#include <util/delay.h>
#include <stdint.h>

#define NUM_MODES 15U
#define POV_MODE_BODYA   6U
#define POV_MODE_VALERIA 7U
#define POV_MODE_LOVE    8U
#define IS_POV_MODE(m)   ((m) >= POV_MODE_BODYA && (m) <= POV_MODE_LOVE)

#define LIS3DH_ADDR 0x19U

/* Shared 7-bit brightness array (0..124, temporally dithered over 4 frames) */
extern uint8_t bright[30];

/* LED clockwise table (D1..D30) */
typedef struct {
    uint8_t a;
    uint8_t k;
} led_pair_t;

extern const led_pair_t leds[30];
extern const int8_t tx[30];
extern const int8_t ty[30];

/* Hardware & display primitives (defined in main.c) */
void leds_all_off(void);
void render_bcm_frame(uint8_t dither_phase);
void drive_pov_col(uint8_t col_mask);
uint8_t lis3dh_read_xyz(int16_t *ax, int16_t *ay, int16_t *az);
uint8_t lis3dh_set_odr_400hz(uint8_t enable_400);

/* Effects & menu (defined in effects.c) */
void effect_init(uint8_t mode);
void effect_tick(uint8_t mode);
void effect_pov_step(uint8_t mode, uint8_t (*check_touch_fn)(void));
void menu_render(uint8_t sel, uint8_t anim_tick);
void menu_transition_enter(uint8_t sel, uint8_t from_mode);
void menu_transition_exit(uint8_t sel, uint8_t to_mode);
void sleep_transition_fade(uint8_t from_mode);
void sleep_transition_manual(uint8_t from_mode);
void wake_transition_from_touch(uint8_t wake_ch, uint8_t to_mode);

#endif /* LDAD_H */
