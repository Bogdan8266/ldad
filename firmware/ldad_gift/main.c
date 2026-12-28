#include "ldad.h"
#include <avr/interrupt.h>
#include <avr/sleep.h>
#include <stddef.h>

#define TWI_TIMEOUT 10000U
#define IDLE_SLEEP_TICKS 750U
#define EE_DIAG_ADDR  (EEPROM_START + 0x00U)
#define EE_STOCK_ADDR (EEPROM_START + 0x20U)

uint8_t bright[30];

const led_pair_t leds[30] = {
    {0,1}, {5,2}, {2,5}, {4,5}, {5,4}, {2,4}, {4,2}, {4,3}, {3,4}, {3,2},
    {2,3}, {5,3}, {3,5}, {5,1}, {1,5}, {4,1}, {1,4}, {3,1}, {1,3}, {2,1},
    {1,2}, {5,0}, {0,5}, {4,0}, {0,4}, {3,0}, {0,3}, {2,0}, {0,2}, {1,0}
};

const int8_t tx[30] = {
    98, 91, 116, 127, 120, 96, 45, 1, 1, -50,
    -85, -85, -85, -85, -126, -126, -85, -85, -85, -85,
    -50, 1, 1, 45, 96, 120, 127, 116, 91, 98
};

const int8_t ty[30] = {
    -81, -88, -52, 0, 42, 83, 119, 127, 127, 117,
    95, 95, 95, 95, 18, -18, -95, -95, -95, -95,
    -117, -127, -127, -119, -83, -42, 0, 52, 88, 81
};

static uint8_t phase_led[6][6];

/* --- TWI0 / LIS3DH --- */

static uint8_t twi_wait_wif(void) {
    uint16_t t = TWI_TIMEOUT;
    while (!(TWI0.MSTATUS & TWI_WIF_bm)) {
        if (--t == 0) { return 0; }
    }
    return 1;
}

static uint8_t twi_wait_rif(void) {
    uint16_t t = TWI_TIMEOUT;
    while (!(TWI0.MSTATUS & TWI_RIF_bm)) {
        if (--t == 0) { return 0; }
    }
    return 1;
}

static void twi_stop(void) {
    TWI0.MCTRLB = TWI_MCMD_STOP_gc;
}

static void twi_recover(void) {
    TWI0.MSTATUS = TWI_RIF_bm | TWI_WIF_bm | TWI_BUSERR_bm | TWI_ARBLOST_bm | TWI_BUSSTATE_IDLE_gc;
}

static uint8_t twi_write_reg(uint8_t addr7, uint8_t reg, uint8_t val) {
    TWI0.MADDR = (uint8_t)(addr7 << 1);
    if (!twi_wait_wif()) { twi_recover(); return 2; }
    if (TWI0.MSTATUS & (TWI_BUSERR_bm | TWI_ARBLOST_bm)) { twi_recover(); return 2; }
    if (TWI0.MSTATUS & TWI_RXACK_bm) { twi_stop(); return 1; }

    TWI0.MDATA = reg;
    if (!twi_wait_wif()) { twi_recover(); return 2; }
    if (TWI0.MSTATUS & TWI_RXACK_bm) { twi_stop(); return 1; }

    TWI0.MDATA = val;
    if (!twi_wait_wif()) { twi_recover(); return 2; }
    if (TWI0.MSTATUS & TWI_RXACK_bm) { twi_stop(); return 1; }

    twi_stop();
    return 0;
}

