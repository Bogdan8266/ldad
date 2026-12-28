#include "ldad.h"

/* 32-entry quarter-wave sine table (0..255) for smooth breathing */
static const uint8_t sin_q[32] = {
      0,  12,  25,  37,  50,  62,  74,  86,
     98, 109, 120, 131, 142, 152, 162, 171,
    180, 189, 197, 205, 212, 219, 225, 231,
    236, 240, 244, 247, 250, 252, 254, 255
};

static uint8_t sin128(uint8_t idx) {
    uint8_t p = idx & 127U;
    if (p < 32U) {
        return sin_q[p];
    } else if (p < 64U) {
        return sin_q[63U - p];
    } else if (p < 96U) {
        return (uint8_t)(255U - sin_q[p - 64U]);
    } else {
        return (uint8_t)(255U - sin_q[127U - p]);
    }
}

/* Smooth raised-cosine breath: phase 0..127 -> 0..255 -> gamma 0..124 */
static uint8_t breath_gamma(uint8_t phase128) {
    /* Shifted sine: 0 -> 0, 64 -> 255, 127 -> 0 */
    uint8_t val = (phase128 < 64U)
        ? ((phase128 < 32U) ? (uint8_t)(127U - (sin_q[31U - phase128] >> 1)) : (uint8_t)(128U + (sin_q[phase128 - 32U] >> 1)))
        : ((phase128 < 96U) ? (uint8_t)(128U + (sin_q[95U - phase128] >> 1)) : (uint8_t)(127U - (sin_q[phase128 - 96U] >> 1)));
    /* Quadratic gamma into 0..124 */
    uint16_t sq = (uint16_t)val * (uint16_t)val;
    return (uint8_t)((sq * 124UL) >> 16);
}

static uint16_t abs16(int16_t v) {
    return (v < 0) ? (uint16_t)(-v) : (uint16_t)v;
}

static uint16_t lfsr = 0xACE1U;
static uint8_t rand8(void) {
    uint16_t bit = ((lfsr >> 0) ^ (lfsr >> 2) ^ (lfsr >> 3) ^ (lfsr >> 5)) & 1U;
    lfsr = (lfsr >> 1) | (bit << 15);
    return (uint8_t)(lfsr & 0xFFU);
}

/* --- Shared Effect State --- */
static uint16_t tick_cnt = 0;

/* Pulse / Shimmer state */
static uint8_t led_phase[30];
static uint8_t led_speed[30];

/* Liquid physics state */
static int16_t fluid[30];
static int16_t vel[30];
static int16_t flow[30];
static int16_t gx, gy, gz;
static uint16_t energy;
static uint8_t liq_awake;

/* Comet / Firefly / Sparkle state */
static int8_t comet_pos;
static int8_t comet_dir;
typedef struct {
    uint8_t idx;
    uint8_t age;
    uint8_t max_age;
    uint8_t peak;
} firefly_t;
static firefly_t ff[6];
static uint8_t spark_heat[30];

/* Gravity jewel & halo state */
static int16_t jewel_pos16; /* 0..29*256 */
static int16_t jewel_vel;
static uint16_t halo_pos16 = 0;

/* --- Mode 0: Stepped 4-Level Pulse --- */
static void tick_stepped_pulse(void) {
    static const uint8_t levels[8] = { 0, 8, 28, 64, 124, 64, 28, 8 };
    uint8_t step = (uint8_t)((tick_cnt / 11U) & 7U);
    uint8_t b = levels[step];
    for (uint8_t i = 0; i < 30; i++) {
        bright[i] = b;
    }
}

/* --- Mode 1: Ultra-Smooth Gamma Breath --- */
static void tick_smooth_pulse(void) {
    /* 180 ticks = ~3.6 s period */
    uint8_t ph = (uint8_t)(((uint32_t)(tick_cnt % 180U) * 128UL) / 180UL);
    uint8_t b = breath_gamma(ph);
    if (b < 2U) {
        b = 2U; /* Subtle ember floor so it never vanishes awkwardly */
    }
    for (uint8_t i = 0; i < 30; i++) {
        bright[i] = b;
    }
}

/* --- Mode 2: Shimmering Per-LED Pulse --- */
static void tick_shimmer_pulse(void) {
    uint8_t ph = (uint8_t)(((uint32_t)(tick_cnt % 200U) * 128UL) / 200UL);
    uint8_t base_b = breath_gamma(ph);
    if (base_b < 8U) {
        base_b = 8U;
    }
    for (uint8_t i = 0; i < 30; i++) {
        led_phase[i] = (uint8_t)((led_phase[i] + led_speed[i]) & 127U);
        int16_t mod = (int16_t)breath_gamma(led_phase[i]) - 62; /* -62..+62 */
        int16_t val = (int16_t)base_b + (mod >> 1);
        if (val < 2) { val = 2; }
        if (val > 124) { val = 124; }
        bright[i] = (uint8_t)val;
    }
}

/* --- Modes 3, 4, 5: Viscous Liquid Physics (Water, Honey, Thick Lava) --- */
static void liquid_init(void) {
    for (uint8_t i = 0; i < 30; i++) {
        fluid[i] = 256;
        vel[i] = 0;
        bright[i] = 0;
    }
    int16_t ax = 0, ay = 0, az = 512;
    if (lis3dh_read_xyz(&ax, &ay, &az)) {
        gx = ax;
        gy = ay;
        gz = az;
    } else {
        gx = 0;
        gy = 0;
        gz = 512;
    }
    energy = 0;
    liq_awake = 0;
}

