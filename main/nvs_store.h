#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Initialize the NVS flash partition. The Wi-Fi driver also needs this, so call it
 * before esp_wifi_init(). Safe to call more than once. */
void nvs_store_init(void);

/* Saved Wi-Fi credentials in NVS (namespace "wifi"). */
bool nvs_store_wifi_load(char *ssid, size_t ssid_len, char *pass, size_t pass_len);
void nvs_store_wifi_save(const char *ssid, const char *pass);
void nvs_store_wifi_erase(void);

/* Small numeric settings (e.g. the best solve time). */
bool nvs_store_get_u32(const char *ns, const char *key, uint32_t *out);
void nvs_store_set_u32(const char *ns, const char *key, uint32_t value);
