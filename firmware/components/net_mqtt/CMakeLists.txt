idf_component_register(SRCS "net-mqtt.c"
                    INCLUDE_DIRS "include"
                    REQUIRES dev_store
                    PRIV_REQUIRES esp-tls esp_wifi esp_event esp_timer nvs_flash
                    EMBED_TXTFILES "ca.crt")
