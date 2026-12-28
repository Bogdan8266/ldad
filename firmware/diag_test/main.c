#include <avr/io.h>
#include <util/delay.h>
#include <stdint.h>

#define TWI_TIMEOUT 10000U

typedef struct {
    uint8_t a;
    uint8_t k;
} led_pair_t;

static const led_pair_t leds[30] = {
    {0,1}, {5,2}, {2,5}, {4,5}, {5,4}, {2,4}, {4,2}, {4,3}, {3,4}, {3,2},
    {2,3}, {5,3}, {3,5}, {5,1}, {1,5}, {4,1}, {1,4}, {3,1}, {1,3}, {2,1},
    {1,2}, {5,0}, {0,5}, {4,0}, {0,4}, {3,0}, {0,3}, {2,0}, {0,2}, {1,0}
};

static uint8_t twi_wait_wif(void) {
    uint16_t t = TWI_TIMEOUT;
    while (!(TWI0.MSTATUS & TWI_WIF_bm)) {
        if (--t == 0) {
            return 0;
        }
    }
    return 1;
}

static uint8_t twi_wait_rif(void) {
    uint16_t t = TWI_TIMEOUT;
    while (!(TWI0.MSTATUS & TWI_RIF_bm)) {
        if (--t == 0) {
            return 0;
        }
    }
    return 1;
}

static void twi_stop(void) {
    TWI0.MCTRLB = TWI_MCMD_STOP_gc;
}

static void twi_recover(void) {
    TWI0.MSTATUS = TWI_RIF_bm | TWI_WIF_bm | TWI_BUSERR_bm | TWI_ARBLOST_bm | TWI_BUSSTATE_IDLE_gc;
}

/* Returns: 0 = ACK, 1 = NACK, 2 = bus error / timeout */
static uint8_t twi_probe_addr(uint8_t addr7) {
    TWI0.MADDR = (uint8_t)(addr7 << 1);
    if (!twi_wait_wif()) {
        twi_recover();
        return 2;
    }
    if (TWI0.MSTATUS & (TWI_BUSERR_bm | TWI_ARBLOST_bm)) {
        twi_recover();
        return 2;
    }
    uint8_t nack = (TWI0.MSTATUS & TWI_RXACK_bm) ? 1 : 0;
    twi_stop();
    return nack;
}

/* Returns: 0 = OK, 1 = NACK, 2 = bus error / timeout */
static uint8_t twi_write_reg(uint8_t addr7, uint8_t reg, uint8_t val) {
    TWI0.MADDR = (uint8_t)(addr7 << 1);
    if (!twi_wait_wif()) {
        twi_recover();
        return 2;
    }
    if (TWI0.MSTATUS & (TWI_BUSERR_bm | TWI_ARBLOST_bm)) {
        twi_recover();
        return 2;
    }
    if (TWI0.MSTATUS & TWI_RXACK_bm) {
        twi_stop();
        return 1;
    }

    TWI0.MDATA = reg;
    if (!twi_wait_wif()) {
        twi_recover();
        return 2;
    }
    if (TWI0.MSTATUS & TWI_RXACK_bm) {
        twi_stop();
        return 1;
    }

    TWI0.MDATA = val;
    if (!twi_wait_wif()) {
        twi_recover();
        return 2;
    }
    if (TWI0.MSTATUS & TWI_RXACK_bm) {
        twi_stop();
        return 1;
    }

    twi_stop();
    return 0;
}

