#include <inttypes.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "cJSON.h"
#include "esp_err.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "sdkconfig.h"
#include "dev_store.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "mqtt_client.h"
#include <stdbool.h>

static const char *TAG = "net_mqtt";
static char s_secret[SECRET_SIZE];
static char* s_claim_json = NULL;
static char s_claim_topic[96];
static Identity s_identity = {0};
static char s_status_topic[96];
static char s_telemetry_topic[96];
static char s_config_ack_topic[96];
static char s_config_topic[96];
static bool s_has_identity;
static esp_mqtt_client_handle_t s_client;
static esp_timer_handle_t s_retry_timer;
static bool s_connected;
static uint32_t s_seq;
static Config s_config = {
    .hum_deadband = 0,
    .temp_deadband = 0,
    .temp_enable = true,
    .hum_enable = true,
    .hum_interval = 10,
    .temp_interval = 10,
    .max_silence = 900,
    .version = 0
};
/* CA certificate of the local Mosquitto broker (ca.crt) */
extern const uint8_t ca_crt_start[] asm("_binary_ca_crt_start");
extern const uint8_t ca_crt_end[] asm("_binary_ca_crt_end");
static SemaphoreHandle_t semaphore;



// shortcut: both channels go out at the shorter interval, until per-channel scheduling replaces this


esp_err_t net_mqtt_publish_telemetry(float temp, bool send_temp, float hum, bool send_hum, bool ok){
    if(!s_connected || !s_has_identity){
        return ESP_ERR_INVALID_STATE;
    }
    if(!send_temp && !send_hum){
        ESP_LOGI(TAG,"no channel to send");
        return ESP_OK;
    }
    cJSON* root = cJSON_CreateObject();
      if(root == NULL){
          ESP_LOGE(TAG, "ERROR in makeing new json object");
          return ESP_ERR_NO_MEM;
      }
      cJSON_AddNumberToObject(root, "seq", s_seq);
      cJSON* readings =cJSON_AddArrayToObject(root, "readings");
      if(send_temp){
      cJSON *temp_obj = cJSON_CreateObject();


      cJSON_AddStringToObject(temp_obj, "channel", "temp1");
          cJSON_AddNumberToObject(temp_obj, "value", temp);
          if(ok){
              cJSON_AddNullToObject(temp_obj, "status");
          }else{
              cJSON_AddStringToObject(temp_obj, "status", "error");
          }
      cJSON_AddItemToArray(readings, temp_obj);
      }
      if(send_hum){

      cJSON *hum_obj = cJSON_CreateObject();
      cJSON_AddStringToObject(hum_obj, "channel", "hum1");
          cJSON_AddNumberToObject(hum_obj, "value", hum);
          if(ok){
              cJSON_AddNullToObject(hum_obj, "status");
          }else{
              cJSON_AddStringToObject(hum_obj, "status", "error");
          }
      cJSON_AddItemToArray(readings, hum_obj);
      }
      char *json = cJSON_PrintUnformatted(root);
      cJSON_Delete(root);
      if(json == NULL){
          return ESP_ERR_NO_MEM;
      }
      int msg_id = esp_mqtt_client_publish(s_client, s_telemetry_topic, json, 0, 1, 0);
       cJSON_free(json);
       if(msg_id == -1){
           return ESP_FAIL;
       }
       s_seq++;
       return ESP_OK;
}
static void retry_claim(void *arg){
    ESP_LOGI(TAG,"Retrying claim.");
    int msg_id = esp_mqtt_client_enqueue(s_client, "iot/v1/claim/request", s_claim_json, 0, 1, 0, true);
            ESP_LOGI(TAG, "sent publish successful, msg_id=%d", msg_id);
}

/*
 * @brief Event handler registered to receive MQTT events
 *
 *  This function is called by the MQTT client event loop.
 *
 * @param handler_args user data registered to the event.
 * @param base Event base for the handler(always MQTT Base in this example).
 * @param event_id The id for the received event.
 * @param event_data The data for the event, esp_mqtt_event_handle_t.
 */