static void tick_liquid(uint8_t visc_mode) {
    /* visc_mode: 0 = thin water, 1 = honey, 2 = thick lava */
    int16_t ax = 0, ay = 0, az = 0;
    if (!lis3dh_read_xyz(&ax, &ay, &az)) {
        return;
    }

    gx += (ax - gx) >> 4;
    gy += (ay - gy) >> 4;
    gz += (az - gz) >> 4;

    int16_t dx = ax - gx;
    int16_t dy = ay - gy;
    int16_t dz = az - gz;
    uint16_t mag = abs16(dx) + abs16(dy) + abs16(dz);

    /* Strict noise deadzone (~0.12g) so still board stays 100% dark */
    const uint16_t deadzone = 60U;
    uint16_t target = 0;
    if (mag > deadzone) {
        uint32_t boost = (uint32_t)(mag - deadzone) * 6UL;
        target = (boost > 1024UL) ? 1024U : (uint16_t)boost;
    }

    if (target > energy) {
        uint16_t diff = target - energy;
        uint16_t step = (visc_mode == 2U) ? (diff >> 3) : (diff >> 2);
        if (step == 0) { step = 1; }
        energy += step;
    } else if (energy > 0) {
        uint16_t drop = (visc_mode == 0U) ? ((energy >> 5) + 2U)
                      : (visc_mode == 1U) ? ((energy >> 6) + 2U)
                      : ((energy >> 6) + 1U);
        energy = (energy > drop) ? (energy - drop) : 0U;
    }

    if (!liq_awake) {
        if (energy >= 36U) {
            liq_awake = 1;
        }
    } else {
        if (energy <= 18U) {
            liq_awake = 0;
        }
    }

    int16_t g_scale = (energy > 140U) ? (int16_t)((energy - 140U) >> 3) : 0;
    int16_t push = (visc_mode == 0U) ? 4 : (visc_mode == 1U) ? 3 : 2;
    int16_t fx = -(dx * push) - (int16_t)(((int32_t)gx * g_scale) >> 9);
    int16_t fy = -(dy * push) - (int16_t)(((int32_t)gy * g_scale) >> 9);

    int32_t damp = (visc_mode == 0U) ? 15L : (visc_mode == 1U) ? 13L : 10L;
    uint8_t press_shift = (visc_mode == 0U) ? 5U : (visc_mode == 1U) ? 4U : 3U;
    uint8_t adv_shift = (visc_mode == 2U) ? 10U : 9U;

    for (uint8_t i = 0; i < 30; i++) {
        uint8_t nxt = (uint8_t)((i + 1U == 30U) ? 0U : (i + 1U));
        int16_t tang = (int16_t)(((int32_t)fx * tx[i] + (int32_t)fy * ty[i]) >> 10);
        int16_t press = (fluid[i] - fluid[nxt]) >> press_shift;
        int16_t v = (int16_t)(((int32_t)vel[i] * damp) >> 4) + tang + press;
        if (v > 220) { v = 220; }
        if (v < -220) { v = -220; }
        vel[i] = v;
    }

    for (uint8_t i = 0; i < 30; i++) {
        uint8_t nxt = (uint8_t)((i + 1U == 30U) ? 0U : (i + 1U));
        int16_t v = vel[i];
        int16_t f = 0;
        if (v > 0 && fluid[i] > 0) {
            f = (int16_t)(((int32_t)fluid[i] * v) >> adv_shift);
            int16_t half = fluid[i] >> 1;
            if (f > half) { f = half; }
        } else if (v < 0 && fluid[nxt] > 0) {
            f = (int16_t)(((int32_t)fluid[nxt] * v) >> adv_shift);
            int16_t half = fluid[nxt] >> 1;
            if (-f > half) { f = -half; }
        }
        flow[i] = f;
    }

    for (uint8_t i = 0; i < 30; i++) {
        uint8_t nxt = (uint8_t)((i + 1U == 30U) ? 0U : (i + 1U));
        fluid[i] -= flow[i];
        fluid[nxt] += flow[i];
    }

    if (energy < 180U) {
        for (uint8_t i = 0; i < 30; i++) {
            if (fluid[i] > 256) {
                fluid[i] -= ((fluid[i] - 256) >> 4) + 1;
            } else if (fluid[i] < 256) {
                fluid[i] += ((256 - fluid[i]) >> 4) + 1;
            }
        }
    }

    if (!liq_awake) {
        for (uint8_t i = 0; i < 30; i++) {
            bright[i] = 0;
        }
        return;
    }

    if (energy < 180U) {
        /* Gentle movement: all 30 LEDs barely glowing (2..10 out of 124) */
        uint8_t dim = (uint8_t)(2U + ((energy - 18U) * 8U) / 162U);
        if (dim > 10U) { dim = 10U; }
        for (uint8_t i = 0; i < 30; i++) {
            uint16_t b = (uint16_t)(((uint32_t)dim * (uint16_t)(fluid[i] > 0 ? fluid[i] : 0)) >> 8);
            if (b == 0U && fluid[i] > 64) { b = 1U; }
            if (b > 124U) { b = 124U; }
            bright[i] = (uint8_t)b;
        }
    } else {
        /* Brisk shake: empty LEDs turn OFF, dense liquid shines brightly up to 124 */
        int16_t cut = (int16_t)(((uint32_t)(energy - 180U) * 210UL) >> 10);
        uint16_t gain = (uint16_t)(16U + ((energy - 180U) >> 3));
        for (uint8_t i = 0; i < 30; i++) {
            int16_t excess = fluid[i] - cut;
            if (excess <= 0) {
                bright[i] = 0;
            } else {
                uint32_t b = ((uint32_t)excess * gain) >> 8;
                if (b == 0UL) { b = 1UL; }
                if (b > 124UL) { b = 124UL; }
                bright[i] = (uint8_t)b;
            }
        }
    }
}

/* --- Modes 6, 7, 8: POV Air-Writing ("БОДЯ", "ВАЛЕРІЯ", "LOVE") --- */
/* 5x7/6x7 Cyrillic "БОДЯ" (bit 0 = top D8 .. bit 6 = bottom D14), 2-column spacing */
static const uint8_t pov_cols_bodya[28] = {
    /* Б (6) */ 0x7FU, 0x49U, 0x49U, 0x49U, 0x49U, 0x31U, 0x00U, 0x00U,
    /* О (6) */ 0x3EU, 0x41U, 0x41U, 0x41U, 0x41U, 0x3EU, 0x00U, 0x00U,
    /* Д (5) */ 0x60U, 0x3FU, 0x21U, 0x3FU, 0x60U, 0x00U, 0x00U,
    /* Я (5) */ 0x46U, 0x29U, 0x19U, 0x09U, 0x7FU
};