/* Returns: 0 = OK, 1 = NACK, 2 = bus error / timeout */
static uint8_t twi_read_regs(uint8_t addr7, uint8_t reg, uint8_t *buf, uint8_t len) {
    TWI0.MADDR = (uint8_t)(addr7 << 1);
    if (!twi_wait_wif()) {
        twi_recover();
        return 2;
    }
    if (TWI0.MSTATUS & (TWI_BUSERR_bm | TWI_ARBLOST_bm)) {
        twi_recover();
        return 2;
    }
    if (TWI0.MSTATUS & TWI_RXACK_bm) {
        twi_stop();
        return 1;
    }

    TWI0.MDATA = reg;
    if (!twi_wait_wif()) {
        twi_recover();
        return 2;
    }
    if (TWI0.MSTATUS & TWI_RXACK_bm) {
        twi_stop();
        return 1;
    }

    /* Repeated start for read */
    TWI0.MADDR = (uint8_t)((addr7 << 1) | 0x01U);
    if (!twi_wait_rif()) {
        if (TWI0.MSTATUS & TWI_WIF_bm) {
            twi_stop();
            return 1;
        }
        twi_recover();
        return 2;
    }
    if (TWI0.MSTATUS & (TWI_BUSERR_bm | TWI_ARBLOST_bm)) {
        twi_recover();
        return 2;
    }

    for (uint8_t i = 0; i < len; i++) {
        if (i > 0) {
            if (!twi_wait_rif()) {
                twi_recover();
                return 2;
            }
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

static void flash_all_leds_ms(uint16_t total_ms) {
    /* Each 6-phase frame takes ~3 ms (6 * 500 us) */
    uint16_t frames = total_ms / 3U;
    for (uint16_t f = 0; f < frames; f++) {
        for (uint8_t hi = 0; hi < 6; hi++) {
            leds_all_off();
            led_line_high(hi);
            for (uint8_t lo = 0; lo < 6; lo++) {
                if (lo != hi) {
                    led_line_low(lo);
                }
            }
            _delay_us(500);
        }
    }
    leds_all_off();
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

int main(void) {
    leds_all_off();
    _delay_ms(50);

    /* Read idle PB0 (SCL) and PB1 (SDA) before enabling TWI */
    PORTB.DIRCLR = 0x03U;
    PORTB.PIN0CTRL = 0;
    PORTB.PIN1CTRL = 0;
    _delay_ms(2);
    uint8_t idle_pins = PORTB.IN & 0x03U;

    /* Initialize TWI0 (~95 kHz at 3.333 MHz) */
    TWI0.MBAUD = 12;
    TWI0.MCTRLA = TWI_ENABLE_bm;
    TWI0.MSTATUS = TWI_BUSSTATE_IDLE_gc;

    uint8_t scan_count = 0;
    uint8_t first_addr = 0xFF;
    for (uint8_t addr = 0x08; addr <= 0x77; addr++) {
        if (twi_probe_addr(addr) == 0) {
            if (scan_count == 0) {
                first_addr = addr;
            }
            scan_count++;
        }
    }

    uint8_t target_addr = 0x19;
    if (twi_probe_addr(0x19) != 0 && first_addr == 0x18) {
        target_addr = 0x18;
    }

    uint8_t who_am_i = 0xFF;
    uint8_t lis_status = 3;
    uint8_t xyz[6] = {0, 0, 0, 0, 0, 0};

    uint8_t rc = twi_read_regs(target_addr, 0x0F, &who_am_i, 1);
    if (rc == 0) {
        if (who_am_i == 0x33) {
            if (twi_write_reg(target_addr, 0x20, 0x57) == 0 &&
                twi_write_reg(target_addr, 0x23, 0x80) == 0) {
                _delay_ms(30);
                if (twi_read_regs(target_addr, 0xA8, xyz, 6) == 0) {
                    lis_status = 0;
                } else {
                    lis_status = 3;
                }
            } else {
                lis_status = 3;
            }
        } else {
            lis_status = 2;
        }
    } else if (rc == 1) {
        lis_status = 1;
    } else {
        lis_status = 3;
    }

    uint8_t diag[16] = {
        0xA5,
        idle_pins,
        scan_count,
        first_addr,
        lis_status,
        who_am_i,
        xyz[0], xyz[1], xyz[2], xyz[3], xyz[4], xyz[5],
        0x5A,
        0x00, 0x00, 0x00
    };
    write_eeprom_diag(diag, 16);

    while (1) {
        if (lis_status == 0) {
            for (uint8_t k = 0; k < 3; k++) {
                flash_all_leds_ms(200);
                _delay_ms(150);
            }
        } else {
            for (uint8_t k = 0; k < 3; k++) {
                led_set_single(0, 1);
                _delay_ms(200);
                leds_all_off();
                _delay_ms(200);
            }
        }

        for (uint8_t i = 0; i < 30; i++) {
            led_set_single(leds[i].a, leds[i].k);
            _delay_ms(90);
        }
        leds_all_off();
        _delay_ms(200);
    }
}
