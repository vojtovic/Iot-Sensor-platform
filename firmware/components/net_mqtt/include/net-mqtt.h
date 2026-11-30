#pragma once

#include <stdbool.h>
#include "esp_err.h"
#ifdef __cplusplus
extern "C" {
#endif

void mqtt_app_start(void);
esp_err_t net_mqtt_publish_telemetry(float temp, float hum, bool ok);
uint32_t net_mqtt_get_interval_ms(void);

#ifdef __cplusplus
}
#endif