/* Cyrillic "ВАЛЕРІЯ" with widened early letters and 1-column spaces */
static const uint8_t pov_cols_valeria[36] = {
    /* В (5) */ 0x7FU, 0x49U, 0x49U, 0x49U, 0x36U, 0x00U,
    /* А (5) */ 0x7EU, 0x09U, 0x09U, 0x09U, 0x7EU, 0x00U,
    /* Л (5) */ 0x60U, 0x1FU, 0x01U, 0x01U, 0x7FU, 0x00U,
    /* Е (4) */ 0x7FU, 0x49U, 0x49U, 0x41U, 0x00U,
    /* Р (4) */ 0x7FU, 0x09U, 0x09U, 0x06U, 0x00U,
    /* І (3) */ 0x41U, 0x7FU, 0x41U, 0x00U,
    /* Я (4) */ 0x46U, 0x29U, 0x19U, 0x7FU
};

/* 5x7/6x7 "LOVE" with widened L and 2-column spaces */
static const uint8_t pov_cols_love[27] = {
    /* L (6) */ 0x7FU, 0x40U, 0x40U, 0x40U, 0x40U, 0x40U, 0x00U, 0x00U,
    /* O (5) */ 0x3EU, 0x41U, 0x41U, 0x41U, 0x3EU, 0x00U, 0x00U,
    /* V (5) */ 0x1FU, 0x20U, 0x40U, 0x20U, 0x1FU, 0x00U, 0x00U,
    /* E (5) */ 0x7FU, 0x49U, 0x49U, 0x49U, 0x41U
};

#define POV_MAX_OFF       5U
#define POV_TRIG_POS      680
#define POV_TRIG_NEG     -580
#define POV_PEAK_DROP     120
#define POV_POLL_TICKS    49U     /* ~2.5 ms @ 51.2 us/tick (~400 Hz) */
#define POV_FRAME_TICKS   390U    /* ~20 ms slice */
#define POV_TIMEOUT_TICKS 18000U  /* ~920 ms inactivity */

/* Half-column X-offsets for D8..D14 curve compensation on left side of heart */
static const uint8_t pov_row_sub_off[7] = { 0U, 0U, 0U, 1U, 2U, 4U, 5U };

static uint8_t pov_get_skewed_sub(uint8_t sub_idx, const uint8_t *cols, uint8_t num_cols) {
    uint8_t mask = 0;
    int16_t max_sub = (int16_t)num_cols * 2;
    for (uint8_t r = 0; r < 7U; r++) {
        int16_t src_sub = (int16_t)sub_idx - (int16_t)POV_MAX_OFF + (int16_t)pov_row_sub_off[r];
        if (src_sub >= 0 && src_sub < max_sub) {
            uint8_t col = (uint8_t)((uint16_t)src_sub >> 1);
            if (cols[col] & (uint8_t)(1U << r)) {
                mask |= (uint8_t)(1U << r);
            }
        }
    }
    return mask;
}

static uint8_t pov_idle_mask_for_mode(uint8_t mode) {
    if (mode == POV_MODE_VALERIA) { return 0x49U; } /* 3 dots: D8, D11, D14 */
    if (mode == POV_MODE_LOVE)    { return 0x55U; } /* 4 dots: D8, D10, D12, D14 */
    return 0x41U;                                   /* 2 dots: D8, D14 */
}

static int16_t pov_gx = 0;
static uint8_t pov_state = 0;       /* 0 = WAIT_POS, 1 = TRACK_POS_PEAK, 2 = WAIT_NEG */
static int16_t pov_peak_dx = 0;
static uint16_t pov_peak_t = 0;
static uint16_t pov_last_pos_t = 0;
static uint16_t pov_last_wave_t = 0;
static uint8_t pov_have_pos = 0;
static uint8_t pov_period_locked = 0;
static uint16_t pov_half_ticks = 3500U; /* ~180 ms default half-swing */

