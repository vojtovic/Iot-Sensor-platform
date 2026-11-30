#include "dev_store.h"
#include <stddef.h>
#include <stdio.h>
#include "esp_err.h"
#include "esp_log.h"
#include "esp_random.h"
#include "nvs.h"
#include <stdint.h>
#include "esp_mac.h"


static const char *TAG = "dev_store";
static const char *NAMESPACE = "Identity";
static const char *KEY_USER = "user";
static const char *KEY_PASS = "password";
static const char *KEY_SECRET = "secret";
static const char *CONFIG_NAMESPACE = "config";
static const char *KEY_CONFIG = "cfg";
void test_dev_store(void)
{
    ESP_LOGI(TAG, "dev_store ok");
}
char mac_out[13];

esp_err_t  dev_store_load_identity(Identity* identity){
    esp_err_t err;
    nvs_handle_t handle;
    size_t required_size = USERNAME_SIZE;
    size_t req_pass_size = PASSWORD_SIZE;
       err = nvs_open(NAMESPACE, NVS_READONLY, &handle);
       if (err != ESP_OK) {
               ESP_LOGE(TAG, "Error (%s) opening NVS handle!", esp_err_to_name(err));
               return err;
           }
      err = nvs_get_str(handle,KEY_USER ,identity->username, &required_size);
      if (err != ESP_OK) {
                 ESP_LOGI(TAG, "ERROR Read string: %s", identity->username);
                 nvs_close(handle);
                 return err;
             }
      err = nvs_get_str(handle,KEY_PASS ,identity->password, &req_pass_size);
           if (err != ESP_OK) {
                      ESP_LOGI(TAG, "ERROR Read string password");
                      nvs_close(handle);
                      return err;
                  }
      ESP_LOGI(TAG, "Read string: %s", identity->username);
nvs_close(handle);
return ESP_OK;

}
esp_err_t  dev_store_save_identity(const Identity* identity){
    esp_err_t err ;
    nvs_handle_t handle;
    err = nvs_open(NAMESPACE, NVS_READWRITE, &handle);
    if (err != ESP_OK) {
            ESP_LOGE(TAG, "Error (%s) opening NVS handle!", esp_err_to_name(err));
            return err;
        }
    err = nvs_set_str(handle,KEY_USER, identity->username);
    if (err != ESP_OK) {
            ESP_LOGE(TAG, "Failed to write string user!");
            nvs_close(handle);
            return err;
        }
    err = nvs_set_str(handle,KEY_PASS, identity->password);
       if (err != ESP_OK) {
               ESP_LOGE(TAG, "Failed to write string password!");
               nvs_close(handle);
               return err;
           }
    err = nvs_commit(handle);
    if (err != ESP_OK) {
          ESP_LOGE(TAG, "Failed to commit NVS changes!");
          nvs_close(handle);
          return err;
      }
    nvs_close(handle);
    return ESP_OK;
}
esp_err_t  dev_store_delete_identity(void){
    esp_err_t err ;
    nvs_handle_t handle;

       err = nvs_open(NAMESPACE, NVS_READWRITE_PURGE, &handle);
            if (err != ESP_OK) {
                    ESP_LOGE(TAG, "Error (%s) opening NVS handle!", esp_err_to_name(err));
                    return err;
                }
        err = nvs_erase_key(handle, KEY_USER);
            if (err != ESP_OK) {
                    ESP_LOGE(TAG, "Failed to erase key!");
                }
            err = nvs_erase_key(handle, KEY_PASS);
                            if (err != ESP_OK) {
                                    ESP_LOGE(TAG, "Failed to erase key!");
                                }

        err = nvs_commit(handle);
            if (err != ESP_OK) {
                    ESP_LOGE(TAG, "Failed to commit NVS changes!");
                    nvs_close(handle);
                    return err;
                }
        nvs_close(handle);
    return  ESP_OK;
}

