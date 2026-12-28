#include <avr/io.h>
#include <util/delay.h>
#include <stdint.h>
#include <stddef.h>

typedef struct {
    uint8_t a;
    uint8_t k;
} led_pair_t;

/* TOUCH1 (top-right lobe, 6 LEDs): D24, D23, D29, D30, D21, D22 */
static const led_pair_t t1_leds[6] = {
    {5,2}, {2,5}, {4,5}, {5,4}, {2,4}, {4,2}
};

/* TOUCH2 (top-left lobe, 6 LEDs): D2, D3, D4, D5, D6, D7 */
static const led_pair_t t2_leds[6] = {
    {1,0}, {0,2}, {2,0}, {0,3}, {3,0}, {0,4}
};

/* TOUCH3 (bottom tip, 5 LEDs): D14, D15, D16, D17, D18 */
static const led_pair_t t3_leds[5] = {
    {3,1}, {1,4}, {4,1}, {1,5}, {5,1}
};

static const uint8_t touch_bm[3] = { PIN4_bm, PIN5_bm, PIN7_bm };
static const uint8_t touch_mux[3] = {
    ADC_MUXPOS_AIN4_gc, ADC_MUXPOS_AIN5_gc, ADC_MUXPOS_AIN7_gc
};

static void leds_all_off(void) {
    PORTC.DIRCLR = 0x0FU;
    PORTC.OUTCLR = 0x0FU;
    PORTB.DIRCLR = (1U << 4) | (1U << 5);
    PORTB.OUTCLR = (1U << 4) | (1U << 5);
}

static void led_line_high(uint8_t line) {
    if (line < 4) {
        uint8_t bm = (uint8_t)(1U << line);
        PORTC.OUTSET = bm;
        PORTC.DIRSET = bm;
    } else if (line == 4) {
        PORTB.OUTSET = (1U << 4);
        PORTB.DIRSET = (1U << 4);
    } else if (line == 5) {
        PORTB.OUTSET = (1U << 5);
        PORTB.DIRSET = (1U << 5);
    }
}

static void led_line_low(uint8_t line) {
    if (line < 4) {
        uint8_t bm = (uint8_t)(1U << line);
        PORTC.OUTCLR = bm;
        PORTC.DIRSET = bm;
    } else if (line == 4) {
        PORTB.OUTCLR = (1U << 4);
        PORTB.DIRSET = (1U << 4);
    } else if (line == 5) {
        PORTB.OUTCLR = (1U << 5);
        PORTB.DIRSET = (1U << 5);
    }
}

static void led_set_single(uint8_t a, uint8_t k) {
    leds_all_off();
    led_line_high(a);
    led_line_low(k);
}

static uint16_t adc_convert(uint8_t mux) {
    ADC0.MUXPOS = mux;
    ADC0.COMMAND = ADC_STCONV_bm;
    while (!(ADC0.INTFLAGS & ADC_RESRDY_bm)) {
    }
    uint16_t r = ADC0.RES;
    ADC0.INTFLAGS = ADC_RESRDY_bm;
    return r;
}

static void cvd_sample_once(uint8_t pin_bm, uint8_t ain_mux, uint16_t *out_hi, uint16_t *out_lo) {
    /* Half-cycle 1: C_SH discharged to GND, pad charged to VDD */
    (void)adc_convert(ADC_MUXPOS_GND_gc);
    PORTA.OUTSET = pin_bm;
    PORTA.DIRSET = pin_bm;
    _delay_us(5);
    PORTA.DIRCLR = pin_bm;
    PORTA.OUTCLR = pin_bm;
    *out_hi = adc_convert(ain_mux);

    /* Half-cycle 2: C_SH charged to VDD via PA1, pad discharged to GND */
    (void)adc_convert(ADC_MUXPOS_AIN1_gc);
    PORTA.OUTCLR = pin_bm;
    PORTA.DIRSET = pin_bm;
    _delay_us(5);
    PORTA.DIRCLR = pin_bm;
    *out_lo = adc_convert(ain_mux);
}