void effect_pov_step(uint8_t mode, uint8_t (*check_touch_fn)(void)) {
    const uint8_t *cols = pov_cols_bodya;
    uint8_t num_cols = 28U;
    uint8_t lead_pct = 26U;
    uint8_t draw_pct = 54U;
    if (mode == POV_MODE_VALERIA) {
        cols = pov_cols_valeria;
        num_cols = 36U;
        lead_pct = 22U;
        draw_pct = 62U;
    } else if (mode == POV_MODE_LOVE) {
        cols = pov_cols_love;
        num_cols = 27U;
    }
    uint8_t idle_mask = pov_idle_mask_for_mode(mode);
    uint8_t total_subs = (uint8_t)(num_cols * 2U + POV_MAX_OFF);

    uint16_t slice_end = (uint16_t)(TCA0.SINGLE.CNT + POV_FRAME_TICKS);

    while ((int16_t)(TCA0.SINGLE.CNT - slice_end) < 0) {
        uint16_t sample_end = (uint16_t)(TCA0.SINGLE.CNT + POV_POLL_TICKS);
        int16_t ax = 0, ay = 0, az = 0;
        if (!lis3dh_read_xyz(&ax, &ay, &az)) {
            _delay_ms(2);
            continue;
        }

        pov_gx += (ax - pov_gx) >> 6;
        int16_t dx = ax - pov_gx;
        uint16_t now = TCA0.SINGLE.CNT;

        if (pov_state == 0U) {
            if (pov_have_pos && (uint16_t)(now - pov_last_pos_t) > POV_TIMEOUT_TICKS) {
                pov_have_pos = 0U;
                pov_period_locked = 0U;
            }
            if (dx > POV_TRIG_POS) {
                pov_state = 1U;
                pov_peak_dx = dx;
                pov_peak_t = now;
            }
        } else if (pov_state == 1U) {
            if (dx > pov_peak_dx) {
                pov_peak_dx = dx;
                pov_peak_t = now;
            } else if (dx < (pov_peak_dx - POV_PEAK_DROP) ||
                       (uint16_t)(now - pov_peak_t) > 600U) {
                uint16_t dt = (uint16_t)(pov_peak_t - pov_last_pos_t);
                if (pov_have_pos && dt >= 3200U && dt <= 22000U) {
                    uint16_t half = dt >> 1;
                    if (!pov_period_locked) {
                        pov_half_ticks = half;
                        pov_period_locked = 1U;
                    } else {
                        pov_half_ticks = (uint16_t)(((uint32_t)pov_half_ticks * 2UL + (uint32_t)half) / 3UL);
                    }
                    if (pov_half_ticks < 1600U) { pov_half_ticks = 1600U; }
                    if (pov_half_ticks > 9500U) { pov_half_ticks = 9500U; }
                }
                pov_last_pos_t = pov_peak_t;
                pov_last_wave_t = now;
                pov_have_pos = 1U;

                uint16_t lead_ticks = (uint16_t)(((uint32_t)pov_half_ticks * lead_pct) / 100UL);
                uint16_t draw_ticks = (uint16_t)(((uint32_t)pov_half_ticks * draw_pct) / 100UL);
                uint16_t sub_ticks = draw_ticks / total_subs;
                if (sub_ticks < 10U) { sub_ticks = 10U; }
                if (sub_ticks > 100U) { sub_ticks = 100U; }

                leds_all_off();
                uint16_t draw_start = (uint16_t)(pov_peak_t + lead_ticks);
                while ((int16_t)(TCA0.SINGLE.CNT - draw_start) < 0) {
                }

                uint16_t sub_target = TCA0.SINGLE.CNT;
                for (uint8_t s = 0; s < total_subs; s++) {
                    uint8_t cmask = pov_get_skewed_sub(s, cols, num_cols);
                    uint8_t ph = (uint8_t)(14U + (((uint16_t)s * 36U) / (uint16_t)total_subs));
                    uint8_t spd = (ph < 32U) ? sin_q[ph] : sin_q[63U - ph];
                    uint16_t st = (uint16_t)(((uint32_t)sub_ticks * 224UL) / (uint32_t)spd);
                    if (st < 8U) { st = 8U; }
                    sub_target = (uint16_t)(sub_target + st);
                    do {
                        drive_pov_col(cmask);
                    } while ((int16_t)(TCA0.SINGLE.CNT - sub_target) < 0);
                }
                leds_all_off();

                pov_state = 2U;
                pov_last_wave_t = TCA0.SINGLE.CNT;
                if (check_touch_fn) {
                    (void)check_touch_fn();
                }
                return;
            }
        } else {
            if (dx < POV_TRIG_NEG) {
                pov_state = 0U;
            } else if ((uint16_t)(now - pov_last_wave_t) > POV_TIMEOUT_TICKS) {
                pov_state = 0U;
                pov_have_pos = 0U;
                pov_period_locked = 0U;
            }
        }

        /* Idle beacon only when not waving */
        if (pov_state == 0U && !pov_have_pos) {
            uint8_t ph = (uint8_t)(((uint32_t)(tick_cnt % 60U) * 128UL) / 60UL);
            uint8_t reps = (uint8_t)(1U + (breath_gamma(ph) >> 5));
            for (uint8_t r = 0; r < reps; r++) {
                drive_pov_col(idle_mask);
            }
            leds_all_off();
        }

        while ((int16_t)(TCA0.SINGLE.CNT - sample_end) < 0) {
        }
    }
    tick_cnt++;
}

/* --- Mode 9: Symmetrical Heart Fill & Drain --- */
static void tick_heart_fill(void) {
    /* 120-tick cycle = ~2.4s */
    uint8_t t = (uint8_t)(tick_cnt % 120U);
    for (uint8_t i = 0; i < 30; i++) {
        uint8_t dist = (i <= 15U) ? i : (uint8_t)(30U - i); /* 0..15 */
        int16_t d256 = (int16_t)dist * 256;
        uint8_t b = 2U;

        if (t < 45U) {
            int16_t front = (int16_t)(((uint32_t)t * (15UL * 256UL)) / 44UL);
            int16_t diff = front - d256;
            if (diff >= 256) {
                b = 72U;
            } else if (diff >= 0) {
                b = (uint8_t)(72U + ((256 - diff) >> 3));
            } else if (diff > -256) {
                b = (uint8_t)(((uint32_t)(256 + diff) * 110UL) >> 8);
            }
        } else if (t < 65U) {
            uint8_t p = (uint8_t)(t - 45U);
            uint8_t idx = (p < 10U) ? (uint8_t)(p * 3U) : (uint8_t)((19U - p) * 3U);
            b = (uint8_t)(72U + (sin_q[idx] >> 3));
        } else if (t < 110U) {
            int16_t front = (int16_t)(((uint32_t)(t - 65U) * (15UL * 256UL)) / 44UL);
            int16_t diff = d256 - front;
            if (diff >= 256) {
                b = 72U;
            } else if (diff > 0) {
                b = (uint8_t)(((uint32_t)diff * 72UL) >> 8);
            }
        }
        if (b < 2U) { b = 2U; }
        if (b > 124U) { b = 124U; }
        bright[i] = b;
    }
}

/* --- Mode 8: Dual Shooting Comets --- */
static void tick_comets(void) {
    for (uint8_t i = 0; i < 30; i++) {
        bright[i] = (bright[i] > 18U) ? (uint8_t)(bright[i] - 18U) : 0U;
    }
    if ((tick_cnt & 1U) == 0U) {
        comet_pos += comet_dir;
        if (comet_pos >= 15) {
            comet_pos = 15;
            comet_dir = -1;
        } else if (comet_pos <= 0) {
            comet_pos = 0;
            comet_dir = 1;
        }
    }
    uint8_t r_idx = (uint8_t)comet_pos;
    uint8_t l_idx = (uint8_t)((30U - r_idx) % 30U);
    bright[r_idx] = 124U;
    bright[l_idx] = 124U;
}