static uint8_t twi_read_regs(uint8_t addr7, uint8_t reg, uint8_t *buf, uint8_t len) {
    TWI0.MADDR = (uint8_t)(addr7 << 1);
    if (!twi_wait_wif()) { twi_recover(); return 2; }
    if (TWI0.MSTATUS & (TWI_BUSERR_bm | TWI_ARBLOST_bm)) { twi_recover(); return 2; }
    if (TWI0.MSTATUS & TWI_RXACK_bm) { twi_stop(); return 1; }

    TWI0.MDATA = reg;
    if (!twi_wait_wif()) { twi_recover(); return 2; }
    if (TWI0.MSTATUS & TWI_RXACK_bm) { twi_stop(); return 1; }

    TWI0.MADDR = (uint8_t)((addr7 << 1) | 0x01U);
    if (!twi_wait_rif()) {
        if (TWI0.MSTATUS & TWI_WIF_bm) { twi_stop(); return 1; }
        twi_recover();
        return 2;
    }
    if (TWI0.MSTATUS & (TWI_BUSERR_bm | TWI_ARBLOST_bm)) { twi_recover(); return 2; }

    for (uint8_t i = 0; i < len; i++) {
        if (i > 0) {
            if (!twi_wait_rif()) { twi_recover(); return 2; }
        }
        buf[i] = TWI0.MDATA;
        if (i + 1 < len) {
            TWI0.MCTRLB = TWI_MCMD_RECVTRANS_gc;
        } else {
            TWI0.MCTRLB = TWI_ACKACT_bm | TWI_MCMD_STOP_gc;
        }
    }
    return 0;
}

uint8_t lis3dh_read_xyz(int16_t *ax, int16_t *ay, int16_t *az) {
    uint8_t raw[6];
    if (twi_read_regs(LIS3DH_ADDR, 0xA8U, raw, 6) != 0) {
        return 0;
    }
    int16_t rx = (int16_t)(((uint16_t)raw[1] << 8) | raw[0]);
    int16_t ry = (int16_t)(((uint16_t)raw[3] << 8) | raw[2]);
    int16_t rz = (int16_t)(((uint16_t)raw[5] << 8) | raw[4]);
    /* X negated per physical PCB orientation test */
    *ax = -(rx >> 4);
    *ay =  (ry >> 4);
    *az =  (rz >> 4);
    return 1;
}

uint8_t lis3dh_set_odr_400hz(uint8_t enable_400) {
    return (twi_write_reg(LIS3DH_ADDR, 0x20U, enable_400 ? 0x77U : 0x57U) == 0);
}

/* --- Charlieplexing 5-bit Temporally-Dithered BCM --- */

void leds_all_off(void) {
    PORTC.DIRCLR = 0x0FU;
    PORTC.OUTCLR = 0x0FU;
    PORTB.DIRCLR = (1U << 4) | (1U << 5);
    PORTB.OUTCLR = (1U << 4) | (1U << 5);
}

static void init_phase_lut(void) {
    for (uint8_t hi = 0; hi < 6; hi++) {
        for (uint8_t lo = 0; lo < 6; lo++) {
            phase_led[hi][lo] = 0xFFU;
        }
    }
    for (uint8_t i = 0; i < 30; i++) {
        phase_led[leds[i].a][leds[i].k] = i;
    }
}

static void drive_bcm_slice(uint8_t hi, uint8_t lo_mask) {
    uint8_t pc_dir = 0, pc_out = 0, pb_dir = 0, pb_out = 0;
    if (hi < 4) {
        uint8_t bm = (uint8_t)(1U << hi);
        pc_dir |= bm;
        pc_out |= bm;
    } else {
        uint8_t bm = (uint8_t)(1U << hi);
        pb_dir |= bm;
        pb_out |= bm;
    }
    pc_dir |= (lo_mask & 0x0FU);
    pb_dir |= (lo_mask & 0x30U);

    if (pc_out) { PORTC.OUTSET = pc_out; }
    if (pc_dir) { PORTC.DIRSET = pc_dir; }
    if (pb_out) { PORTB.OUTSET = pb_out; }
    if (pb_dir) { PORTB.DIRSET = pb_dir; }
}

