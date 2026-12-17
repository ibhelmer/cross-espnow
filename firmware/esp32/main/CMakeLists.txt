# Copyright 2026 Ib Helmer Nielsen
# SPDX-License-Identifier: Apache-2.0
idf_component_register(SRCS "bridge.c" INCLUDE_DIRS "../../../include"
                       PRIV_REQUIRES esp_wifi esp_event esp_netif nvs_flash esp_driver_uart)