/* --- Mode 9: Twinkling Fireflies --- */
static void fireflies_init(void) {
    for (uint8_t i = 0; i < 30; i++) {
        bright[i] = 0;
    }
    for (uint8_t k = 0; k < 6U; k++) {
        ff[k].idx = (uint8_t)(rand8() % 30U);
        ff[k].age = (uint8_t)(k * 7U);
        ff[k].max_age = (uint8_t)(36U + (rand8() & 31U));
        ff[k].peak = (uint8_t)(70U + (rand8() % 54U));
    }
}

static void tick_fireflies(void) {
    for (uint8_t i = 0; i < 30; i++) {
        bright[i] = 0;
    }
    for (uint8_t k = 0; k < 6U; k++) {
        ff[k].age++;
        if (ff[k].age >= ff[k].max_age) {
            ff[k].idx = (uint8_t)(rand8() % 30U);
            ff[k].age = 0;
            ff[k].max_age = (uint8_t)(34U + (rand8() & 31U));
            ff[k].peak = (uint8_t)(65U + (rand8() % 59U));
        }
        uint8_t ph = (uint8_t)(((uint16_t)ff[k].age * 127U) / ff[k].max_age);
        uint8_t b = (uint8_t)(((uint16_t)breath_gamma(ph) * ff[k].peak) / 124U);
        if (b > bright[ff[k].idx]) {
            bright[ff[k].idx] = b;
        }
    }
}

/* --- Mode 10: Gravity Jewel (Rolls to lowest side) --- */
static void tick_gravity_jewel(void) {
    int16_t ax = 0, ay = 0, az = 0;
    if (lis3dh_read_xyz(&ax, &ay, &az)) {
        /* Downward gravity vector in heart plane is (-ax, -ay)? Wait: +Y is down!
         * When upright (+Y down), LIS3DH reads ay ~ -512 or +512 depending on sign.
         * In liquid mode, -gx, -gy pulled fluid DOWN! So use fx = -ax, fy = -ay. */
        int16_t fx = -ax;
        int16_t fy = -ay;
        uint8_t cur = (uint8_t)((jewel_pos16 >> 8) % 30);
        int16_t tang = (int16_t)(((int32_t)fx * tx[cur] + (int32_t)fy * ty[cur]) >> 9);
        jewel_vel = (int16_t)(((int32_t)jewel_vel * 12L) >> 4) + tang;
        if (jewel_vel > 240) { jewel_vel = 240; }
        if (jewel_vel < -240) { jewel_vel = -240; }
        jewel_pos16 += jewel_vel;
        while (jewel_pos16 < 0) { jewel_pos16 += 30 * 256; }
        while (jewel_pos16 >= 30 * 256) { jewel_pos16 -= 30 * 256; }
    }

    for (uint8_t i = 0; i < 30; i++) {
        bright[i] = 0;
    }

    int16_t center = jewel_pos16;
    for (uint8_t i = 0; i < 30; i++) {
        int16_t d = (int16_t)(i * 256) - center;
        if (d > 15 * 256) { d -= 30 * 256; }
        if (d < -15 * 256) { d += 30 * 256; }
        uint16_t ad = abs16(d);
        if (ad < 640U) {
            uint8_t b = (uint8_t)(124U - (uint8_t)((ad * 124UL) / 640UL));
            bright[i] = b;
        }
    }
}

/* --- Mode 11: Shake Sparkles --- */
static void tick_sparkles(void) {
    int16_t ax = 0, ay = 0, az = 0;
    if (lis3dh_read_xyz(&ax, &ay, &az)) {
        gx += (ax - gx) >> 4;
        gy += (ay - gy) >> 4;
        gz += (az - gz) >> 4;
        uint16_t mag = abs16(ax - gx) + abs16(ay - gy) + abs16(az - gz);
        if (mag > 90U) {
            uint8_t spawns = (mag > 400U) ? 4U : 2U;
            for (uint8_t s = 0; s < spawns; s++) {
                uint8_t idx = (uint8_t)(rand8() % 30U);
                spark_heat[idx] = 124U;
            }
        }
    }

    for (uint8_t i = 0; i < 30; i++) {
        if (spark_heat[i] > 5U) {
            spark_heat[i] -= 5U;
        } else {
            spark_heat[i] = 0U;
        }
        bright[i] = (spark_heat[i] > 3U) ? spark_heat[i] : 3U;
    }
}

/* --- Mode 14: Smooth 360 Orbiting Halo --- */
static void tick_orbit_halo(void) {
    halo_pos16 += 72U;
    if (halo_pos16 >= 7680U) {
        halo_pos16 -= 7680U;
    }
    for (uint8_t i = 0; i < 30; i++) {
        int16_t dist = (int16_t)halo_pos16 - (int16_t)i * 256;
        if (dist < 0) {
            dist += 7680;
        }
        uint8_t b = 2U;
        if (dist > 7424) {
            b = (uint8_t)(((uint32_t)(dist - 7424) * 90UL) >> 8);
        } else if (dist < 2304) {
            uint16_t k = (uint16_t)(2304 - dist) >> 4; /* 0..144 */
            b = (uint8_t)(((uint32_t)k * (uint32_t)k * 124UL) / 20736UL);
        }
        if (b < 2U) { b = 2U; }
        if (b > 124U) { b = 124U; }
        bright[i] = b;
    }
}

/* --- Public Effect Dispatcher & Menu --- */