void render_bcm_frame(uint8_t dither_phase) {
    static const uint8_t bayer[4] = { 0U, 2U, 1U, 3U };
    uint8_t thresh = bayer[dither_phase & 3U];
    uint8_t bcm_val[30];

    for (uint8_t i = 0; i < 30; i++) {
        uint8_t v = bright[i];
        uint8_t base5 = v >> 2;
        if (base5 < 31U && (v & 3U) > thresh) {
            base5++;
        }
        bcm_val[i] = base5;
    }

    for (uint8_t hi = 0; hi < 6; hi++) {
        for (uint8_t b = 0; b < 5; b++) {
            uint8_t bit_mask = (uint8_t)(1U << b);
            uint8_t lo_mask = 0;
            for (uint8_t lo = 0; lo < 6; lo++) {
                uint8_t idx = phase_led[hi][lo];
                if (idx != 0xFFU && (bcm_val[idx] & bit_mask)) {
                    lo_mask |= (uint8_t)(1U << lo);
                }
            }
            leds_all_off();
            if (lo_mask) {
                drive_bcm_slice(hi, lo_mask);
            }
            switch (b) {
                case 0: _delay_us(24);  break;
                case 1: _delay_us(48);  break;
                case 2: _delay_us(96);  break;
                case 3: _delay_us(192); break;
                default: _delay_us(384); break;
            }
        }
    }
    leds_all_off();
}

/* Ultra-fast 6-phase scan for POV column (D8..D14 = indices 23,22,21,20,19,18,17) */
void drive_pov_col(uint8_t col_mask) {
    static const uint8_t pov_idx[7] = { 23U, 22U, 21U, 20U, 19U, 18U, 17U };
    if (col_mask == 0U) {
        leds_all_off();
        _delay_us(50);
        return;
    }
    for (uint8_t hi = 0; hi < 6; hi++) {
        uint8_t lo_mask = 0;
        for (uint8_t r = 0; r < 7; r++) {
            if (col_mask & (uint8_t)(1U << r)) {
                uint8_t idx = pov_idx[r];
                if (leds[idx].a == hi) {
                    lo_mask |= (uint8_t)(1U << leds[idx].k);
                }
            }
        }
        if (lo_mask) {
            drive_bcm_slice(hi, lo_mask);
            _delay_us(30);
            leds_all_off();
        }
    }
}

/* --- EEPROM Helpers --- */

static void eeprom_write_page(uint16_t addr, const uint8_t *buf, uint8_t len) {
    while (NVMCTRL.STATUS & NVMCTRL_EEBUSY_bm) {
    }
    volatile uint8_t *ee = (volatile uint8_t *)addr;
    for (uint8_t i = 0; i < len; i++) {
        ee[i] = buf[i];
    }
    _PROTECTED_WRITE_SPM(NVMCTRL.CTRLA, NVMCTRL_CMD_PAGEERASEWRITE_gc);
    while (NVMCTRL.STATUS & NVMCTRL_EEBUSY_bm) {
    }
}

static uint8_t load_stock_mode(void) {
    const volatile uint8_t *ee = (const volatile uint8_t *)EE_STOCK_ADDR;
    if (ee[0] == 0x55U && ee[1] < NUM_MODES && ee[2] == (uint8_t)(0x55U ^ ee[1])) {
        return ee[1];
    }
    return 1U; /* Default: ultra-smooth breath (Mode 1) */
}

static void save_stock_mode(uint8_t m) {
    uint8_t buf[3] = { 0x55U, m, (uint8_t)(0x55U ^ m) };
    eeprom_write_page(EE_STOCK_ADDR, buf, 3U);
}

/* --- Touch Engine (8-sample Differential CVD) --- */

static const uint8_t touch_bm[3]  = { PIN4_bm, PIN5_bm, PIN7_bm };
static const uint8_t touch_mux[3] = {
    ADC_MUXPOS_AIN4_gc, ADC_MUXPOS_AIN5_gc, ADC_MUXPOS_AIN7_gc
};
static const int16_t on_thr[3]  = { 110, 36, 110 };
static const int16_t off_thr[3] = { 55, 18, 55 };

static uint16_t touch_base[3];

static uint16_t adc_convert(uint8_t mux) {
    ADC0.MUXPOS = mux;
    ADC0.COMMAND = ADC_STCONV_bm;
    while (!(ADC0.INTFLAGS & ADC_RESRDY_bm)) {
    }
    uint16_t r = ADC0.RES;
    ADC0.INTFLAGS = ADC_RESRDY_bm;
    return r;
}