static void handle_claim_response(esp_mqtt_event_handle_t event){
    cJSON* root = cJSON_ParseWithLength(event->data, event->data_len);
               if(root == NULL){
                   ESP_LOGE(TAG, "ERROR in parsing response");
                      return;
               }
               cJSON* statusItem = cJSON_GetObjectItem(root, "status");
             if(cJSON_IsString(statusItem)){
               if(strcmp("credentials", statusItem->valuestring) == 0){
                   cJSON* username = cJSON_GetObjectItem(root, "username");
                  cJSON *password = cJSON_GetObjectItem(root, "password");
                  if(cJSON_IsString(username) && cJSON_IsString(password)){
                      Identity identity = {0};
                      snprintf(identity.password, sizeof(identity.password),"%s", password->valuestring);
                      snprintf(identity.username, sizeof(identity.username),"%s", username->valuestring);
                      if(dev_store_save_identity(&identity)== ESP_OK){
                          ESP_LOGI(TAG,"%s and password saved",username->valuestring);
                          esp_restart();
                      }else{

                          ESP_LOGE(TAG,"%s and password were not saved",username->valuestring);
                      }


                  }
               }else if(strcmp("pending", statusItem->valuestring) == 0){

                   cJSON* retryAfter = cJSON_GetObjectItem(root, "retryAfter");
                   if(cJSON_IsNumber(retryAfter)){
                       ESP_LOGI(TAG, "Status still pending waiting %d", retryAfter->valueint);
                       esp_err_t result = esp_timer_start_once(s_retry_timer, retryAfter->valueint * 1000000ULL);
                      if(result == ESP_ERR_INVALID_STATE){
                          ESP_LOGW(TAG,"Timer was already set.");
                      }
                   }
               }else{
                   cJSON* message = cJSON_GetObjectItem(root, "message");
                   if(cJSON_IsString(message)){
                       ESP_LOGW(TAG,"Error status: %s",message->valuestring);
                   }
               }
             }

               cJSON_Delete(root);
}

static void send_config_ack(int version, const char *error){
    cJSON* ack = cJSON_CreateObject();
    if(ack == NULL){
        ESP_LOGE(TAG, "ERROR in makeing new json object");
        return;
    }
    cJSON_AddNumberToObject(ack, "version", version);
    cJSON_AddBoolToObject(ack, "accepted", error == NULL);
    if(error == NULL){
        cJSON_AddNullToObject(ack, "error");
    }else{
        cJSON_AddStringToObject(ack, "error", error);
    }
    char *json = cJSON_PrintUnformatted(ack);
    cJSON_Delete(ack);
    if(json == NULL){
        return;
    }
    int msg_id = esp_mqtt_client_publish(s_client, s_config_ack_topic, json, 0, 1, 0);
    cJSON_free(json);
    ESP_LOGI(TAG, "Config ack sent, msg_id=%d", msg_id);
}