void effect_init(uint8_t mode) {
    tick_cnt = 0;
    for (uint8_t i = 0; i < 30; i++) {
        bright[i] = 0;
        spark_heat[i] = 0;
    }

    if (IS_POV_MODE(mode)) {
        lis3dh_set_odr_400hz(1);
        pov_state = 0U;
        pov_have_pos = 0U;
        pov_period_locked = 0U;
        pov_half_ticks = 3500U;
        pov_last_pos_t = TCA0.SINGLE.CNT;
        pov_last_wave_t = TCA0.SINGLE.CNT;
        int16_t ax = 0, ay = 0, az = 0;
        if (lis3dh_read_xyz(&ax, &ay, &az)) {
            pov_gx = ax;
        }
    } else {
        lis3dh_set_odr_400hz(0);
    }

    switch (mode) {
        case 2:
            for (uint8_t i = 0; i < 30; i++) {
                led_phase[i] = rand8() & 127U;
                led_speed[i] = (uint8_t)(1U + (rand8() & 3U));
            }
            break;
        case 3:
        case 4:
        case 5:
            liquid_init();
            break;
        case 10:
            comet_pos = 0;
            comet_dir = 1;
            break;
        case 11:
            fireflies_init();
            break;
        case 12:
            jewel_pos16 = 15 * 256;
            jewel_vel = 0;
            break;
        case 13:
            liquid_init(); /* seeds gx,gy,gz */
            break;
        case 14:
            halo_pos16 = 0;
            break;
        default:
            break;
    }
}

void effect_tick(uint8_t mode) {
    switch (mode) {
        case 0: tick_stepped_pulse(); break;
        case 1: tick_smooth_pulse(); break;
        case 2: tick_shimmer_pulse(); break;
        case 3: tick_liquid(0); break;
        case 4: tick_liquid(1); break;
        case 5: tick_liquid(2); break;
        case 9: tick_heart_fill(); break;
        case 10: tick_comets(); break;
        case 11: tick_fireflies(); break;
        case 12: tick_gravity_jewel(); break;
        case 13: tick_sparkles(); break;
        case 14: tick_orbit_halo(); break;
        default: break;
    }
    tick_cnt++;
}

/* --- Smooth Flowing Menu & Particle Gather/Disperse Transitions --- */
static int16_t menu_pos = 0; /* 8.8 fixed point: 0 .. (NUM_MODES-1)*256 */

static void menu_fill_bar(int16_t pos256, uint8_t anim_tick, uint8_t *out) {
    for (uint8_t i = 0; i < 30; i++) {
        out[i] = 0;
    }
    uint8_t head_peak = (uint8_t)(88U + (sin128((uint8_t)(anim_tick * 3U)) >> 3));
    for (uint8_t i = 0; i < NUM_MODES; i++) {
        int16_t i256 = (int16_t)i * 256;
        int16_t diff = pos256 - i256;
        uint16_t abs_d = abs16(diff);

        uint8_t trail_b = 0;
        if (diff >= 0) {
            int16_t t = 22 - (diff >> 7);
            if (t < 5) { t = 5; }
            trail_b = (uint8_t)t;
        }

        uint8_t head_b = 0;
        if (abs_d < 256U) {
            uint16_t lin = (uint16_t)(256U - abs_d);
            uint16_t quad = (uint16_t)(((uint32_t)lin * (uint32_t)lin) >> 8);
            uint16_t curve = (uint16_t)((lin + quad) >> 1);
            head_b = (uint8_t)(((uint32_t)head_peak * (uint32_t)curve) >> 8);
        }

        out[i] = (head_b > trail_b) ? head_b : trail_b;
    }
}

void menu_render(uint8_t sel, uint8_t anim_tick) {
    int16_t target = (int16_t)sel * 256;
    int16_t err = target - menu_pos;
    if (err != 0) {
        int16_t step = err / 7;
        if (err > 0) {
            if (step < 12) { step = 12; }
            if (step > err) { step = err; }
        } else {
            if (step > -12) { step = -12; }
            if (step < err) { step = err; }
        }
        menu_pos += step;
    }
    menu_fill_bar(menu_pos, anim_tick, bright);
}

static uint16_t ease_in_out_256(uint8_t f, uint8_t total_frames) {
    if ((uint8_t)(f + 1U) >= total_frames) {
        return 256U;
    }
    uint8_t p = (uint8_t)(((uint16_t)f * 63U) / (uint16_t)(total_frames - 1U));
    return (p < 32U)
        ? (uint16_t)(128U - (sin_q[31U - p] >> 1))
        : (uint16_t)(128U + (sin_q[p - 32U] >> 1));
}

static int8_t menu_shortest_delta(uint8_t i, uint8_t sel) {
    if (i <= sel) {
        return 0;
    }
    uint8_t d_top = (uint8_t)(30U - i);
    uint8_t d_bot = (uint8_t)(i - sel);
    return (d_top <= d_bot) ? (int8_t)d_top : (int8_t)(-(int8_t)d_bot);
}

static void pov_seed_idle_bright(uint8_t mode, uint8_t val) {
    static const uint8_t pov_idx[7] = { 23U, 22U, 21U, 20U, 19U, 18U, 17U };
    uint8_t mask = pov_idle_mask_for_mode(mode);
    for (uint8_t i = 0; i < 30; i++) {
        bright[i] = 0;
    }
    for (uint8_t r = 0; r < 7U; r++) {
        if (mask & (uint8_t)(1U << r)) {
            bright[pov_idx[r]] = val;
        }
    }
}