esp_err_t dev_store_save_config(const Config* cfg){
    nvs_handle_t handle;
    esp_err_t err = nvs_open(CONFIG_NAMESPACE, NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Error (%s) opening NVS handle!", esp_err_to_name(err));
        return err;
    }
    err = nvs_set_blob(handle, KEY_CONFIG, cfg, sizeof(Config));
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to write config!");
        nvs_close(handle);
        return err;
    }
    err = nvs_commit(handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to commit NVS changes!");
    }
    nvs_close(handle);
    return err;
}

esp_err_t dev_store_load_config(Config* cfg){
    nvs_handle_t handle;
    // a namespace that was never written returns ESP_ERR_NVS_NOT_FOUND here
    esp_err_t err = nvs_open(CONFIG_NAMESPACE, NVS_READONLY, &handle);
    if (err != ESP_OK) {
        return err;
    }
    Config stored;
    size_t len = sizeof(Config);
    err = nvs_get_blob(handle, KEY_CONFIG, &stored, &len);
    nvs_close(handle);
    if (err != ESP_OK) {
        return err;
    }
    // blob written by firmware with a different Config layout
    if (len != sizeof(Config)) {
        return ESP_ERR_NVS_INVALID_LENGTH;
    }
    *cfg = stored;
    return ESP_OK;
}

esp_err_t dev_store_delete_config(void){
    nvs_handle_t handle;
    esp_err_t err = nvs_open(CONFIG_NAMESPACE, NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Error (%s) opening NVS handle!", esp_err_to_name(err));
        return err;
    }
    err = nvs_erase_key(handle, KEY_CONFIG);
    if (err != ESP_OK && err != ESP_ERR_NVS_NOT_FOUND) {
        ESP_LOGE(TAG, "Failed to erase config!");
        nvs_close(handle);
        return err;
    }
    err = nvs_commit(handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to commit NVS changes!");
    }
    nvs_close(handle);
    return err;
}

esp_err_t dev_store_get_secret(char *out, size_t size){
    esp_err_t err ;
    nvs_handle_t handle;
    uint8_t out_random[32];
    size_t len = size;
    if(size < SECRET_SIZE){
        return ESP_ERR_INVALID_SIZE;
    }
    err = nvs_open(NAMESPACE, NVS_READWRITE, &handle);
            if (err != ESP_OK) {
                ESP_LOGE(TAG, "Could not open NVS handle");
                return err;
            }

    err = nvs_get_str(handle,KEY_SECRET , out, &len);
    if(err == ESP_ERR_NVS_NOT_FOUND){
        esp_fill_random( out_random, 32);
        for(int i = 0; i <= 31;i++){
            snprintf(out + i * 2, size - i * 2, "%02x", out_random[i]);
        }

        ESP_LOGI(TAG,"secret generated: %.8s",out);
        err = nvs_set_str(handle, KEY_SECRET, out);
        if (err != ESP_OK) {
                  ESP_LOGE(TAG, "Failed to write string!");
                  nvs_close(handle);
                  return err;
              }
        err =nvs_commit(handle);
        if (err != ESP_OK) {
                ESP_LOGE(TAG, "Failed to commit NVS changes!");
                nvs_close(handle);
                return err;
            }

       }else if(err == ESP_OK){


    ESP_LOGI(TAG,"secret loaded: %.8s",out);
       }
    nvs_close(handle);
               return  err;

}


 esp_err_t dev_store_get_hardware_id(char mac_out[static USERNAME_SIZE]){

    uint8_t mac[6];
   esp_err_t err = esp_read_mac(mac, ESP_MAC_WIFI_STA);
   if (err != ESP_OK) {
           return err;
       }
    for (int i = 0; i < 6; i++) {
            snprintf(mac_out + i * 2, USERNAME_SIZE - i * 2, "%02x", mac[i]);
        }
    ESP_LOGI(TAG, "MAC ADDRESS: %s",mac_out);
        return ESP_OK;
}
