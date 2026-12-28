#include <avr/io.h>
#include <util/delay.h>
#include <stdint.h>

#define TWI_TIMEOUT 10000U
#define LIS3DH_ADDR 0x19U

typedef struct {
    uint8_t a;
    uint8_t k;
} led_pair_t;

static const led_pair_t leds[30] = {
    {0,1}, {5,2}, {2,5}, {4,5}, {5,4}, {2,4}, {4,2}, {4,3}, {3,4}, {3,2},
    {2,3}, {5,3}, {3,5}, {5,1}, {1,5}, {4,1}, {1,4}, {3,1}, {1,3}, {2,1},
    {1,2}, {5,0}, {0,5}, {4,0}, {0,4}, {3,0}, {0,3}, {2,0}, {0,2}, {1,0}
};

/* Clockwise unit edge tangent vectors scaled by 127 (from PCB coordinates) */
static const int8_t tx[30] = {
    98, 91, 116, 127, 120, 96, 45, 1, 1, -50,
    -85, -85, -85, -85, -126, -126, -85, -85, -85, -85,
    -50, 1, 1, 45, 96, 120, 127, 116, 91, 98
};

static const int8_t ty[30] = {
    -81, -88, -52, 0, 42, 83, 119, 127, 127, 117,
    95, 95, 95, 95, 18, -18, -95, -95, -95, -95,
    -117, -127, -127, -119, -83, -42, 0, 52, 88, 81
};

static uint8_t phase_led[6][6];
static uint8_t bright[30];

static int16_t fluid[30];
static int16_t vel[30];
static int16_t flow[30];
static int16_t gx, gy, gz;
static uint16_t energy = 0;

/* --- TWI0 Helpers --- */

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

/* --- Charlieplexing 5-bit BCM Display Engine --- */

static void leds_all_off(void) {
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
    uint8_t pc_dir = 0;
    uint8_t pc_out = 0;
    uint8_t pb_dir = 0;
    uint8_t pb_out = 0;

    if (hi < 4) {
        uint8_t bm = (uint8_t)(1U << hi);
        pc_dir |= bm;
        pc_out |= bm;
    } else {
        uint8_t bm = (uint8_t)(1U << hi); /* bit 4 or 5 */
        pb_dir |= bm;
        pb_out |= bm;
    }

    pc_dir |= (lo_mask & 0x0FU);
    pb_dir |= (lo_mask & 0x30U);

    if (pc_out) {
        PORTC.OUTSET = pc_out;
    }
    if (pc_dir) {
        PORTC.DIRSET = pc_dir;
    }
    if (pb_out) {
        PORTB.OUTSET = pb_out;
    }
    if (pb_dir) {
        PORTB.DIRSET = pb_dir;
    }
}