void menu_transition_enter(uint8_t sel, uint8_t from_mode) {
    if (IS_POV_MODE(from_mode)) {
        pov_seed_idle_bright(from_mode, 90U);
    }

    uint8_t src_b[30];
    uint8_t max_b = 0;
    for (uint8_t i = 0; i < 30; i++) {
        src_b[i] = bright[i];
        if (src_b[i] > max_b) { max_b = src_b[i]; }
    }
    if (max_b < 8U) {
        for (uint8_t i = 0; i < 30; i++) {
            src_b[i] = 28U;
        }
    }

    uint8_t dst_b[30];
    menu_fill_bar((int16_t)sel * 256, 0, dst_b);

    int8_t delta[30];
    for (uint8_t i = 0; i < 30; i++) {
        delta[i] = menu_shortest_delta(i, sel);
    }

    for (uint8_t f = 0; f < 24U; f++) {
        uint16_t u = ease_in_out_256(f, 24U);
        uint16_t acc[30];
        for (uint8_t j = 0; j < 30; j++) {
            acc[j] = 0;
        }

        uint16_t p_w = (u < 180U) ? 256U : (uint16_t)(((uint32_t)(256U - u) * 256UL) / 76UL);
        uint16_t d_w = (u < 128U) ? 0U : (uint16_t)(((uint32_t)(u - 128U) * 256UL) / 128UL);

        for (uint8_t i = 0; i < 30; i++) {
            if (src_b[i] > 0U) {
                int32_t pos8 = (int32_t)i * 256L + (int32_t)delta[i] * (int32_t)u;
                while (pos8 < 0L) { pos8 += 7680L; }
                while (pos8 >= 7680L) { pos8 -= 7680L; }
                uint8_t idx0 = (uint8_t)(pos8 >> 8);
                uint8_t idx1 = (uint8_t)((idx0 + 1U == 30U) ? 0U : (idx0 + 1U));
                uint16_t frac = (uint16_t)(pos8 & 0xFFL);
                uint16_t w = (uint16_t)(((uint32_t)src_b[i] * p_w) >> 8);
                acc[idx0] += (uint16_t)(((uint32_t)w * (256U - frac)) >> 8);
                acc[idx1] += (uint16_t)(((uint32_t)w * frac) >> 8);
            }
        }

        for (uint8_t j = 0; j < 30; j++) {
            uint16_t v = acc[j] + (uint16_t)(((uint32_t)dst_b[j] * d_w) >> 8);
            bright[j] = (v > 124U) ? 124U : (uint8_t)v;
        }
        for (uint8_t k = 0; k < 4U; k++) {
            render_bcm_frame(k);
        }
    }
    menu_pos = (int16_t)sel * 256;
}

void menu_transition_exit(uint8_t sel, uint8_t to_mode) {
    /* Quick confirmation swell on selected bar */
    for (uint8_t f = 0; f < 8U; f++) {
        uint8_t boost = (f < 4U) ? (uint8_t)((f + 1U) * 24U) : (uint8_t)((8U - f) * 24U);
        menu_fill_bar((int16_t)sel * 256, 0, bright);
        for (uint8_t i = 0; i <= sel && i < NUM_MODES; i++) {
            uint16_t v = (uint16_t)bright[i] + boost;
            bright[i] = (v > 124U) ? 124U : (uint8_t)v;
        }
        for (uint8_t k = 0; k < 4U; k++) {
            render_bcm_frame(k);
        }
    }

    uint8_t src_menu[30];
    menu_fill_bar((int16_t)sel * 256, 0, src_menu);

    effect_init(to_mode);
    uint8_t dst_b[30];
    uint8_t fade_end = 0U;
    if (IS_POV_MODE(to_mode)) {
        pov_seed_idle_bright(to_mode, 70U);
        for (uint8_t i = 0; i < 30; i++) {
            dst_b[i] = bright[i];
        }
    } else {
        effect_tick(to_mode);
        uint8_t max_d = 0;
        for (uint8_t i = 0; i < 30; i++) {
            dst_b[i] = bright[i];
            if (dst_b[i] > max_d) { max_d = dst_b[i]; }
        }
        if (max_d < 16U) {
            for (uint8_t i = 0; i < 30; i++) {
                dst_b[i] = 44U;
            }
            fade_end = 1U;
        }
    }

    int8_t delta[30];
    for (uint8_t i = 0; i < 30; i++) {
        delta[i] = menu_shortest_delta(i, sel);
    }

    for (uint8_t f = 0; f < 24U; f++) {
        uint16_t u = ease_in_out_256(f, 24U);
        uint16_t acc[30];
        for (uint8_t j = 0; j < 30; j++) {
            acc[j] = 0;
        }

        uint16_t s_w = (u < 110U) ? (uint16_t)(((uint32_t)(110U - u) * 256UL) / 110UL) : 0U;
        uint16_t p_w = 256U;
        if (fade_end && u >= 166U) {
            p_w = (uint16_t)(((uint32_t)(256U - u) * 256UL) / 90UL);
        }

        for (uint8_t i = 0; i < 30; i++) {
            if (dst_b[i] > 0U) {
                int32_t pos8 = (int32_t)i * 256L + (int32_t)delta[i] * (int32_t)(256U - u);
                while (pos8 < 0L) { pos8 += 7680L; }
                while (pos8 >= 7680L) { pos8 -= 7680L; }
                uint8_t idx0 = (uint8_t)(pos8 >> 8);
                uint8_t idx1 = (uint8_t)((idx0 + 1U == 30U) ? 0U : (idx0 + 1U));
                uint16_t frac = (uint16_t)(pos8 & 0xFFL);
                uint16_t w = (uint16_t)(((uint32_t)dst_b[i] * p_w) >> 8);
                acc[idx0] += (uint16_t)(((uint32_t)w * (256U - frac)) >> 8);
                acc[idx1] += (uint16_t)(((uint32_t)w * frac) >> 8);
            }
        }

        for (uint8_t j = 0; j < 30; j++) {
            uint16_t v = acc[j] + (uint16_t)(((uint32_t)src_menu[j] * s_w) >> 8);
            bright[j] = (v > 124U) ? 124U : (uint8_t)v;
        }
        for (uint8_t k = 0; k < 4U; k++) {
            render_bcm_frame(k);
        }
    }
}

/* --- Sleep & Wake Transitions --- */

void sleep_transition_fade(uint8_t from_mode) {
    if (from_mode != 0xFFU && IS_POV_MODE(from_mode)) {
        pov_seed_idle_bright(from_mode, 70U);
    }
    uint8_t src_b[30];
    for (uint8_t i = 0; i < 30; i++) {
        src_b[i] = bright[i];
    }

    /* ~3.0 s smooth quadratic fade-out (150 * ~20 ms) */
    for (uint8_t f = 0; f < 150U; f++) {
        uint16_t rem = (uint16_t)(150U - f);
        uint16_t scale = (uint16_t)(((uint32_t)rem * (uint32_t)rem * 256UL) / 22500UL);
        for (uint8_t i = 0; i < 30; i++) {
            bright[i] = (uint8_t)(((uint32_t)src_b[i] * scale) >> 8);
        }
        for (uint8_t k = 0; k < 4U; k++) {
            render_bcm_frame(k);
        }
    }
    for (uint8_t i = 0; i < 30; i++) {
        bright[i] = 0;
    }
    leds_all_off();
}

