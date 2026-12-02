# Third-party notices

> Draft. It lists what the build pulls in and what is converted into the repository; it is not
> legal advice. Versions are the ones pinned in the `dependencies.lock` files at the time of
> writing.

This repository contains original work (firmware, schematic, documentation) plus the
third-party material listed below. Most of it is **not stored in the repository**: the ESP-IDF
component manager downloads it at build time into `managed_components/`, and it ends up in the
firmware binaries. Each downloaded component carries its own licence file.

## In the repository (source form)

| Item | Where | Origin | Licence |
| --- | --- | --- | --- |
| Montserrat SemiBold, converted to LVGL bitmap fonts | `hat-panel-v1/ui/theme/fonts/font_hat_hero_96.c`, `font_hat_num_22.c`, `font_hat_num_28.c`, `font_hat_text_sb_16.c` | [Montserrat](https://github.com/JulietaUla/Montserrat), Copyright 2024 The Montserrat.Git Project Authors | SIL Open Font License 1.1 |
| Montserrat Medium and SemiBold, original font files (input of `hat-panel-v1/tools/gen_fonts.sh`) | `hat-panel-v1/tools/fonts/Montserrat-Medium.ttf`, `Montserrat-SemiBold.ttf`, licence `Montserrat-OFL.txt` | [Montserrat](https://github.com/JulietaUla/Montserrat), Copyright 2024 The Montserrat.Git Project Authors | SIL Open Font License 1.1 |
| Font Awesome 5 Free icons, converted to LVGL bitmap fonts | `hat-panel-v1/ui/theme/fonts/font_hat_icons_22.c` (lock, eye, eye-slash, lightbulb), `font_hat_icons_28.c` (cog, lightbulb, sliders-h, wifi, arrows-alt-v, palette) | [Font Awesome Free](https://fontawesome.com) by Fonticons, Inc., taken from `FontAwesome5-Solid+Brands+Regular.woff` as distributed with LVGL (`scripts/built_in_font/`) | Fonts: SIL Open Font License 1.1; icon designs: CC BY 4.0 |

The ILI9488 panel driver (`hat-panel-v1/firmware/main/bsp/lcd_panel_ili9488.c`) was written
for this project. It implements ESP-IDF's `esp_lcd` panel interface, following the structure of
the drivers in ESP-IDF, but contains no code copied from them.

The font `.c` files hold glyph bitmaps only. Their licences are next to them:
`OFL-Montserrat.txt` and `OFL-FontAwesome.txt`. The Montserrat source files are in the
repository (row below); the Font Awesome file is not, `hat-panel-v1/tools/gen_fonts.sh` takes
it from an LVGL checkout.

## In the firmware binaries (downloaded at build time)

### Framework

| Component | Version | Used by | Licence |
| --- | --- | --- | --- |
| [ESP-IDF](https://github.com/espressif/esp-idf) | 5.4.2 | driver, panel, Wi-Fi co-processor | Apache-2.0 |

ESP-IDF bundles further third-party code that is linked into the images, among others FreeRTOS
(MIT), lwIP (BSD-3-Clause), Mbed TLS (Apache-2.0), newlib (BSD-style licences), cJSON (MIT),
TLSF (BSD-3-Clause), wpa_supplicant (BSD-3-Clause) and Espressif's Wi-Fi, Bluetooth and PHY
libraries (Apache-2.0, distributed as binaries). The complete list is in ESP-IDF's
[Copyrights and Licenses](https://docs.espressif.com/projects/esp-idf/en/v5.4.2/esp32p4/COPYRIGHT.html).

### HAT driver (ESP32-P4), `hat-driver-v2/firmware/dependencies.lock`

| Component | Version | Licence |
| --- | --- | --- |
| [espressif/esp_hosted](https://components.espressif.com/components/espressif/esp_hosted) (ESP-Hosted-MCU, host side) | 2.12.7 | Apache-2.0 |
| [espressif/esp_wifi_remote](https://components.espressif.com/components/espressif/esp_wifi_remote) | 1.5.1 | Apache-2.0 |
| [espressif/wifi_remote_over_eppp](https://components.espressif.com/components/espressif/wifi_remote_over_eppp) | 0.3.2 | Apache-2.0 |
| [espressif/eppp_link](https://components.espressif.com/components/espressif/eppp_link) | 1.1.5 | Apache-2.0 |
| [espressif/esp_serial_slave_link](https://components.espressif.com/components/espressif/esp_serial_slave_link) | 1.1.2 | Apache-2.0 |
| [espressif/mdns](https://components.espressif.com/components/espressif/mdns) | 1.14.1 | Apache-2.0 |
| [espressif/led_strip](https://components.espressif.com/components/espressif/led_strip) | 2.5.5 | Apache-2.0 |

ESP-Hosted includes [protobuf-c](https://github.com/protobuf-c/protobuf-c) (BSD-2-Clause).

### Wi-Fi co-processor (ESP32-C6), built by `hat-driver-v2/firmware/tools/build_c6.sh`

The image is the unmodified `slave` project (`network_adapter`) of ESP-Hosted 2.12.7
(Apache-2.0), built against ESP-IDF 5.4.2. Its own manifest pulls in:

| Component | Version | Licence |
| --- | --- | --- |
| [espressif/mqtt](https://components.espressif.com/components/espressif/mqtt) | 1.1.0 | Apache-2.0 |
| [espressif/iperf](https://components.espressif.com/components/espressif/iperf) | 0.1.4 | Apache-2.0 |
| [espressif/iperf-cmd](https://components.espressif.com/components/espressif/iperf-cmd) | 0.1.4 | Apache-2.0 |
| [esp-qa/wifi-cmd](https://components.espressif.com/components/esp-qa/wifi-cmd) | 0.1.10 | Apache-2.0 |
| [esp-qa/ping-cmd](https://components.espressif.com/components/esp-qa/ping-cmd) | 1.0.0 | Apache-2.0 |

### HAT panel (ESP32-S3), `hat-panel-v1/firmware/dependencies.lock`

| Component | Version | Licence |
| --- | --- | --- |
| [lvgl/lvgl](https://github.com/lvgl/lvgl) | 9.2.2 | MIT |
| [espressif/esp_lvgl_port](https://components.espressif.com/components/espressif/esp_lvgl_port) | 2.4.4 | Apache-2.0 |
| [espressif/esp_lcd_touch](https://components.espressif.com/components/espressif/esp_lcd_touch) | 1.2.1 | Apache-2.0 |
| [espressif/esp_lcd_touch_ft5x06](https://components.espressif.com/components/espressif/esp_lcd_touch_ft5x06) | 1.1.0~1 | Apache-2.0 |
| [espressif/esp_lcd_touch_gt911](https://components.espressif.com/components/espressif/esp_lcd_touch_gt911) | 1.2.0~2 | Apache-2.0 |

The panel also uses fonts built into LVGL (`lv_font_montserrat_12`, `_14`, `_16`, `_20`, `_28`,
`_48`). They are Montserrat Medium (SIL Open Font License 1.1) with the Font Awesome 5 Free
symbols behind the `LV_SYMBOL_*` macros (fonts SIL OFL 1.1, icon designs CC BY 4.0).

## Tools (not shipped in the firmware)

| Tool | Used by | Licence |
| --- | --- | --- |
| [pyserial](https://github.com/pyserial/pyserial) | `tools/_miniterm.py` (serial monitor) | BSD-3-Clause |
| [esptool](https://github.com/espressif/esptool) | `tools/flash*.sh` | GPL-2.0-or-later (invoked as a program, not linked) |
| [LVGL](https://github.com/lvgl/lvgl) 9.2.2 | panel simulator (`hat-panel-v1/sim/`), cloned by `sim/build.sh`, not stored here | MIT |
| [SDL2](https://www.libsdl.org) | panel simulator window (system library) | Zlib |
| [Pillow](https://python-pillow.org) | `hat-panel-v1/tools/gen_font.py` | MIT-CMU |
