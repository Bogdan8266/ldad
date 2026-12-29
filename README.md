![MCU](https://img.shields.io/badge/MCU-ATtiny1616-009688?style=for-the-badge&logo=microchip&logoColor=white)
![KiCad](https://img.shields.io/badge/KiCad-PCB_2--Layer-blue?style=for-the-badge&logo=kicad&logoColor=white)
![Power](https://img.shields.io/badge/Power-CR2032-orange?style=for-the-badge&logo=battery)
![Flash](https://img.shields.io/badge/Flash-15.7_KB_/_16_KB-purple?style=for-the-badge)
![Silkscreen](https://img.shields.io/badge/Silkscreen-JLCPCB_Multi--Color_UV-red?style=for-the-badge)

# ldad

A heart-shaped interactive PCB gift built around an **ATtiny1616** microcontroller, **30 charlieplexed 0603 LEDs**, a **LIS3DH** 3-axis accelerometer, and **3 capacitive touch zones**, powered by a single **CR2032** coin cell.

The board uses **JLCPCB multi-color UV silkscreen** exported directly from KiCad using [kicad-jlc-colorful-silkscreen](https://github.com/Bogdan8266/kicad-jlc-colorful-silkscreen), without rebuilding the layout in EasyEDA.

![ldad front view](pics/photo_1_2026-12-21_20-37-144.jpg)

---

## Hardware Overview

2-layer PCB designed in KiCad (`ldad/ldad.kicad_pcb`), hand-soldered from the BOM in [`ldad.csv`](ldad.csv):

| Designator | Part | Qty | Package / Notes |
| :--- | :--- | :---: | :--- |
| **U1** | `ATtiny1616-S` | 1 | `SOIC-20W` (16 KB Flash, 2 KB SRAM, 256 B EEPROM) |
| **U2** | `LIS3DH` | 1 | `LGA-16` 3x3 mm 3-axis accelerometer (`TWI0` / I2C address `0x19`) |
| **D1–D30** | Red 0603 LEDs | 30 | `LED_0603` hand-solder pads arranged around the heart outline |
| **R1–R6** | 100 Ω | 6 | `0805` charlieplex current-limiting resistors |
| **R7–R8** | 10 kΩ | 2 | `0805` I2C pull-ups |
| **C1, C3** | 0.1 µF | 2 | `0805` decoupling capacitors |
| **C2** | 47 µF | 1 | `0805` bulk capacitor |
| **C4** | 10 µF | 1 | `0805` capacitor |
| **BT1** | `CR2032` holder | 1 | Multicomp `BC-2001` 1x2032 battery holder |
| **TP1–TP3** | Test points | 3 | `D1.5 mm` programming / power pads (`PA0/UPDI`, `GND`, `VCC`) |

---

## Photos

**ATtiny1616, LIS3DH, and UV-printed silkscreen texture**
![ATtiny1616 and LIS3DH macro](pics/photo_2_2026-12-21_20-37-14.jpg)

**0603 LEDs and textured multi-color silkscreen close-up**
![0603 LEDs close-up](pics/photo_3_2026-12-21_20-37-14.jpg)

**Back side with CR2032 coin-cell holder**
![Back side with CR2032](pics/photo_4_2026-12-21_20-37-14.jpg)

**Back silkscreen detail (`github.com/Bogdan8266/ldad`)**
![Back silkscreen detail](pics/photo_5_2026-12-21_20-37-14.jpg)

---

## Charlieplexed LED Matrix & BCM Driver

All **30 LEDs** are driven from only **6 GPIO pins** (`PC0–PC3` and `PB4–PB5`, `6 × 5 = 30`) through six 100 Ω resistors using Hi-Z tri-state charlieplexing:

* Unused lines are switched to high impedance (`DIRCLR` / `OUTCLR`) on every slice to prevent ghosting.
* Normal animations use **5-bit Binary Code Modulation (BCM)** temporally dithered over 4 Bayer-ordered frames (`{0, 2, 1, 3}`) for an effective **7-bit brightness range (`0..124`)**.
* POV modes switch to a dedicated fast 6-phase column scan driving `D8–D14` along the left edge of the heart.

---

## Capacitive Touch & Controls

Three PCB copper pads (`PA4`, `PA5`, `PA7`) are read with an **8-sample differential CVD** (Capacitive Voltage Divider) engine using `ADC0` and `PA1` precharge, with automatic baseline tracking, debounce, and stuck-pad recalibration (~2.5 s).

| State | Gesture | Action |
| :--- | :--- | :--- |
| **Sleep** | Hold any pad (`> ~1.0 s`) | Wake up into saved default mode |
| **Active** | Right pad double-tap | Next mode |
| **Active** | Left pad double-tap | Previous mode |
| **Active** | Bottom pad hold (`>= ~0.7 s`) | Enter mode selection menu |
| **Active** | Bottom pad double-tap | Manual sleep |
| **Menu** | Right / Left pad tap or double-tap | Cycle mode selection |
| **Menu** | Bottom pad tap or hold | Save selected mode to EEPROM as default and exit menu |

---

## Effects & POV Air-Writing

The main firmware (`firmware/ldad_gift`) packs **15 interactive modes**, smooth wake/sleep fades, particle gather/disperse menu transitions, and EEPROM persistence (XOR-checksummed default mode):

| Mode | Name | Description |
| :---: | :--- | :--- |
| `0` | Stepped Pulse | 4-level brightness pulse across all 30 LEDs |
| `1` | Smooth Breath | Raised-cosine gamma-corrected breathing (default) |
| `2` | Shimmering Pulse | Base breathing modulated per LED with independent phases/speeds |
| `3` | Liquid (Water) | Fixed-point 1D ring fluid physics with low damping driven by LIS3DH |
| `4` | Liquid (Honey) | Medium-viscosity fluid simulation reacting to tilt and shake |
| `5` | Liquid (Thick Lava) | Heavy-viscosity slow fluid simulation |
| `6` | POV `"БОДЯ"` | Persistence-of-vision air-writing synced to 400 Hz X-axis swings |
| `7` | POV `"ВАЛЕРІЯ"` | Persistence-of-vision air-writing synced to 400 Hz X-axis swings |
| `8` | POV `"LOVE"` | Persistence-of-vision air-writing synced to 400 Hz X-axis swings |
| `9` | Heart Fill & Drain | Symmetrical fill/pulse/drain sweep from top to tip |
| `10` | Dual Comets | Pair of mirrored comets bouncing along both halves of the heart |
| `11` | Fireflies | Six fading fireflies spawned with a 16-bit LFSR PRNG |
| `12` | Gravity Jewel | Bright bead that rolls to the lowest side of the heart under gravity |
| `13` | Shake Sparkles | Shaking spawns random decaying sparks across the ring |
| `14` | Orbiting Halo | Smooth 360° rotating light halo |

In POV modes (`6–8`), the **LIS3DH** switches to **400 Hz ODR** to track swing peaks, adaptively lock the half-swing period, and apply sinusoidal velocity compensation plus per-row horizontal offsets (`D8–D14`) to compensate for the curved heart edge. In idle state, 2/3/4 dim beacon LEDs indicate which POV word is selected.

---

## Power Management

Designed for long standby life from a single **CR2032** coin cell:

* Runtime clock divided down to **5 MHz** (`20 MHz / 4`) with digital input buffers disabled on unused and analog pins.
* Auto-sleep triggers after `750` idle ticks without touch input.
* In sleep (`SLEEP_MODE_PWR_DOWN`), the **LIS3DH** is powered down (`~0.5 µA`), `TCA0` and `ADC0` are stopped, and the **RTC PIT** (`INT1K`, 256 cycles ≈ `250 ms`) wakes briefly to poll the 3 touch pads.
* Waking requires **5 consecutive checks (`> ~1.0 s`)** of continuous touch to avoid accidental turn-ons in a pocket or bag.

---

## Firmware

Built in C for `ATtiny1616`. Measured size of `firmware/ldad_gift/ldad_gift.elf` via `avr-size`:

* **Flash:** `15,698` bytes `.text` + `4` bytes `.data` = **`15,702` bytes** (~95.8% of 16 KB)
* **RAM:** `4` bytes `.data` + `421` bytes `.bss` = **`425` bytes** (~20.8% of 2 KB)

Firmware directories:

* `firmware/ldad_gift/` — final gift firmware (15 modes, BCM, CVD touch, POV, sleep/wake, EEPROM menu)
* `firmware/diag_test/` — initial hardware diagnostics
* `firmware/touch_test/` — capacitive touch calibration and testing
* `firmware/liquid_motion/` — standalone liquid-physics prototype

---

## Multi-Color UV Silkscreen (KiCad -> JLCPCB)

JLCPCB officially expects multi-color UV silkscreen packages to be exported from EasyEDA Pro. Rather than recreating the PCB there, the fabrication package (`ldad/ldad_jlcpcb_colorful.zip`) was generated directly from KiCad using my plugin: **[kicad-jlc-colorful-silkscreen](https://github.com/Bogdan8266/kicad-jlc-colorful-silkscreen)**.

One lesson from the physical boards: the dark artwork came out more subtle than expected under UV print, so a brighter, higher-contrast color palette would make the surface pattern stand out much better on a future revision.

---

## Repository Structure

* `ldad/` — KiCad schematic, PCB layout, Gerbers, and `ldad_jlcpcb_colorful.zip`
* `firmware/` — ATtiny1616 C firmware projects and prebuilt `.elf`/`.hex` binaries
* `pics/` — photos of the assembled PCB
* `ldad.csv` — bill of materials
* `ATtiny1614-16-17-DataSheet-DS40002204A.pdf` — MCU datasheet
