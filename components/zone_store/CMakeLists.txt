# SPDX-License-Identifier: Apache-2.0
idf_component_register(SRCS "zone_view.c" "zone_store.c" "zone_hist.c" "zone_hist_store.c"
                       INCLUDE_DIRS "include"
                       REQUIRES hm_proto hm_sched hm_poller hm_bus nvs_flash esp_timer)