static uint16_t touch_read_16(uint8_t ch, uint16_t *avg_hi, uint16_t *avg_lo) {
    uint8_t pin_bm = touch_bm[ch];
    uint8_t ain_mux = touch_mux[ch];
    uint8_t other_bm = (uint8_t)((PIN4_bm | PIN5_bm | PIN7_bm) & (uint8_t)~pin_bm);

    /* Keep non-active touch pads grounded LOW as a quiet shield */
    PORTA.OUTCLR = other_bm;
    PORTA.DIRSET = other_bm;

    uint16_t sum = 0;
    uint16_t sum_hi = 0;
    uint16_t sum_lo = 0;
    for (uint8_t i = 0; i < 16; i++) {
        uint16_t v_hi = 0, v_lo = 0;
        cvd_sample_once(pin_bm, ain_mux, &v_hi, &v_lo);
        sum_hi += v_hi;
        sum_lo += v_lo;
        sum += (uint16_t)(v_hi + 1024U - v_lo);
    }

    /* Leave active pad grounded LOW after sampling */
    PORTA.OUTCLR = pin_bm;
    PORTA.DIRSET = pin_bm;

    if (avg_hi) {
        *avg_hi = sum_hi >> 4;
    }
    if (avg_lo) {
        *avg_lo = sum_lo >> 4;
    }
    return sum;
}

static void write_eeprom_diag(const uint8_t *buf, uint8_t len) {
    while (NVMCTRL.STATUS & NVMCTRL_EEBUSY_bm) {
    }
    volatile uint8_t *ee = (volatile uint8_t *)EEPROM_START;
    for (uint8_t i = 0; i < len; i++) {
        ee[i] = buf[i];
    }
    _PROTECTED_WRITE_SPM(NVMCTRL.CTRLA, NVMCTRL_CMD_PAGEERASEWRITE_gc);
    while (NVMCTRL.STATUS & NVMCTRL_EEBUSY_bm) {
    }
}

static void show_touched_leds_12ms(const uint8_t touched[3]) {
    led_pair_t active[17];
    uint8_t cnt = 0;

    if (touched[0]) {
        for (uint8_t i = 0; i < 6; i++) {
            active[cnt++] = t1_leds[i];
        }
    }
    if (touched[1]) {
        for (uint8_t i = 0; i < 6; i++) {
            active[cnt++] = t2_leds[i];
        }
    }
    if (touched[2]) {
        for (uint8_t i = 0; i < 5; i++) {
            active[cnt++] = t3_leds[i];
        }
    }

    if (cnt == 0) {
        return;
    }

    /* Total ~12 ms across cycles */
    uint8_t cycles = (uint8_t)(30U / cnt);
    if (cycles == 0) {
        cycles = 1;
    }
    for (uint8_t c = 0; c < cycles; c++) {
        for (uint8_t i = 0; i < cnt; i++) {
            led_set_single(active[i].a, active[i].k);
            _delay_us(400);
        }
    }
    leds_all_off();
}

