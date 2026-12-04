idf_component_register(SRCS "firmware.c"
                    INCLUDE_DIRS "." PRIV_REQUIRES net_wifi net_mqtt nvs_flash dev_store esp_timer)