void sleep_transition_manual(uint8_t from_mode) {
    if (from_mode != 0xFFU && IS_POV_MODE(from_mode)) {
        pov_seed_idle_bright(from_mode, 90U);
    }
    uint8_t src_b[30];
    uint8_t max_b = 0;
    for (uint8_t i = 0; i < 30; i++) {
        src_b[i] = bright[i];
        if (src_b[i] > max_b) { max_b = src_b[i]; }
    }
    if (max_b < 8U) {
        for (uint8_t i = 0; i < 30; i++) {
            src_b[i] = 32U;
        }
    }

    int8_t delta[30];
    for (uint8_t i = 0; i < 30; i++) {
        delta[i] = (int8_t)(15 - (int8_t)i); /* Shortest path to bottom D16 (idx 15) */
    }

    /* ~0.7 s flow into bottom touch pad */
    for (uint8_t f = 0; f < 35U; f++) {
        uint16_t u = ease_in_out_256(f, 35U);
        uint16_t acc[30];
        for (uint8_t j = 0; j < 30; j++) {
            acc[j] = 0;
        }
        uint16_t p_w = (u < 166U) ? 256U : (uint16_t)(((uint32_t)(256U - u) * 256UL) / 90UL);

        for (uint8_t i = 0; i < 30; i++) {
            if (src_b[i] > 0U) {
                int32_t pos8 = (int32_t)i * 256L + (int32_t)delta[i] * (int32_t)u;
                while (pos8 < 0L) { pos8 += 7680L; }
                while (pos8 >= 7680L) { pos8 -= 7680L; }
                uint8_t idx0 = (uint8_t)(pos8 >> 8);
                uint8_t idx1 = (uint8_t)((idx0 + 1U == 30U) ? 0U : (idx0 + 1U));
                uint16_t frac = (uint16_t)(pos8 & 0xFFL);
                uint16_t w = (uint16_t)(((uint32_t)src_b[i] * p_w) >> 8);
                acc[idx0] += (uint16_t)(((uint32_t)w * (256U - frac)) >> 8);
                acc[idx1] += (uint16_t)(((uint32_t)w * frac) >> 8);
            }
        }
        for (uint8_t j = 0; j < 30; j++) {
            bright[j] = (acc[j] > 124U) ? 124U : (uint8_t)acc[j];
        }
        for (uint8_t k = 0; k < 4U; k++) {
            render_bcm_frame(k);
        }
    }
    for (uint8_t i = 0; i < 30; i++) {
        bright[i] = 0;
    }
    leds_all_off();
}

void wake_transition_from_touch(uint8_t wake_ch, uint8_t to_mode) {
    uint8_t origin = (wake_ch == 0U) ? 8U : ((wake_ch == 1U) ? 22U : 15U);

    effect_init(to_mode);
    uint8_t dst_b[30];
    uint8_t fade_end = 0U;
    if (IS_POV_MODE(to_mode)) {
        pov_seed_idle_bright(to_mode, 80U);
        for (uint8_t i = 0; i < 30; i++) {
            dst_b[i] = bright[i];
        }
    } else {
        effect_tick(to_mode);
        uint8_t max_d = 0;
        for (uint8_t i = 0; i < 30; i++) {
            dst_b[i] = bright[i];
            if (dst_b[i] > max_d) { max_d = dst_b[i]; }
        }
        if (max_d < 16U) {
            for (uint8_t i = 0; i < 30; i++) {
                dst_b[i] = 44U;
            }
            fade_end = 1U;
        }
    }

    int8_t delta[30];
    for (uint8_t i = 0; i < 30; i++) {
        int8_t d = (int8_t)i - (int8_t)origin;
        if (d > 15)  { d -= 30; }
        if (d < -15) { d += 30; }
        delta[i] = d;
    }

    /* ~0.6 s bloom outward from touched zone */
    for (uint8_t f = 0; f < 30U; f++) {
        uint16_t u = ease_in_out_256(f, 30U);
        uint16_t acc[30];
        for (uint8_t j = 0; j < 30; j++) {
            acc[j] = 0;
        }
        uint16_t in_w = (u < 52U) ? (uint16_t)(((uint32_t)u * 256UL) / 52UL) : 256U;
        uint16_t out_w = (fade_end && u >= 166U) ? (uint16_t)(((uint32_t)(256U - u) * 256UL) / 90UL) : 256U;
        uint16_t p_w = (uint16_t)(((uint32_t)in_w * out_w) >> 8);

        for (uint8_t i = 0; i < 30; i++) {
            if (dst_b[i] > 0U) {
                int32_t pos8 = (int32_t)origin * 256L + (int32_t)delta[i] * (int32_t)u;
                while (pos8 < 0L) { pos8 += 7680L; }
                while (pos8 >= 7680L) { pos8 -= 7680L; }
                uint8_t idx0 = (uint8_t)(pos8 >> 8);
                uint8_t idx1 = (uint8_t)((idx0 + 1U == 30U) ? 0U : (idx0 + 1U));
                uint16_t frac = (uint16_t)(pos8 & 0xFFL);
                uint16_t w = (uint16_t)(((uint32_t)dst_b[i] * p_w) >> 8);
                acc[idx0] += (uint16_t)(((uint32_t)w * (256U - frac)) >> 8);
                acc[idx1] += (uint16_t)(((uint32_t)w * frac) >> 8);
            }
        }
        for (uint8_t j = 0; j < 30; j++) {
            bright[j] = (acc[j] > 124U) ? 124U : (uint8_t)acc[j];
        }
        for (uint8_t k = 0; k < 4U; k++) {
            render_bcm_frame(k);
        }
    }
    if (fade_end) {
        for (uint8_t i = 0; i < 30; i++) {
            bright[i] = 0;
        }
        leds_all_off();
    }
}