static uint16_t touch_read_8(uint8_t ch, uint16_t *avg_hi, uint16_t *avg_lo) {
    uint8_t pin_bm = touch_bm[ch];
    uint8_t ain_mux = touch_mux[ch];
    uint8_t other_bm = (uint8_t)((PIN4_bm | PIN5_bm | PIN7_bm) & (uint8_t)~pin_bm);

    PORTA.OUTCLR = other_bm;
    PORTA.DIRSET = other_bm;

    uint16_t sum = 0, sum_hi = 0, sum_lo = 0;
    for (uint8_t i = 0; i < 8; i++) {
        (void)adc_convert(ADC_MUXPOS_GND_gc);
        PORTA.OUTSET = pin_bm;
        PORTA.DIRSET = pin_bm;
        _delay_us(4);
        PORTA.DIRCLR = pin_bm;
        PORTA.OUTCLR = pin_bm;
        uint16_t v_hi = adc_convert(ain_mux);

        (void)adc_convert(ADC_MUXPOS_AIN1_gc);
        PORTA.OUTCLR = pin_bm;
        PORTA.DIRSET = pin_bm;
        _delay_us(4);
        PORTA.DIRCLR = pin_bm;
        uint16_t v_lo = adc_convert(ain_mux);

        sum_hi += v_hi;
        sum_lo += v_lo;
        sum += (uint16_t)(v_hi + 1024U - v_lo);
    }

    PORTA.OUTCLR = pin_bm;
    PORTA.DIRSET = pin_bm;

    if (avg_hi) { *avg_hi = sum_hi >> 3; }
    if (avg_lo) { *avg_lo = sum_lo >> 3; }
    return sum;
}

/* --- Gesture State Machine --- */

enum {
    EVT_NONE = 0,
    EVT_RIGHT_TAP,
    EVT_RIGHT_DOUBLE,
    EVT_LEFT_TAP,
    EVT_LEFT_DOUBLE,
    EVT_BOT_SINGLE,
    EVT_BOT_DOUBLE,
    EVT_BOT_HOLD
};

static uint8_t pressed[3];
static uint8_t deb_cnt[3];
static uint8_t stuck_ticks[3];
static uint8_t hold_ticks;
static uint8_t hold_fired;
static uint8_t r_gap, l_gap, b_gap;
static uint8_t r_taps, l_taps, b_taps;
static uint8_t gesture_lockout = 0;
static uint8_t bot_wait_release = 0;

static void gestures_reset(void) {
    for (uint8_t i = 0; i < 3; i++) {
        pressed[i] = 0;
        deb_cnt[i] = 0;
        stuck_ticks[i] = 0;
    }
    hold_ticks = 0;
    hold_fired = 0;
    bot_wait_release = 0;
    r_gap = l_gap = b_gap = 0;
    r_taps = l_taps = b_taps = 0;
}

static void gestures_clear_after_transition(void) {
    r_gap = l_gap = b_gap = 0;
    r_taps = l_taps = b_taps = 0;
    hold_ticks = 0;
    hold_fired = 1U;
    bot_wait_release = 1U;
}

