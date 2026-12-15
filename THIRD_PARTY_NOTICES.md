# Third-party notices

This project's own code is licensed under the Apache License 2.0 (see
[LICENSE](LICENSE) and [NOTICE](NOTICE)). The firmware is built with the
third-party software below, and the release binaries contain it. Each part
stays under its own licence.

| Component | Where it's used | Licence | Licence text |
| --- | --- | --- | --- |
| [ESP-IDF](https://github.com/espressif/esp-idf) (≥ 6.1) | whole firmware | Apache-2.0 | [LICENSE](LICENSE) |
| [esp-matter](https://github.com/espressif/esp-matter) | `components/matter_bridge` | Apache-2.0 | [LICENSE](LICENSE) |
| [connectedhomeip](https://github.com/project-chip/connectedhomeip) (Matter SDK, via esp-matter) | `components/matter_bridge` | Apache-2.0 | [LICENSE](LICENSE) |
| [esp_lvgl_port, esp_lcd_touch, esp_lcd_touch_gt911](https://github.com/espressif/esp-bsp) | `components/board`, `components/ui` | Apache-2.0 | [LICENSE](LICENSE) |
| [LVGL](https://github.com/lvgl/lvgl) 9.4, Copyright (c) 2025 LVGL Kft | `components/ui`, `tools/ui_preview` | MIT | [LICENSES/MIT-LVGL.txt](LICENSES/MIT-LVGL.txt) |
| [esp_littlefs](https://github.com/joltwallet/esp_littlefs), Copyright 2020 Brian Pugh | `components/zone_store` | MIT | [LICENSES/MIT-esp_littlefs.txt](LICENSES/MIT-esp_littlefs.txt) |
| [littlefs](https://github.com/littlefs-project/littlefs) (via esp_littlefs), Copyright (c) 2022 The littlefs authors, Copyright (c) 2017 Arm Limited | `components/zone_store` | BSD-3-Clause | [LICENSES/BSD-3-Clause-littlefs.txt](LICENSES/BSD-3-Clause-littlefs.txt) |
| [Manrope](https://github.com/sharanda/manrope), Copyright 2019 The Manrope Project Authors | `components/ui/fonts/hm_mr*.c` | OFL-1.1 | [components/ui/fonts/OFL.txt](components/ui/fonts/OFL.txt) |
| [Barlow Condensed](https://github.com/jpt/barlow), Copyright 2017 The Barlow Project Authors | `components/ui/fonts/hm_bc*.c` | OFL-1.1 | [components/ui/fonts/OFL.txt](components/ui/fonts/OFL.txt) |
| [Lucide](https://lucide.dev) icons 0.460.0, Copyright Lucide Contributors and Cole Bemis (Feather) | `components/ui/fonts/hm_icon_*.c` | ISC | [components/ui/fonts/LICENSE-Lucide.txt](components/ui/fonts/LICENSE-Lucide.txt) |

The fonts in `components/ui/fonts` are bitmap conversions of the fonts above,
made with [lv_font_conv](https://github.com/lvgl/lv_font_conv) (MIT, a build
tool only, not shipped). Converted fonts stay under the OFL, so they are
licensed OFL-1.1 (Manrope, Barlow Condensed) and ISC (Lucide), not Apache-2.0.

ESP-IDF and the Matter SDK in turn include third-party components of their
own (for example Mbed TLS, lwIP and FreeRTOS). Their notices are listed in
ESP-IDF's [Copyrights and Licenses](https://docs.espressif.com/projects/esp-idf/en/latest/esp32s3/COPYRIGHT.html)
page and in each component's source.

## In a release

Every release has a `heatmiser_bridge_licenses.zip` next to the firmware. It
holds this file, `LICENSE`, `NOTICE`, the licence texts above, and the
licence and NOTICE files collected from the exact ESP-IDF and managed
components that release was built with (`tools/collect_notices.sh`), and
`build/COMPONENTS.txt`, which lists every one of those components with its
version and licence. Some (the esp-bsp components, and the Matter SDK inside
esp-matter) ship no licence file of their own; they are Apache-2.0, the same
text as `LICENSE`.

## Not covered by this project's licence

- `test/host/appendix_a_crc.h` is the CRC routine from Appendix A of
  Heatmiser's V3 protocol document, which carries no licence terms. It is
  Heatmiser's reference code, used only by the host tests as the reference
  the firmware's CRC must match, and is never built into the firmware.
- "Heatmiser" and "Matter" are trademarks of their owners. No licence here
  grants any right to use them.
