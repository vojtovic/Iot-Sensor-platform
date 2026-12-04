#pragma once

#include <stdbool.h>
#include "esp_err.h"
#include "dev_store.h"
#ifdef __cplusplus
extern "C" {
#endif

void mqtt_app_start(void);
esp_err_t net_mqtt_publish_telemetry(float temp, bool send_temp, float hum, bool send_hum, bool ok);
void net_mqtt_get_config(Config *out);


#ifdef __cplusplus
}
#endif