static uint8_t touch_poll_event(uint8_t in_menu, uint8_t *any_raw_active) {
    leds_all_off();
    uint8_t evt = EVT_NONE;
    uint8_t raw_any = 0;
    static uint8_t track_div = 0;
    track_div++;

    uint8_t prev_p[3] = { pressed[0], pressed[1], pressed[2] };
    uint16_t vals[3];
    int16_t deltas[3];

    for (uint8_t ch = 0; ch < 3; ch++) {
        vals[ch] = touch_read_8(ch, NULL, NULL);
        deltas[ch] = (int16_t)vals[ch] - (int16_t)touch_base[ch];
    }

    for (uint8_t ch = 0; ch < 3; ch++) {
        int16_t delta = deltas[ch];
        uint8_t want = pressed[ch];

        if (!pressed[ch]) {
            stuck_ticks[ch] = 0;
            if (delta >= on_thr[ch]) {
                want = 1;
            }
        } else {
            if (delta <= off_thr[ch]) {
                want = 0;
            }
        }

        if (want != pressed[ch]) {
            deb_cnt[ch]++;
            if (deb_cnt[ch] >= 2U) {
                pressed[ch] = want;
                deb_cnt[ch] = 0;
            }
        } else {
            deb_cnt[ch] = 0;
        }

        if (pressed[ch]) {
            if (stuck_ticks[ch] < 250U) { stuck_ticks[ch]++; }
            if (stuck_ticks[ch] >= 125U) {
                /* Auto-recalibrate stuck pad (~2.5 s continuously pressed) */
                touch_base[ch] = vals[ch];
                pressed[ch] = 0;
                deb_cnt[ch] = 0;
                stuck_ticks[ch] = 0;
                if (ch == 2U) {
                    hold_ticks = 0;
                    hold_fired = 1U;
                    bot_wait_release = 0U;
                    prev_p[2] = 0U;
                }
            }
        } else {
            stuck_ticks[ch] = 0;
        }
        if (pressed[ch]) { raw_any = 1; }
    }

    /* Track baselines smoothly whenever no pad is actively pressed (deadlock-free) */
    if (!raw_any) {
        for (uint8_t ch = 0; ch < 3; ch++) {
            if (deltas[ch] < -20) {
                if ((track_div & 1U) == 0U && touch_base[ch] >= 2U) {
                    touch_base[ch] -= 2U;
                }
            } else if (deltas[ch] < 0) {
                if ((track_div & 3U) == 0U && touch_base[ch] >= 1U) {
                    touch_base[ch]--;
                }
            } else if (deltas[ch] > 0) {
                if ((track_div & 7U) == 0U) {
                    touch_base[ch]++;
                }
            }
        }
    }

    *any_raw_active = raw_any;
    if (gesture_lockout > 0) {
        gesture_lockout--;
        return EVT_NONE;
    }

    /* Right (ch 0) */
    if (pressed[0] && !prev_p[0]) {
        if (in_menu) {
            evt = EVT_RIGHT_TAP;
        } else {
            if (r_taps == 1U && r_gap > 0) {
                evt = EVT_RIGHT_DOUBLE;
                r_taps = 0;
                r_gap = 0;
            } else {
                r_taps = 1U;
                r_gap = 24U;
            }
        }
    }
    if (r_gap > 0) {
        r_gap--;
        if (r_gap == 0) { r_taps = 0; }
    }

    /* Left (ch 1) */
    if (pressed[1] && !prev_p[1]) {
        if (in_menu) {
            evt = EVT_LEFT_TAP;
        } else {
            if (l_taps == 1U && l_gap > 0) {
                evt = EVT_LEFT_DOUBLE;
                l_taps = 0;
                l_gap = 0;
            } else {
                l_taps = 1U;
                l_gap = 24U;
            }
        }
    }
    if (l_gap > 0) {
        l_gap--;
        if (l_gap == 0) { l_taps = 0; }
    }

    /* Bottom (ch 2): wait for clean release after menu/wake transition */
    if (bot_wait_release) {
        if (!pressed[2]) {
            bot_wait_release = 0U;
            hold_ticks = 0;
            hold_fired = 0;
            b_taps = 0;
            b_gap = 0;
        }
    } else {
        /* Bottom (ch 2): hold >= 35 ticks (~0.7s), or single/double tap */
        if (pressed[2]) {
            if (!prev_p[2]) {
                hold_ticks = 0;
                hold_fired = 0;
            } else {
                if (hold_ticks < 250U) { hold_ticks++; }
                if (hold_ticks >= 35U && !hold_fired) {
                    hold_fired = 1U;
                    b_taps = 0;
                    b_gap = 0;
                    evt = EVT_BOT_HOLD;
                }
            }
        } else if (prev_p[2] && !hold_fired) {
            if (in_menu) {
                evt = EVT_BOT_SINGLE;
            } else {
                if (b_taps == 1U && b_gap > 0) {
                    evt = EVT_BOT_DOUBLE;
                    b_taps = 0;
                    b_gap = 0;
                } else {
                    b_taps = 1U;
                    b_gap = 22U;
                }
            }
        }
        if (b_gap > 0) {
            b_gap--;
            if (b_gap == 0 && b_taps == 1U) {
                b_taps = 0;
                if (!in_menu && evt == EVT_NONE) {
                    evt = EVT_BOT_SINGLE;
                }
            }
        }
    }

    return evt;
}

/* --- Sleep & Wake-On-Touch (Power-Down + RTC PIT 250ms) --- */