int main(void) {
    leds_all_off();

    /* Disable digital input buffers on analog/unused pins */
    PORTA.PIN1CTRL = PORT_ISC_INPUT_DISABLE_gc;
    PORTA.PIN2CTRL = PORT_ISC_INPUT_DISABLE_gc;
    PORTA.PIN3CTRL = PORT_ISC_INPUT_DISABLE_gc;
    PORTA.PIN4CTRL = PORT_ISC_INPUT_DISABLE_gc;
    PORTA.PIN5CTRL = PORT_ISC_INPUT_DISABLE_gc;
    PORTA.PIN7CTRL = PORT_ISC_INPUT_DISABLE_gc;
    PORTB.PIN2CTRL = PORT_ISC_INPUT_DISABLE_gc;
    PORTB.PIN3CTRL = PORT_ISC_INPUT_DISABLE_gc;

    /* PA1 driven OUTPUT HIGH as VDD pre-charge reference for C_SH */
    PORTA.OUTSET = PIN1_bm;
    PORTA.DIRSET = PIN1_bm;

    /* Configure ADC0: VDD ref, SAMPCAP=0 (~10pF S&H), DIV4 (~833 kHz) */
    ADC0.CTRLB = ADC_SAMPNUM_ACC1_gc;
    ADC0.CTRLC = ADC_REFSEL_VDDREF_gc | ADC_PRESC_DIV4_gc;
    ADC0.CTRLD = ADC_INITDLY_DLY16_gc;
    ADC0.SAMPCTRL = 4;
    ADC0.CTRLA = ADC_ENABLE_bm;

    _delay_ms(150);

    uint16_t base[3] = {0, 0, 0};
    uint16_t avg_hi[3] = {0, 0, 0};
    uint16_t avg_lo[3] = {0, 0, 0};

    for (uint8_t ch = 0; ch < 3; ch++) {
        uint32_t acc = 0;
        uint32_t acc_hi = 0;
        uint32_t acc_lo = 0;
        for (uint8_t n = 0; n < 16; n++) {
            uint16_t hi = 0, lo = 0;
            acc += touch_read_16(ch, &hi, &lo);
            acc_hi += hi;
            acc_lo += lo;
        }
        base[ch] = (uint16_t)(acc >> 4);
        avg_hi[ch] = (uint16_t)(acc_hi >> 4);
        avg_lo[ch] = (uint16_t)(acc_lo >> 4);
    }

    uint8_t diag[24] = {0};
    diag[0] = 0xA6;
    diag[1] = 0x01;
    for (uint8_t ch = 0; ch < 3; ch++) {
        uint8_t off = (uint8_t)(2U + ch * 6U);
        diag[off + 0] = (uint8_t)(avg_hi[ch] & 0xFFU);
        diag[off + 1] = (uint8_t)(avg_hi[ch] >> 8);
        diag[off + 2] = (uint8_t)(avg_lo[ch] & 0xFFU);
        diag[off + 3] = (uint8_t)(avg_lo[ch] >> 8);
        diag[off + 4] = (uint8_t)(base[ch] & 0xFFU);
        diag[off + 5] = (uint8_t)(base[ch] >> 8);
    }
    diag[20] = 0x5A;
    diag[21] = 0x00;
    write_eeprom_diag(diag, 24);

    /* Calibration complete signal: flash D1 twice */
    for (uint8_t k = 0; k < 2; k++) {
        led_set_single(0, 1);
        _delay_ms(100);
        leds_all_off();
        _delay_ms(100);
    }

    const int16_t on_thr[3] = { 70, 50, 70 };
    const int16_t off_thr[3] = { 35, 25, 35 };
    uint8_t touched[3] = { 0, 0, 0 };
    uint8_t loop_cnt = 0;

    while (1) {
        leds_all_off();

        for (uint8_t ch = 0; ch < 3; ch++) {
            uint16_t val = touch_read_16(ch, NULL, NULL);
            int16_t delta = (int16_t)val - (int16_t)base[ch];

            if (!touched[ch]) {
                if (delta >= on_thr[ch]) {
                    touched[ch] = 1;
                } else if (delta < -10) {
                    if (base[ch] >= 4U) {
                        base[ch] -= 4U;
                    }
                } else if ((loop_cnt & 0x07U) == 0U && delta > -40 && delta < 40) {
                    if (val > base[ch]) {
                        base[ch]++;
                    } else if (val < base[ch]) {
                        base[ch]--;
                    }
                }
            } else {
                if (delta <= off_thr[ch]) {
                    touched[ch] = 0;
                }
            }
        }

        if (touched[0] || touched[1] || touched[2]) {
            show_touched_leds_12ms(touched);
        } else {
            if ((loop_cnt % 60U) == 0U) {
                led_set_single(0, 1);
                _delay_ms(12);
                leds_all_off();
            } else {
                _delay_ms(12);
            }
        }

        loop_cnt++;
    }
}
