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

#include "mqtt_client.h"
#include <stdbool.h>

static const char *TAG = "net_mqtt";
static char s_secret[SECRET_SIZE];
static char* s_claim_json = NULL;
static char s_claim_topic[96];
static Identity s_identity = {0};
static char s_status_topic[96];
static bool s_has_identity;
static esp_mqtt_client_handle_t s_client;
static esp_timer_handle_t s_retry_timer;

/* CA certificate of the local Mosquitto broker (ca.crt) */
extern const uint8_t ca_crt_start[] asm("_binary_ca_crt_start");
extern const uint8_t ca_crt_end[] asm("_binary_ca_crt_end");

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
static void retry_claim(void *arg){
    ESP_LOGI(TAG,"Retrying claim.");
    int msg_id = esp_mqtt_client_enqueue(s_client, "iot/v1/claim/request", s_claim_json, 0, 1, 0, true);
            ESP_LOGI(TAG, "sent publish successful, msg_id=%d", msg_id);
}


static void mqtt_event_handler(void *handler_args, esp_event_base_t base, int32_t event_id, void *event_data)
{
    ESP_LOGD(TAG, "Event dispatched from event loop base=%s, event_id=%" PRIi32, base, event_id);
    esp_mqtt_event_handle_t event = event_data;
    esp_mqtt_client_handle_t client = event->client;
    int msg_id;
    switch ((esp_mqtt_event_id_t)event_id) {
    case MQTT_EVENT_CONNECTED:

        ESP_LOGI(TAG, "MQTT_EVENT_CONNECTED");
        if(s_has_identity == true){
            msg_id = esp_mqtt_client_publish(client, s_status_topic , "online", 0, 1, 1);
        }else{
        msg_id = esp_mqtt_client_subscribe(client, s_claim_topic,1 );
        ESP_LOGI(TAG, "sent subscribe successful, msg_id=%d", msg_id);
        }

        break;
    case MQTT_EVENT_DISCONNECTED:
        ESP_LOGI(TAG, "MQTT_EVENT_DISCONNECTED");
        break;

    case MQTT_EVENT_SUBSCRIBED:
        ESP_LOGI(TAG, "MQTT_EVENT_SUBSCRIBED, msg_id=%d, return code=0x%02x ", event->msg_id, (uint8_t)*event->data);
        if((uint8_t)*event->data == 0x80){
            ESP_LOGE(TAG,"broker refused connection");
            break;
        }
        msg_id = esp_mqtt_client_publish(client, "iot/v1/claim/request", s_claim_json, 0, 1, 0);
        ESP_LOGI(TAG, "sent publish successful, msg_id=%d", msg_id);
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
           cJSON* root = cJSON_ParseWithLength(event->data, event->data_len);
           if(root == NULL){
               ESP_LOGE(TAG, "ERROR in parsing response");
                  break;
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
        }else{
            ESP_LOGI(TAG,"wrong topic or message");
            break;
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

void mqtt_app_start(void)
{
    esp_err_t result = dev_store_load_identity(&s_identity);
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
       esp_mqtt_client_handle_t client = esp_mqtt_client_init(&mqtt_status);
               /* The last argument may be used to pass data to the event handler, in this example mqtt_event_handler */
               esp_mqtt_client_register_event(client, ESP_EVENT_ANY_ID, mqtt_event_handler, NULL);
               esp_mqtt_client_start(client);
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
