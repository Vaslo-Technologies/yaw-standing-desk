// Pin map for the HAT Panel V1.0 board.
//
// ESP32-S3 reserved-pin reminders:
//   * GPIO 19/20 = USB D-/D+ — used for programming. Do not route to LCD.
//   * GPIO 26..32 = SPI flash. On octal-PSRAM modules also 33..37. Off limits.
//   * Strapping pins: 0, 3, 45, 46. If wired to the panel, ensure boot-time
//     level is compatible.

#pragma once

// ---- LCD: ILI9488, 8-bit Intel 8080 parallel ----

// 8 data lines, D0 = LSB.
#define LCD_PIN_D0      47
#define LCD_PIN_D1      21
#define LCD_PIN_D2      14
#define LCD_PIN_D3      13
#define LCD_PIN_D4      12
#define LCD_PIN_D5      11
#define LCD_PIN_D6      10
#define LCD_PIN_D7      9

// i80 control signals
#define LCD_PIN_WR      6   // WR / WRX — write strobe (driven by esp_lcd)
#define LCD_PIN_DC      5   // RS / D/CX — data/command select (driven by esp_lcd)
#define LCD_PIN_CS      4   // CSX — chip select (driven by esp_lcd)
#define LCD_PIN_RD      7   // RD / RDX — read strobe; not driven in MCU 8080
                            // write path, ESP just parks it permanently HIGH.
#define LCD_PIN_RST     -1  // RESX not wired to ESP; board has a 3V3 pullup.
                            // SW reset (0x01 over the bus) is used instead.
#define LCD_PIN_BL      8   // backlight, active high

#define LCD_BL_ON_LEVEL 1
// Backlight dimming by PWM on LCD_PIN_BL (display_power.c). Set to 0 for
// plain on/off if the backlight circuit of a board revision cannot follow
// the PWM (slow switch, LED driver with a low maximum dimming frequency).
#define LCD_BL_PWM      1
#define LCD_BL_PWM_HZ   20000   // above the audible range

// Panel resolution (landscape: H/V swapped relative to ILI9488 native 320x480)
#define LCD_H_RES       480
#define LCD_V_RES       320

// i80 bus clock. ILI9488 datasheet: tWR=66 ns -> 15 MHz max.
// Start at 10 MHz; can be bumped to 15-20 MHz once stable.
#define LCD_PCLK_HZ     (10 * 1000 * 1000)

// Orientation — depends on how the panel is mounted on the board.
// Landscape: SWAP_XY enables MADCTL MV bit. If image ends up upside down
// or mirrored along one axis, flip the matching MIRROR_* flag.
#define LCD_MIRROR_X    false
#define LCD_MIRROR_Y    false
#define LCD_SWAP_XY     true
#define LCD_INVERT_COLOR false

// ---- Touch: I2C ----
// Shared I2C bus for both controllers; touch_init.c probes which one
// responds and picks the matching driver.
#define TOUCH_PIN_SDA   17
#define TOUCH_PIN_SCL   18
// INT pin intentionally -1 -> esp_lvgl_port falls back to polling mode
// (about 30 Hz I2C reads).
//
// The current AliExpress 3.5" panel ships an FT6236 clone whose INT
// mode is non-functional: it ACKs the G_MODE (0xA4) trigger-mode write
// but the value never sticks (readback = 0x00), and the INT line is
// effectively driven by the pullup alone (confirmed on scope). Polling
// is reliable.
//
// For a panel with a real FT6236/GT911:
//   1. Set this to the actual GPIO and solder a 10k pullup to 3V3.
//   2. touch_init.c already writes G_MODE=Trigger and enables the
//      internal pull-up.
//   3. esp_lvgl_port will switch the indev to EVENT mode on its own.
#define TOUCH_PIN_INT   -1
#define TOUCH_PIN_RST   15
#define TOUCH_I2C_HZ    (400 * 1000)

// Touch axis transform is now derived at boot from the four-corner
// calibration screen (see firmware/main/scr_calib.c). The chip itself
// is configured with neutral flags so we see its raw output; the
// transform is applied in custom_touch_read in main.c.

// ---- HAT Bus: UART link to the YAW driver board (CTRL RJ45) ----
// Pins are named by their function ON THIS BOARD:
//   HATBUS_PIN_TX  GPIO40 — panel UART transmit
//   HATBUS_PIN_RX  GPIO41 — panel UART receive
//   HATBUS_PIN_RTR GPIO2  — spare/flow-control line, reserved (not
//                           driven by FW yet)
// The cable to the driver is a straight patch cable, so the TX/RX
// crossover is on the panel board: panel TX (GPIO40) is wired to RJ45
// pin 4 (the driver's RX1) and panel RX (GPIO41) to RJ45 pin 5 (the
// driver's TX1). The RJ45 signal names (table in docs/pinout.md) are from
// the DRIVER's perspective.
// GND -> RJ45 pin 1; RJ45 pin 2 carries 5 V to the panel.
// GPIO 40/41 are the JTAG MTDO/MTDI pins — free unless JTAG debugging.
// NOTE: GPIO 35/36/37 are NOT usable on this N16R8 module (octal PSRAM).
#define HATBUS_UART_NUM 1
#define HATBUS_PIN_TX   40
#define HATBUS_PIN_RX   41
#define HATBUS_PIN_RTR  2
