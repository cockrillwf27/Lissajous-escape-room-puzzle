#include "settings.h"
#include "app_config.h"
#include "nvs_store.h"

#include <stdio.h>
#include <string.h>
#include "esp_log.h"

static const char *TAG = "settings";
#define NVS_NS "settings"

settings_t g_settings;

/* One row per switch: its MQTT / NVS name (15 characters at most), its field, its default. */
static const struct {
    const char *key;
    size_t offset;
    bool def;
} table[] = {
    {"leds",           offsetof(settings_t, leds),           DEFAULT_LEDS},
    {"wobble",         offsetof(settings_t, wobble),         DEFAULT_WOBBLE},
    {"afterglow",      offsetof(settings_t, afterglow),      DEFAULT_AFTERGLOW},
    {"timer",          offsetof(settings_t, timer),          DEFAULT_TIMER},
    {"hints",          offsetof(settings_t, hints),          DEFAULT_HINTS},
    {"require_enable", offsetof(settings_t, require_enable), PUZZLE_REQUIRE_ENABLE},
};
#define N_SETTINGS (sizeof(table) / sizeof(table[0]))

static bool *field(size_t i) { return (bool *)((char *)&g_settings + table[i].offset); }

void settings_init(void)
{
    for (size_t i = 0; i < N_SETTINGS; i++) {
        uint32_t v;
        *field(i) = nvs_store_get_u32(NVS_NS, table[i].key, &v) ? (v != 0) : table[i].def;
    }
    char buf[160];
    settings_to_json(buf, sizeof(buf));
    ESP_LOGI(TAG, "%s", buf);
}

bool settings_set(const char *key, bool value)
{
    for (size_t i = 0; i < N_SETTINGS; i++) {
        if (strcmp(key, table[i].key) == 0) {
            *field(i) = value;
            nvs_store_set_u32(NVS_NS, table[i].key, value ? 1 : 0);
            ESP_LOGI(TAG, "%s = %s", key, value ? "on" : "off");
            return true;
        }
    }
    ESP_LOGW(TAG, "unknown setting '%s'", key);
    return false;
}

void settings_reset(void)
{
    for (size_t i = 0; i < N_SETTINGS; i++) {
        *field(i) = table[i].def;
        nvs_store_set_u32(NVS_NS, table[i].key, table[i].def ? 1 : 0);
    }
    ESP_LOGI(TAG, "defaults restored");
}

int settings_to_json(char *buf, size_t len)
{
    int n = snprintf(buf, len, "{");
    for (size_t i = 0; i < N_SETTINGS && n < (int)len; i++) {
        n += snprintf(buf + n, len - n, "%s\"%s\":%s", i ? "," : "", table[i].key, *field(i) ? "true" : "false");
    }
    if (n < (int)len) n += snprintf(buf + n, len - n, "}");
    return n;
}