static void render_bcm_frame(void) {
    for (uint8_t hi = 0; hi < 6; hi++) {
        for (uint8_t b = 0; b < 5; b++) {
            uint8_t bit_mask = (uint8_t)(1U << b);
            uint8_t lo_mask = 0;
            for (uint8_t lo = 0; lo < 6; lo++) {
                uint8_t idx = phase_led[hi][lo];
                if (idx != 0xFFU && (bright[idx] & bit_mask)) {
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

/* --- Viscous Liquid Physics Engine --- */

static uint16_t abs16(int16_t v) {
    return (v < 0) ? (uint16_t)(-v) : (uint16_t)v;
}

static uint8_t read_lis3dh_xyz(int16_t *ax, int16_t *ay, int16_t *az) {
    uint8_t raw[6];
    if (twi_read_regs(LIS3DH_ADDR, 0xA8U, raw, 6) != 0) {
        return 0;
    }
    int16_t rx = (int16_t)(((uint16_t)raw[1] << 8) | raw[0]);
    int16_t ry = (int16_t)(((uint16_t)raw[3] << 8) | raw[2]);
    int16_t rz = (int16_t)(((uint16_t)raw[5] << 8) | raw[4]);
    /* Shift by 4: 1g ~= 512, +/-4g ~= +/-2048 */
    *ax = rx >> 4;
    *ay = ry >> 4;
    *az = rz >> 4;
    return 1;
}

static void physics_init(void) {
    for (uint8_t i = 0; i < 30; i++) {
        fluid[i] = 256;
        vel[i] = 0;
        bright[i] = 0;
    }
    int16_t ax = 0, ay = 0, az = 512;
    if (read_lis3dh_xyz(&ax, &ay, &az)) {
        gx = ax;
        gy = ay;
        gz = az;
    } else {
        gx = 0;
        gy = 0;
        gz = 512;
    }
    energy = 0;
}

static void physics_tick(void) {
    int16_t ax = 0, ay = 0, az = 0;
    if (!read_lis3dh_xyz(&ax, &ay, &az)) {
        return;
    }

    /* Slow gravity tracker (tau ~ 0.3s at 55 Hz) */
    gx += (ax - gx) >> 4;
    gy += (ay - gy) >> 4;
    gz += (az - gz) >> 4;

    int16_t dx = ax - gx;
    int16_t dy = ay - gy;
    int16_t dz = az - gz;

    uint16_t mag = abs16(dx) + abs16(dy) + abs16(dz);

    const uint16_t deadzone = 26U;
    uint16_t target = 0;
    if (mag > deadzone) {
        uint32_t boost = (uint32_t)(mag - deadzone) * 6UL;
        target = (boost > 1024UL) ? 1024U : (uint16_t)boost;
    }

    if (target > energy) {
        uint16_t diff = target - energy;
        uint16_t step = diff >> 2;
        if (step == 0) { step = 1; }
        energy += step;
    } else if (energy > 0) {
        uint16_t drop = (energy >> 6) + 1U;
        energy = (energy > drop) ? (energy - drop) : 0U;
    }

    /* Gravity pull scales gently with energy so light motion keeps liquid spread */
    int16_t g_scale = (energy > 128U) ? (int16_t)((energy - 128U) >> 3) : 0; /* 0..112 */
    int16_t fx = -(dx * 3) - (int16_t)(((int32_t)gx * g_scale) >> 9);
    int16_t fy = -(dy * 3) - (int16_t)(((int32_t)gy * g_scale) >> 9);

    for (uint8_t i = 0; i < 30; i++) {
        uint8_t nxt = (uint8_t)((i + 1U == 30U) ? 0U : (i + 1U));
        int16_t tang = (int16_t)(((int32_t)fx * tx[i] + (int32_t)fy * ty[i]) >> 10);
        int16_t press = (fluid[i] - fluid[nxt]) >> 4;
        int16_t v = (int16_t)(((int32_t)vel[i] * 13L) >> 4) + tang + press;
        if (v > 220) { v = 220; }
        if (v < -220) { v = -220; }
        vel[i] = v;
    }

    for (uint8_t i = 0; i < 30; i++) {
        uint8_t nxt = (uint8_t)((i + 1U == 30U) ? 0U : (i + 1U));
        int16_t v = vel[i];
        int16_t f = 0;
        if (v > 0 && fluid[i] > 0) {
            f = (int16_t)(((int32_t)fluid[i] * v) >> 9);
            int16_t half = fluid[i] >> 1;
            if (f > half) { f = half; }
        } else if (v < 0 && fluid[nxt] > 0) {
            f = (int16_t)(((int32_t)fluid[nxt] * v) >> 9); /* negative */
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

    /* Gentle relaxation toward uniform 256 when energy is low */
    if (energy < 180U) {
        for (uint8_t i = 0; i < 30; i++) {
            if (fluid[i] > 256) {
                fluid[i] -= ((fluid[i] - 256) >> 4) + 1;
            } else if (fluid[i] < 256) {
                fluid[i] += ((256 - fluid[i]) >> 4) + 1;
            }
        }
    }

    /* Map (fluid[i], energy) -> bright[i] (0..31) */
    if (energy < 12U) {
        for (uint8_t i = 0; i < 30; i++) {
            bright[i] = 0;
        }
        return;
    }

    if (energy < 180U) {
        /* Gentle motion: all 30 LEDs dimly glowing (1..4) */
        uint8_t dim = (uint8_t)(1U + ((energy - 12U) * 3U) / 168U);
        if (dim > 4U) { dim = 4U; }
        for (uint8_t i = 0; i < 30; i++) {
            uint16_t b = (uint16_t)(((uint32_t)dim * (uint16_t)(fluid[i] > 0 ? fluid[i] : 0)) >> 8);
            if (b == 0U && fluid[i] > 64) { b = 1U; }
            if (b > 31U) { b = 31U; }
            bright[i] = (uint8_t)b;
        }
    } else {
        /* Faster shaking: empty LEDs turn off, dense liquid shines brightly */
        int16_t cut = (int16_t)(((uint32_t)(energy - 180U) * 200UL) >> 10); /* 0..165 */
        uint16_t gain = (uint16_t)(4U + ((energy - 180U) >> 5)); /* 4..30 */
        for (uint8_t i = 0; i < 30; i++) {
            int16_t excess = fluid[i] - cut;
            if (excess <= 0) {
                bright[i] = 0;
            } else {
                uint32_t b = ((uint32_t)excess * gain) >> 8;
                if (b == 0UL) { b = 1UL; }
                if (b > 31UL) { b = 31UL; }
                bright[i] = (uint8_t)b;
            }
        }
    }
}

static void write_eeprom_boot(uint8_t who_am_i, uint8_t status) {
    while (NVMCTRL.STATUS & NVMCTRL_EEBUSY_bm) {
    }
    volatile uint8_t *ee = (volatile uint8_t *)EEPROM_START;
    ee[0] = 0xA7;
    ee[1] = who_am_i;
    ee[2] = status;
    ee[3] = 0x5A;
    _PROTECTED_WRITE_SPM(NVMCTRL.CTRLA, NVMCTRL_CMD_PAGEERASEWRITE_gc);
    while (NVMCTRL.STATUS & NVMCTRL_EEBUSY_bm) {
    }
}

int main(void) {
    /* Switch runtime clock to 5 MHz (20 MHz / 4) - safe down to 1.8V */
    _PROTECTED_WRITE(CLKCTRL.MCLKCTRLB, CLKCTRL_PDIV_4X_gc | CLKCTRL_PEN_bm);

    leds_all_off();

    /* Disable digital input buffers on unused and touch pins */
    PORTA.PIN1CTRL = PORT_ISC_INPUT_DISABLE_gc;
    PORTA.PIN2CTRL = PORT_ISC_INPUT_DISABLE_gc;
    PORTA.PIN3CTRL = PORT_ISC_INPUT_DISABLE_gc;
    PORTA.PIN4CTRL = PORT_ISC_INPUT_DISABLE_gc;
    PORTA.PIN5CTRL = PORT_ISC_INPUT_DISABLE_gc;
    PORTA.PIN7CTRL = PORT_ISC_INPUT_DISABLE_gc;
    PORTB.PIN2CTRL = PORT_ISC_INPUT_DISABLE_gc;
    PORTB.PIN3CTRL = PORT_ISC_INPUT_DISABLE_gc;

    init_phase_lut();
    _delay_ms(40);

    /* Initialize TWI0 (~96 kHz at 5 MHz) */
    TWI0.MBAUD = 20;
    TWI0.MCTRLA = TWI_ENABLE_bm;
    TWI0.MSTATUS = TWI_BUSSTATE_IDLE_gc;

    uint8_t who_am_i = 0xFF;
    uint8_t status = 1;
    if (twi_read_regs(LIS3DH_ADDR, 0x0FU, &who_am_i, 1) == 0 && who_am_i == 0x33U) {
        if (twi_write_reg(LIS3DH_ADDR, 0x20U, 0x57U) == 0 &&
            twi_write_reg(LIS3DH_ADDR, 0x23U, 0x90U) == 0) {
            status = 0;
        } else {
            status = 2;
        }
    }

    write_eeprom_boot(who_am_i, status);
    _delay_ms(30);
    physics_init();

    while (1) {
        physics_tick();
        for (uint8_t f = 0; f < 4; f++) {
            render_bcm_frame();
        }
    }
}