ISR(RTC_PIT_vect) {
    RTC.PITINTFLAGS = RTC_PI_bm;
}

static uint8_t enter_sleep_until_touch(uint8_t manual_sleep, uint8_t from_mode) {
    if (manual_sleep) {
        sleep_transition_manual(from_mode);
    } else {
        sleep_transition_fade(from_mode);
    }
    leds_all_off();

    /* Power down LIS3DH (~0.5 uA) and stop TCA0 */
    (void)twi_write_reg(LIS3DH_ADDR, 0x20U, 0x00U);
    TCA0.SINGLE.CTRLA = 0;

    /* Configure RTC PIT on 1 kHz internal oscillator, 256 cycles = ~250 ms */
    RTC.CLKSEL = RTC_CLKSEL_INT1K_gc;
    while (RTC.PITSTATUS & RTC_CTRLBUSY_bm) {
    }
    RTC.PITCTRLA = RTC_PERIOD_CYC256_gc | RTC_PITEN_bm;
    RTC.PITINTFLAGS = RTC_PI_bm;
    RTC.PITINTCTRL = RTC_PI_bm;

    uint8_t hold_cnt[3] = { 0, 0, 0 };
    uint8_t wake_ch = 2U;
    uint8_t wake_div = 0;
    while (1) {
        ADC0.CTRLA = 0;
        PORTA.OUTCLR = PIN1_bm;

        set_sleep_mode(SLEEP_MODE_PWR_DOWN);
        sleep_enable();
        sei();
        sleep_cpu();
        sleep_disable();
        cli();

        /* Periodic touch check (~250 ms); require > 1.0 s continuous hold (5 checks) */
        PORTA.OUTSET = PIN1_bm;
        ADC0.CTRLA = ADC_ENABLE_bm;
        wake_div++;

        uint16_t vals[3];
        uint8_t any_held = 0U;
        uint8_t woken = 0U;
        for (uint8_t ch = 0; ch < 3; ch++) {
            vals[ch] = touch_read_8(ch, NULL, NULL);
            int16_t delta = (int16_t)vals[ch] - (int16_t)touch_base[ch];
            if (delta >= on_thr[ch]) {
                any_held = 1U;
                if (hold_cnt[ch] < 20U) { hold_cnt[ch]++; }
                if (hold_cnt[ch] >= 5U) {
                    wake_ch = ch;
                    woken = 1U;
                    break;
                }
            } else {
                hold_cnt[ch] = 0U;
            }
        }
        if (woken) {
            break;
        }
        if (!any_held) {
            for (uint8_t ch = 0; ch < 3; ch++) {
                int16_t delta = (int16_t)vals[ch] - (int16_t)touch_base[ch];
                if (delta < -10) {
                    if (touch_base[ch] >= 4U) { touch_base[ch] -= 4U; }
                } else if ((wake_div & 1U) == 0U) {
                    if (vals[ch] > touch_base[ch]) { touch_base[ch]++; }
                    else if (vals[ch] < touch_base[ch]) { touch_base[ch]--; }
                }
            }
        }
    }

    /* Disable RTC PIT and restore TCA0 */
    RTC.PITINTCTRL = 0;
    while (RTC.PITSTATUS & RTC_CTRLBUSY_bm) {
    }
    RTC.PITCTRLA = 0;

    TCA0.SINGLE.PER = 0xFFFFU;
    TCA0.SINGLE.CTRLA = TCA_SINGLE_CLKSEL_DIV256_gc | TCA_SINGLE_ENABLE_bm;

    /* Wake LIS3DH */
    (void)twi_write_reg(LIS3DH_ADDR, 0x20U, 0x57U);
    (void)twi_write_reg(LIS3DH_ADDR, 0x23U, 0x90U);
    _delay_ms(20);

    gestures_reset();
    if (wake_ch == 2U) {
        bot_wait_release = 1U;
        hold_fired = 1U;
    }
    gesture_lockout = 18U;
    return wake_ch;
}

static uint8_t pending_evt = EVT_NONE;

