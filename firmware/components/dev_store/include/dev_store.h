
#pragma once

#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

#include <stddef.h>

#include "esp_err.h"


#define SECRET_SIZE 65
#define PASSWORD_SIZE 65
#define USERNAME_SIZE 13

typedef struct {
    char secret[SECRET_SIZE];
    char password[PASSWORD_SIZE];
    char username[USERNAME_SIZE];
} Identity;

void test_dev_store(void);

esp_err_t dev_store_save_identity(const Identity*);
esp_err_t  dev_store_load_identity(Identity*);
esp_err_t  dev_store_delete_identity(void);
esp_err_t dev_store_get_secret(char*, size_t);
esp_err_t dev_store_get_hardware_id(char mac_out[static USERNAME_SIZE]);
#ifdef __cplusplus
}
#endif
