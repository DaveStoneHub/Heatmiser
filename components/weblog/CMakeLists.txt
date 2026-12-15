# SPDX-License-Identifier: Apache-2.0
idf_component_register(SRCS "weblog.c" "weblog_ring.c"
                       INCLUDE_DIRS "include"
                       REQUIRES esp_common log
                       PRIV_REQUIRES freertos esp_hw_support heap)