static void handle_config(esp_mqtt_event_handle_t event){
    // empty retained message = device was disabled, rule 5 in docs/konfigurace.md
    if(event->data_len == 0){
        ESP_LOGI(TAG, "Empty config ignored");
        return;
    }
    cJSON* root = cJSON_ParseWithLength(event->data, event->data_len);
    if(root == NULL){
        ESP_LOGE(TAG, "ERROR in parsing config");
        return;
    }
    cJSON* version = cJSON_GetObjectItem(root, "version");
    if(!cJSON_IsNumber(version)){
        ESP_LOGE(TAG, "Config without version");
        cJSON_Delete(root);
        return;
    }
    // same version arrives as retained on every connect: nothing to do, no ack
    if(version->valueint == s_config.version){
        cJSON_Delete(root);
        return;
    }

    // validate into a copy so a bad config keeps the old one
    Config cfg = s_config;
    cfg.version = version->valueint;
    // channels missing from the message fall back to firmware defaults
    cfg.temp_enable = true;
    cfg.temp_deadband = 0;
    cfg.temp_interval = 10;
    cfg.hum_enable = true;
    cfg.hum_deadband = 0;
    cfg.hum_interval = 10;
    const char *error = NULL;

    cJSON* channels = cJSON_GetObjectItem(root, "channels");
    cJSON* sensors = cJSON_GetObjectItem(channels, "sensors");
    cJSON* sensor;
    cJSON_ArrayForEach(sensor, sensors){
        if(error != NULL){
            break;
        }
        cJSON* channel = cJSON_GetObjectItem(sensor, "channel");
        cJSON* enabled = cJSON_GetObjectItem(sensor, "enabled");
        cJSON* deadband = cJSON_GetObjectItem(sensor, "deadband");
        cJSON* interval = cJSON_GetObjectItem(sensor, "interval");
        if(!cJSON_IsString(channel)){
            error = "channel without name";
        }else if(!cJSON_IsNumber(interval) || interval->valueint <2){
            error = "interval out of range";
        }else if(strcmp(channel->valuestring, "temp1") != 0 && strcmp(channel->valuestring, "hum1") != 0){
            continue; // channel this device does not have, rule 7
        }else if(!cJSON_IsBool(enabled) || !cJSON_IsNumber(deadband) || deadband->valuedouble < 0){
            error = "invalid channel settings";
        }else if(strcmp(channel->valuestring, "temp1") == 0){
            cfg.temp_enable = cJSON_IsTrue(enabled);
            cfg.temp_deadband = deadband->valuedouble;
            cfg.temp_interval = interval->valueint;
        }else{
            cfg.hum_enable = cJSON_IsTrue(enabled);
            cfg.hum_deadband = deadband->valuedouble;
            cfg.hum_interval = interval->valueint;
        }
    }

    // only a sanity check; the relation to the intervals is a backend rule
    cJSON* max_silence = cJSON_GetObjectItem(root, "maxSilence");
    if(error == NULL){
        if(!cJSON_IsNumber(max_silence) || max_silence->valueint < 1){
            error = "maxSilence out of range";
        }else{
            cfg.max_silence = max_silence->valueint;
        }
    }

    if(error == NULL){
        xSemaphoreTake(semaphore, portMAX_DELAY);
        s_config = cfg;
        xSemaphoreGive(semaphore);
        ESP_LOGI(TAG, "Config version %d applied, temp %d s, hum %d s", s_config.version, s_config.temp_interval, s_config.hum_interval);
        // config is in use even if saving fails; after a restart it simply arrives again as retained
        if(dev_store_save_config(&s_config) != ESP_OK){
            ESP_LOGE(TAG, "Config version %d not saved", s_config.version);
        }
    }else{
        ESP_LOGW(TAG, "Config version %d rejected: %s", cfg.version, error);
    }
    send_config_ack(cfg.version, error);
    cJSON_Delete(root);
}
static void mqtt_event_handler(void *handler_args, esp_event_base_t base, int32_t event_id, void *event_data)
{
    ESP_LOGD(TAG, "Event dispatched from event loop base=%s, event_id=%" PRIi32, base, event_id);
    esp_mqtt_event_handle_t event = event_data;
    esp_mqtt_client_handle_t client = event->client;
    int msg_id;
    int msg_id2;
    switch ((esp_mqtt_event_id_t)event_id) {
    case MQTT_EVENT_CONNECTED:

        ESP_LOGI(TAG, "MQTT_EVENT_CONNECTED");
        if(s_has_identity == true){
            msg_id = esp_mqtt_client_publish(s_client, s_status_topic , "online", 0, 1, 1);
            msg_id2 = esp_mqtt_client_subscribe(s_client, s_config_topic,1 );

            ESP_LOGI(TAG, "Subsribe to config, msg_id=%d", msg_id2);
        }else{
        msg_id = esp_mqtt_client_subscribe(s_client, s_claim_topic,1 );
        ESP_LOGI(TAG, "sent subscribe successful, msg_id=%d", msg_id);
        }
        s_connected = true;
        break;

    case MQTT_EVENT_DISCONNECTED:
        ESP_LOGI(TAG, "MQTT_EVENT_DISCONNECTED");
        s_connected = false;
        break;

    case MQTT_EVENT_SUBSCRIBED:
        ESP_LOGI(TAG, "MQTT_EVENT_SUBSCRIBED, msg_id=%d, return code=0x%02x ", event->msg_id, (uint8_t)*event->data);
        if((uint8_t)*event->data == 0x80){
            ESP_LOGE(TAG,"broker refused connection");
            break;
        }
        if(!s_has_identity){
            msg_id = esp_mqtt_client_publish(client, "iot/v1/claim/request", s_claim_json, 0, 1, 0);
                    ESP_LOGI(TAG, "sent publish successful, msg_id=%d", msg_id);
        }
                break;
    case MQTT_EVENT_UNSUBSCRIBED:
        ESP_LOGI(TAG, "MQTT_EVENT_UNSUBSCRIBED, msg_id=%d", event->msg_id);
        break;
    case MQTT_EVENT_PUBLISHED:
        ESP_LOGI(TAG, "MQTT_EVENT_PUBLISHED, msg_id=%d", event->msg_id);
        break;
    case MQTT_EVENT_DATA:
        ESP_LOGI(TAG, "MQTT_EVENT_DATA");


        printf("TOPIC=%.*s\r\n", event->topic_len, event->topic);

        if(event->topic_len == strlen(s_claim_topic) && strncmp(event->topic, s_claim_topic, event->topic_len) == 0){
            handle_claim_response(event);
        }else if(event->topic_len == strlen(s_config_topic) && strncmp(event->topic, s_config_topic, event->topic_len) == 0){
            handle_config(event);
        }else{
            ESP_LOGI(TAG,"wrong topic or message");
        }

        break;
    case MQTT_EVENT_ERROR:
        ESP_LOGI(TAG, "MQTT_EVENT_ERROR");
        if (event->error_handle->error_type == MQTT_ERROR_TYPE_TCP_TRANSPORT) {
            ESP_LOGI(TAG, "Last error code reported from esp-tls: 0x%x", event->error_handle->esp_tls_last_esp_err);
            ESP_LOGI(TAG, "Last tls stack error number: 0x%x", event->error_handle->esp_tls_stack_err);
            ESP_LOGI(TAG, "Last captured errno : %d (%s)", event->error_handle->esp_transport_sock_errno,
                     strerror(event->error_handle->esp_transport_sock_errno));
        } else if (event->error_handle->error_type == MQTT_ERROR_TYPE_CONNECTION_REFUSED) {
            ESP_LOGI(TAG, "Connection refused error: 0x%x", event->error_handle->connect_return_code);
            if(s_has_identity && (event->error_handle->connect_return_code == MQTT_CONNECTION_REFUSE_BAD_USERNAME || event->error_handle->connect_return_code == MQTT_CONNECTION_REFUSE_NOT_AUTHORIZED)){
                ESP_LOGW(TAG,"Broker refused log-in going back into claim status.");
                // backend numbers config versions from 1 again after a new claim
                if(dev_store_delete_config() != ESP_OK){
                    ESP_LOGE(TAG, "failed to delete config");
                }
                if(dev_store_delete_identity()==ESP_OK){
                    esp_restart();
                }else{
                    ESP_LOGE(TAG, "failed to delete identity");
                }

            }
        } else {
            ESP_LOGW(TAG, "Unknown error type: 0x%x", event->error_handle->error_type);
        }
        break;
    default:
        ESP_LOGI(TAG, "Other event id:%d", event->event_id);
        break;
    }
}


