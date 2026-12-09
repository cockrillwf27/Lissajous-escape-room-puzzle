#include "nvs_store.h"

#include "esp_log.h"
#include "nvs.h"
#include "nvs_flash.h"

static const char *TAG = "nvs_store";
#define NS "wifi"

void nvs_store_init(void)
{
    static bool done;
    if (done) return;
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);
    done = true;
}

bool nvs_store_wifi_load(char *ssid, size_t ssid_len, char *pass, size_t pass_len)
{
    nvs_store_init();
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READONLY, &h) != ESP_OK) return false;
    bool ok = nvs_get_str(h, "ssid", ssid, &ssid_len) == ESP_OK && ssid[0] != '\0';
    if (ok && nvs_get_str(h, "pass", pass, &pass_len) != ESP_OK) {
        pass[0] = '\0';   /* open network */
    }
    nvs_close(h);
    return ok;
}

void nvs_store_wifi_save(const char *ssid, const char *pass)
{
    nvs_store_init();
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_str(h, "ssid", ssid);
    nvs_set_str(h, "pass", pass);
    nvs_commit(h);
    nvs_close(h);
    ESP_LOGI(TAG, "Wi-Fi credentials saved");
}

void nvs_store_wifi_erase(void)
{
    nvs_store_init();
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READWRITE, &h) != ESP_OK) return;
    nvs_erase_all(h);
    nvs_commit(h);
    nvs_close(h);
    ESP_LOGW(TAG, "Wi-Fi credentials erased");
}

bool nvs_store_get_u32(const char *ns, const char *key, uint32_t *out)
{
    nvs_store_init();
    nvs_handle_t h;
    if (nvs_open(ns, NVS_READONLY, &h) != ESP_OK) return false;
    bool ok = nvs_get_u32(h, key, out) == ESP_OK;
    nvs_close(h);
    return ok;
}

void nvs_store_set_u32(const char *ns, const char *key, uint32_t value)
{
    nvs_store_init();
    nvs_handle_t h;
    if (nvs_open(ns, NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_u32(h, key, value);
    nvs_commit(h);
    nvs_close(h);
}
