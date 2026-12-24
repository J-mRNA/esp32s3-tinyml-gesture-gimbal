#ifndef STUB_NVS_H
#define STUB_NVS_H
#include <stddef.h>
#include "esp_err.h"
#define ESP_ERR_NVS_NO_FREE_PAGES 0x1105
#define ESP_ERR_NVS_NEW_VERSION_FOUND 0x110F
typedef int nvs_handle_t;
#define NVS_READONLY 0
#define NVS_READWRITE 1
esp_err_t nvs_open(const char *name, int mode, nvs_handle_t *out);
void nvs_close(nvs_handle_t h);
esp_err_t nvs_get_blob(nvs_handle_t h, const char *key, void *out, size_t *len);
esp_err_t nvs_set_blob(nvs_handle_t h, const char *key, const void *value, size_t len);
esp_err_t nvs_commit(nvs_handle_t h);
#endif