static char *build_claim_request(const char *hw_id, const char *secret){
   cJSON* root = cJSON_CreateObject();
   if(root == NULL){
       ESP_LOGE(TAG, "ERROR in makeing new json object");
       return NULL;
   }
   cJSON_AddStringToObject(root, "hardwareId", hw_id);
   cJSON_AddStringToObject(root, "claimToken", secret);
   cJSON_AddStringToObject(root, "firmwareVersion", "v0.1");
   cJSON* sensors =cJSON_AddArrayToObject(root, "sensors");
   cJSON *temp_obj = cJSON_CreateObject();
   cJSON_AddStringToObject(temp_obj, "channel", "temp1");
       cJSON_AddStringToObject(temp_obj, "type", "temperature");
   cJSON_AddItemToArray(sensors, temp_obj);
   cJSON *hum_obj = cJSON_CreateObject();
   cJSON_AddStringToObject(hum_obj, "channel", "hum1");
       cJSON_AddStringToObject(hum_obj, "type", "humidity");
   cJSON_AddItemToArray(sensors, hum_obj);
   cJSON_AddArrayToObject(root,"actuators");
   char *json = cJSON_PrintUnformatted(root);
   cJSON_Delete(root);
  return json;
}
void net_mqtt_get_config(Config *out){
    xSemaphoreTake(semaphore, portMAX_DELAY);
    *out = s_config;
    xSemaphoreGive(semaphore);

}