static uint8_t pov_check_touch_bridge(void) {
    uint8_t any = 0;
    uint8_t evt = touch_poll_event(0, &any);
    if (evt == EVT_RIGHT_DOUBLE || evt == EVT_LEFT_DOUBLE ||
        evt == EVT_BOT_HOLD || evt == EVT_BOT_DOUBLE) {
        pending_evt = evt;
        return 1;
    }
    return 0;
}

int main(void) {
    /* 5 MHz runtime clock (20 MHz / 4) */
    _PROTECTED_WRITE(CLKCTRL.MCLKCTRLB, CLKCTRL_PDIV_4X_gc | CLKCTRL_PEN_bm);

    /* Free-running 16-bit timer at 5 MHz / 256 = 19531.25 Hz (51.2 us/tick, ~3.35 s wrap) */
    TCA0.SINGLE.PER = 0xFFFFU;
    TCA0.SINGLE.CTRLA = TCA_SINGLE_CLKSEL_DIV256_gc | TCA_SINGLE_ENABLE_bm;

    leds_all_off();
    init_phase_lut();

    /* Disable digital input buffers on unused & analog pins */
    PORTA.PIN1CTRL = PORT_ISC_INPUT_DISABLE_gc;
    PORTA.PIN2CTRL = PORT_ISC_INPUT_DISABLE_gc;
    PORTA.PIN3CTRL = PORT_ISC_INPUT_DISABLE_gc;
    PORTA.PIN4CTRL = PORT_ISC_INPUT_DISABLE_gc;
    PORTA.PIN5CTRL = PORT_ISC_INPUT_DISABLE_gc;
    PORTA.PIN7CTRL = PORT_ISC_INPUT_DISABLE_gc;
    PORTB.PIN2CTRL = PORT_ISC_INPUT_DISABLE_gc;
    PORTB.PIN3CTRL = PORT_ISC_INPUT_DISABLE_gc;

    /* PA1 driven HIGH for ADC CVD precharge */
    PORTA.OUTSET = PIN1_bm;
    PORTA.DIRSET = PIN1_bm;

    /* Configure ADC0 (~1.25 MHz) */
    ADC0.CTRLB = ADC_SAMPNUM_ACC1_gc;
    ADC0.CTRLC = ADC_REFSEL_VDDREF_gc | ADC_PRESC_DIV4_gc;
    ADC0.CTRLD = ADC_INITDLY_DLY16_gc;
    ADC0.SAMPCTRL = 4;
    ADC0.CTRLA = ADC_ENABLE_bm;

    /* Initialize TWI0 (~96 kHz at 5 MHz) */
    TWI0.MBAUD = 20;
    TWI0.MCTRLA = TWI_ENABLE_bm;
    TWI0.MSTATUS = TWI_BUSSTATE_IDLE_gc;

    _delay_ms(60);

    uint8_t who_am_i = 0xFF;
    (void)twi_read_regs(LIS3DH_ADDR, 0x0FU, &who_am_i, 1);
    (void)twi_write_reg(LIS3DH_ADDR, 0x20U, 0x57U);
    (void)twi_write_reg(LIS3DH_ADDR, 0x23U, 0x90U);

    uint8_t stock_mode = load_stock_mode();

    /* Calibrate touch baselines */
    uint16_t avg_hi[3] = {0, 0, 0};
    uint16_t avg_lo[3] = {0, 0, 0};
    for (uint8_t ch = 0; ch < 3; ch++) {
        uint32_t acc = 0, acc_h = 0, acc_l = 0;
        for (uint8_t n = 0; n < 16U; n++) {
            uint16_t h = 0, l = 0;
            acc += touch_read_8(ch, &h, &l);
            acc_h += h;
            acc_l += l;
        }
        touch_base[ch] = (uint16_t)(acc >> 4);
        avg_hi[ch] = (uint16_t)(acc_h >> 4);
        avg_lo[ch] = (uint16_t)(acc_l >> 4);
    }

    uint8_t diag[16] = {
        0xA8U, who_am_i, stock_mode,
        (uint8_t)(avg_hi[0] & 0xFFU), (uint8_t)(avg_hi[0] >> 8),
        (uint8_t)(avg_hi[1] & 0xFFU), (uint8_t)(avg_hi[1] >> 8),
        (uint8_t)(avg_hi[2] & 0xFFU), (uint8_t)(avg_hi[2] >> 8),
        (uint8_t)(avg_lo[0] & 0xFFU), (uint8_t)(avg_lo[0] >> 8),
        (uint8_t)(avg_lo[1] & 0xFFU), (uint8_t)(avg_lo[1] >> 8),
        (uint8_t)(avg_lo[2] & 0xFFU), (uint8_t)(avg_lo[2] >> 8),
        0x5AU
    };
    eeprom_write_page(EE_DIAG_ADDR, diag, 16U);

    uint8_t mode = stock_mode;
    uint8_t in_menu = 0;
    uint8_t menu_sel = stock_mode;
    uint8_t menu_anim = 0;
    uint16_t idle_ticks = 0;

    effect_init(mode);

    while (1) {
        uint8_t any_touch = 0;
        uint8_t evt = EVT_NONE;
        if (pending_evt != EVT_NONE) {
            evt = pending_evt;
            pending_evt = EVT_NONE;
            any_touch = 1U;
        } else {
            evt = touch_poll_event(in_menu, &any_touch);
        }

        if (any_touch) {
            idle_ticks = 0;
        } else if (idle_ticks < 65000U) {
            idle_ticks++;
        }

        if (!in_menu) {
            if (evt == EVT_RIGHT_DOUBLE) {
                mode = (uint8_t)((mode + 1U) % NUM_MODES);
                effect_init(mode);
            } else if (evt == EVT_LEFT_DOUBLE) {
                mode = (uint8_t)((mode + NUM_MODES - 1U) % NUM_MODES);
                effect_init(mode);
            } else if (evt == EVT_BOT_HOLD) {
                in_menu = 1U;
                menu_sel = mode;
                menu_anim = 0;
                menu_transition_enter(menu_sel, mode);
                gestures_clear_after_transition();
                gesture_lockout = 10U;
                idle_ticks = 0;
                continue;
            } else if (evt == EVT_BOT_DOUBLE) {
                uint8_t wch = enter_sleep_until_touch(1U, mode);
                mode = stock_mode;
                in_menu = 0;
                idle_ticks = 0;
                wake_transition_from_touch(wch, mode);
                continue;
            } else if (idle_ticks >= IDLE_SLEEP_TICKS) {
                uint8_t wch = enter_sleep_until_touch(0U, mode);
                mode = stock_mode;
                in_menu = 0;
                idle_ticks = 0;
                wake_transition_from_touch(wch, mode);
                continue;
            }
        } else {
            if (evt == EVT_RIGHT_TAP || evt == EVT_RIGHT_DOUBLE) {
                menu_sel = (uint8_t)((menu_sel + 1U) % NUM_MODES);
            } else if (evt == EVT_LEFT_TAP || evt == EVT_LEFT_DOUBLE) {
                menu_sel = (uint8_t)((menu_sel + NUM_MODES - 1U) % NUM_MODES);
            } else if (evt == EVT_BOT_HOLD || evt == EVT_BOT_SINGLE) {
                stock_mode = menu_sel;
                save_stock_mode(stock_mode);
                mode = stock_mode;
                in_menu = 0;
                menu_transition_exit(menu_sel, mode);
                gestures_clear_after_transition();
                gesture_lockout = 10U;
                idle_ticks = 0;
                continue;
            } else if (idle_ticks >= IDLE_SLEEP_TICKS) {
                uint8_t wch = enter_sleep_until_touch(0U, 0xFFU);
                mode = stock_mode;
                in_menu = 0;
                idle_ticks = 0;
                wake_transition_from_touch(wch, mode);
                continue;
            }
        }

        if (in_menu) {
            menu_render(menu_sel, menu_anim++);
            for (uint8_t f = 0; f < 4U; f++) {
                render_bcm_frame(f);
            }
        } else if (IS_POV_MODE(mode)) {
            effect_pov_step(mode, pov_check_touch_bridge);
        } else {
            effect_tick(mode);
            for (uint8_t f = 0; f < 4U; f++) {
                render_bcm_frame(f);
            }
        }
    }
}
