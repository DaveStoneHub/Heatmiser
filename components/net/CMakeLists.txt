# SPDX-License-Identifier: Apache-2.0
idf_component_register(SRCS "net.c" "net_util.c"
                       INCLUDE_DIRS "include"
                       REQUIRES esp_wifi esp_netif esp_event nvs_flash esp_timer lwip)
