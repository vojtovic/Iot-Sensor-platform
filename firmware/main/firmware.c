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
#include <stdint.h>
#include <stdio.h>
#include <math.h>
#include "dht.h"
#include "esp_timer.h"


static const char *TAG = "example";

/* Use project configuration menu (idf.py menuconfig) to choose the GPIO to
   blink, or you can edit the following line and set a number here.
*/
#define BLINK_GPIO CONFIG_BLINK_GPIO

#define SENSOR_TYPE DHT_TYPE_DHT11


typedef struct {
   int64_t next_due_us;
   int64_t last_sent_us;
   float last_sent;
   bool sent_once;
} ChannelState;

void dht_test(void *pvParameters)
{
    float temperature = 0, humidity = 0;
    ChannelState temp = {0};
        ChannelState hum = {0};
        int last_version = -1;
    while (1)
{

        Config cfg;
        net_mqtt_get_config(&cfg);
        int64_t now = esp_timer_get_time();
        if(cfg.version != last_version){
            temp.next_due_us = now;
           hum.next_due_us = now;
           last_version = cfg.version;
        }

       bool due_t = cfg.temp_enable && now >= temp.next_due_us;
       bool due_h = cfg.hum_enable && now >= hum.next_due_us;
       if(due_t || due_h){
           // one read for both channels
           // If you read the sensor data too often, it will heat up
           // http://www.kandrsmith.org/RJS/Misc/Hygrometers/dht_sht_how_fast.html
           bool ok = dht_read_float_data(SENSOR_TYPE, CONFIG_EXAMPLE_DATA_GPIO, &humidity, &temperature) == ESP_OK;
           if(ok){
               printf("Humidity: %.1f%% Temp: %.1fC\n", humidity, temperature);
           }else{
               printf("Could not read data from sensor\n");
           }

           if(due_t){
               temp.next_due_us = now + (int64_t)cfg.temp_interval * 1000000;
           }
           if(due_h){
               hum.next_due_us = now + (int64_t)cfg.hum_interval * 1000000;
           }

           int64_t max_silence_us = (int64_t)cfg.max_silence * 1000000;

           bool send_t = false;
           if(due_t){
               if(!ok){
                   send_t = true; // error is always sent
               }else if(!temp.sent_once){
                   send_t = true;
               }else if(fabsf(temperature - temp.last_sent) >= cfg.temp_deadband){
                   send_t = true;
               }else if(now - temp.last_sent_us >= max_silence_us){
                   send_t = true;
               }
           }

           bool send_h = false;
           if(due_h){
               if(!ok){
                   send_h = true;
               }else if(!hum.sent_once){
                   send_h = true;
               }else if(fabsf(humidity - hum.last_sent) >= cfg.hum_deadband){
                   send_h = true;
               }else if(now - hum.last_sent_us >= max_silence_us){
                   send_h = true;
               }
           }

           esp_err_t err = net_mqtt_publish_telemetry(temperature, send_t, humidity, send_h, ok);
           if(err != ESP_OK){
               ESP_LOGW(TAG, "Telemetry not sent: %s", esp_err_to_name(err));
           }else if(ok){
               // only after a successful publish, so a value lost while offline is sent next time
               if(send_t){
                   temp.last_sent = temperature;
                   temp.last_sent_us = now;
                   temp.sent_once = true;
               }
               if(send_h){
                   hum.last_sent = humidity;
                   hum.last_sent_us = now;
                   hum.sent_once = true;
               }
           }
       }

        // check every second which channel is due
        vTaskDelay(pdMS_TO_TICKS(1000));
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