void mqtt_app_start(void)
{
    esp_err_t result = dev_store_load_identity(&s_identity);
    semaphore = xSemaphoreCreateMutex();
                if( semaphore == NULL )
                   {
                       ESP_LOGE(TAG,"Error in creating semathore");
                       return;
                   }
    if(result== ESP_OK){
       s_has_identity = true;
       snprintf(s_status_topic, sizeof(s_status_topic), "iot/v1/%s/status", s_identity.username);
       const esp_mqtt_client_config_t mqtt_status = {
               .broker = {
                   .address.uri = CONFIG_EXAMPLE_MQTT_BROKER_URI,
                   .verification.certificate = (const char *)ca_crt_start,
               .verification.common_name = "mosquitto"
               },
               .credentials= {
                   .client_id = s_identity.username,
                   .username = s_identity.username,
                   .authentication.password = s_identity.password,
               },
               .session.last_will={
                 .topic = s_status_topic,
                 .msg="offline",
                 .qos = 1,
                 .retain = 1,
               },
           };

       snprintf(s_config_topic, sizeof s_config_topic,"iot/v1/%s/config", s_identity.username);
       snprintf(s_config_ack_topic, sizeof s_config_ack_topic,"iot/v1/%s/config/ack", s_identity.username);
       snprintf(s_telemetry_topic, sizeof s_telemetry_topic,"iot/v1/%s/telemetry", s_identity.username);
       // load before the client starts, so the retained config is compared against the saved one
       esp_err_t cfg_err = dev_store_load_config(&s_config);
       if(cfg_err == ESP_OK){
           ESP_LOGI(TAG, "Loaded config version %d, temp %d s, hum %d s", s_config.version, s_config.temp_interval, s_config.hum_interval);
       }else if(cfg_err == ESP_ERR_NVS_NOT_FOUND){
           ESP_LOGI(TAG, "No saved config, using defaults");
       }else{
           ESP_LOGW(TAG, "Saved config not loaded (%s), using defaults", esp_err_to_name(cfg_err));
       }
       s_client = esp_mqtt_client_init(&mqtt_status);
               /* The last argument may be used to pass data to the event handler, in this example mqtt_event_handler */
               esp_mqtt_client_register_event(s_client, ESP_EVENT_ANY_ID, mqtt_event_handler, NULL);

               esp_mqtt_client_start(s_client);
    }else if(result == ESP_ERR_NVS_NOT_FOUND){
        const esp_timer_create_args_t args = {
           .callback = retry_claim,
           .name = "claim_retry",
        };
        if (esp_timer_create(&args, &s_retry_timer) != ESP_OK){
            ESP_LOGW(TAG,"Failed to create timer.");
            return;
        }
        char mac_out[USERNAME_SIZE];
            esp_err_t err = dev_store_get_secret(s_secret, sizeof s_secret);
            if(err != ESP_OK){
                ESP_LOGI(TAG, "Failed to get secret");
                return;
            }

            snprintf(s_claim_topic, sizeof s_claim_topic,"iot/v1/claim/response/%s", s_secret);
            err = dev_store_get_hardware_id(mac_out);
            if(err != ESP_OK){
                    ESP_LOGE(TAG, "Failed to get macaddress");
                    return;
                }

            s_claim_json =  build_claim_request(mac_out, s_secret);

            if(s_claim_json ==NULL){
                ESP_LOGE(TAG,"json is null");
                return;
            }
            const esp_mqtt_client_config_t mqtt_cfg = {
                .broker = {
                    .address.uri = CONFIG_EXAMPLE_MQTT_BROKER_URI,
                    .verification.certificate = (const char *)ca_crt_start,
                .verification.common_name = "mosquitto"
                },
                .credentials= {
                    .client_id = s_secret,
                },
            };

            ESP_LOGI(TAG, "[APP] Free memory: %" PRIu32 " bytes", esp_get_free_heap_size());
             s_client = esp_mqtt_client_init(&mqtt_cfg);
            /* The last argument may be used to pass data to the event handler, in this example mqtt_event_handler */
            esp_mqtt_client_register_event(s_client, ESP_EVENT_ANY_ID, mqtt_event_handler, NULL);
            esp_mqtt_client_start(s_client);

    }else{
        ESP_LOGE(TAG,"ERROR in loading identity");
    }

}
