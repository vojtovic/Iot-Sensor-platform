/* Blink Example

   This example code is in the Public Domain (or CC0 licensed, at your option.)

   Unless required by applicable law or agreed to in writing, this
   software is distributed on an "AS IS" BASIS, WITHOUT WARRANTIES OR
   CONDITIONS OF ANY KIND, either express or implied.
*/
#include "driver/gpio.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "wifi.h"
#include "net-mqtt.h"
#include "nvs_flash.h"
#include "dev_store.h"
#include "sdkconfig.h"
#include <stdio.h>
#include "dht.h"


static const char *TAG = "example";

/* Use project configuration menu (idf.py menuconfig) to choose the GPIO to
   blink, or you can edit the following line and set a number here.
*/
#define BLINK_GPIO CONFIG_BLINK_GPIO

#define SENSOR_TYPE DHT_TYPE_DHT11


void dht_test(void *pvParameters)
{
    float temperature = 0, humidity = 0;

    while (1)
    {
        bool ok = dht_read_float_data(SENSOR_TYPE, CONFIG_EXAMPLE_DATA_GPIO, &humidity, &temperature) == ESP_OK;
        if (ok)
            printf("Humidity: %.1f%% Temp: %.1fC\n", humidity, temperature);
        else
            printf("Could not read data from sensor\n");

        esp_err_t err = net_mqtt_publish_telemetry(temperature, humidity, ok);
        if (err != ESP_OK)
            ESP_LOGW(TAG, "Telemetry not sent: %s", esp_err_to_name(err));

        // If you read the sensor data too often, it will heat up
        // http://www.kandrsmith.org/RJS/Misc/Hygrometers/dht_sht_how_fast.html
        vTaskDelay(pdMS_TO_TICKS(net_mqtt_get_interval_ms()));
    }
}


void app_main(void) {
    test_dev_store();
    esp_err_t ret = nvs_flash_init();
     if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
       ESP_ERROR_CHECK(nvs_flash_erase());
       ret = nvs_flash_init();
     }
     ESP_ERROR_CHECK(ret);

     if (CONFIG_LOG_MAXIMUM_LEVEL > CONFIG_LOG_DEFAULT_LEVEL) {
         /* If you only want to open more logs in the wifi module, you need to make the max level greater than the default level,
          * and call esp_log_level_set() before esp_wifi_init() to improve the log level of the wifi module. */
         esp_log_level_set("wifi", CONFIG_LOG_MAXIMUM_LEVEL);
     }

     ESP_LOGI(TAG, "ESP_WIFI_MODE_STA");
     wifi_init_sta();
     ESP_LOGI(TAG, "[APP] Startup..");
         ESP_LOGI(TAG, "[APP] Free memory: %" PRIu32 " bytes", esp_get_free_heap_size());
         ESP_LOGI(TAG, "[APP] IDF version: %s", esp_get_idf_version());

         esp_log_level_set("*", ESP_LOG_INFO);
         esp_log_level_set("esp-tls", ESP_LOG_VERBOSE);
         esp_log_level_set("mqtt_client", ESP_LOG_VERBOSE);
         esp_log_level_set("mqtt_example", ESP_LOG_VERBOSE);
         esp_log_level_set("transport_base", ESP_LOG_VERBOSE);
         esp_log_level_set("transport", ESP_LOG_VERBOSE);
         esp_log_level_set("outbox", ESP_LOG_VERBOSE);



         mqtt_app_start();

     xTaskCreate(dht_test, "dht_test", configMINIMAL_STACK_SIZE * 3, NULL, 5, NULL);
}
