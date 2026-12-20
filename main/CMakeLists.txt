# SPDX-License-Identifier: Apache-2.0
idf_component_register(SRCS "main.c" "bench_cmds.c" "soak.c" "poll_cmds.c"
                            "ui_platform.c" "ui_cmds.c" "matter_cmds.c" "health.c" "hist_cmds.c"
                            "web_console.c"
                       INCLUDE_DIRS "."
                       LDFRAGMENTS "ext_bss.lf"
                       REQUIRES hm_proto hm_sched hm_bus hm_poller zone_store board ui net matter_bridge ota weblog
                                console esp_timer nvs_flash esp_app_format lwip esp_http_server)
