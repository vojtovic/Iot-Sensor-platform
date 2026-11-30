idf_component_register(SRCS "net-mqtt.c"
                    INCLUDE_DIRS "include"
                    PRIV_REQUIRES esp-tls esp_wifi esp_event esp_timer nvs_flash dev_store
                    EMBED_TXTFILES "ca.crt")
