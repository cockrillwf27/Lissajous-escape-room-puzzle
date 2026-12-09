/*
 * AWS IoT Core MQTT client (mutual TLS on port 443 with ALPN), adapted from the
 * EE-419 lab version.
 *
 * Topics (TOPIC_ROOT = "ee419_lab"):
 *   publish   ee419_lab/register            {"deviceId":..,"puzzle":"lissajous"}   on connect
 *   publish   ee419_lab/<id>/status         {"deviceId":..,"puzzle":..,"state":..,"ratio":"3:5","phase":"pi/2"}
 *                                           solved adds "timeMs", "hints", "best"
 *   subscribe ee419_lab/<id>/cmd            {"cmd":"reset"|"enable"|"disable"|"solve"}
 *                                           {"cmd":"set","key":"wobble","value":false}
 *                                           {"cmd":"get_settings"}, {"cmd":"reset_settings"}
 *   The feature switches ride on the status topic as "settings":{"leds":true,...}, on connect,
 *   after a set / reset_settings and on get_settings. The course IoT policy only allows the four
 *   lab topics; publishing anywhere else makes AWS IoT drop the connection.
 *   last will ee419_lab/unregister          {"deviceId":..}
 */
#include "mqtt_app.h"
#include "app_config.h"
#include "settings.h"

#include <stdio.h>
#include <string.h>
#include "esp_log.h"

static const char *TAG = "mqtt";

#ifndef HAVE_AWS_CERTS

bool mqtt_app_available(void) { return false; }
void mqtt_app_init(void) {}
void mqtt_app_start(mqtt_cmd_cb_t on_cmd)
{
    (void)on_cmd;
    ESP_LOGW(TAG, "no AWS certificates in main/certs: MQTT disabled");
}
bool mqtt_app_is_connected(void) { return false; }
void mqtt_app_publish_status(const char *state, int a, int b, const char *phase, const char *extra)
{
    (void)state; (void)a; (void)b; (void)phase; (void)extra;
}

#else

#include "mqtt_client.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

extern const uint8_t device_cert_pem_start[] asm("_binary_device_cert_pem_start");
extern const uint8_t device_key_pem_start[]  asm("_binary_device_private_key_start");
extern const uint8_t server_cert_pem_start[] asm("_binary_AmazonRootCA1_pem_start");

#define TOPIC_CMD      TOPIC_ROOT "/" DEVICE_ID "/cmd"
#define TOPIC_STATUS   TOPIC_ROOT "/" DEVICE_ID "/status"
#define TOPIC_REGISTER TOPIC_ROOT "/register"
#define TOPIC_UNREG    TOPIC_ROOT "/unregister"

static esp_mqtt_client_handle_t s_client;
static volatile bool s_connected;
static mqtt_cmd_cb_t s_on_cmd;
static SemaphoreHandle_t s_lock;
static char s_status[300];          /* last status JSON, re-sent on reconnect */

/* Finds "key":"value" in a small JSON object. No nesting or escapes needed here. */
static bool json_get_string(const char *js, int len, const char *key, char *out, size_t out_len)
{
    char pat[24];
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    const char *end = js + len;
    const char *p = js;
    size_t plen = strlen(pat);
    for (; p + plen <= end; p++) {
        if (memcmp(p, pat, plen) == 0) break;
    }
    if (p + plen > end) return false;
    p += plen;
    while (p < end && (*p == ' ' || *p == ':' || *p == '\t')) p++;
    if (p >= end || *p != '"') return false;
    p++;
    size_t n = 0;
    while (p < end && *p != '"' && n + 1 < out_len) out[n++] = *p++;
    out[n] = '\0';
    return n > 0;
}

/* Finds "key": true|false|1|0|"on"|"off". */
static bool json_get_bool(const char *js, int len, const char *key, bool *out)
{
    char pat[24];
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    const char *end = js + len;
    const char *p = js;
    size_t plen = strlen(pat);
    for (; p + plen <= end; p++) {
        if (memcmp(p, pat, plen) == 0) break;
    }
    if (p + plen > end) return false;
    p += plen;
    while (p < end && (*p == ' ' || *p == ':' || *p == '\t' || *p == '"')) p++;
    if (end - p >= 4 && (memcmp(p, "true", 4) == 0)) { *out = true; return true; }
    if (end - p >= 5 && (memcmp(p, "false", 5) == 0)) { *out = false; return true; }
    if (end - p >= 2 && (memcmp(p, "on", 2) == 0)) { *out = true; return true; }
    if (end - p >= 3 && (memcmp(p, "off", 3) == 0)) { *out = false; return true; }
    if (p < end && (*p == '1' || *p == '0')) { *out = (*p == '1'); return true; }
    return false;
}

/* Current status plus "settings":{...}, on the status topic (the only one the policy allows). */
static void publish_settings(void)
{
    char sw[160];
    char body[sizeof(s_status) + sizeof(sw) + 16];
    settings_to_json(sw, sizeof(sw));
    xSemaphoreTake(s_lock, portMAX_DELAY);
    size_t n = strlen(s_status);
    if (n > 1 && s_status[n - 1] == '}') {
        snprintf(body, sizeof(body), "%.*s,\"settings\":%s}", (int)(n - 1), s_status, sw);
    } else {
        snprintf(body, sizeof(body), "{\"deviceId\":\"%s\",\"puzzle\":\"%s\",\"settings\":%s}",
                 DEVICE_ID, PUZZLE_NAME, sw);
    }
    xSemaphoreGive(s_lock);
    esp_mqtt_client_publish(s_client, TOPIC_STATUS, body, 0, 1, 0);
}

static void handle_cmd(const char *data, int len)
{
    char cmd[20] = {0};
    if (!json_get_string(data, len, "cmd", cmd, sizeof(cmd))) {
        /* also accept a bare word payload, e.g. reset */
        int n = len < (int)sizeof(cmd) - 1 ? len : (int)sizeof(cmd) - 1;
        memcpy(cmd, data, n);
        cmd[n] = '\0';
    }
    if (strcmp(cmd, "set") == 0) {
        char key[20];
        bool value;
        if (json_get_string(data, len, "key", key, sizeof(key)) && json_get_bool(data, len, "value", &value) &&
            settings_set(key, value)) {
            if (s_on_cmd) s_on_cmd(PUZZLE_CMD_SETTINGS);
        } else {
            ESP_LOGW(TAG, "bad set command: %.*s", len, data);
        }
        publish_settings();   /* always answer with the current switches */
        return;
    }
    if (strcmp(cmd, "get_settings") == 0) {
        publish_settings();
        return;
    }
    if (strcmp(cmd, "reset_settings") == 0) {
        settings_reset();
        if (s_on_cmd) s_on_cmd(PUZZLE_CMD_SETTINGS);
        publish_settings();
        return;
    }

    static const struct { const char *name; puzzle_cmd_t cmd; } map[] = {
        {"reset", PUZZLE_CMD_RESET}, {"enable", PUZZLE_CMD_ENABLE},
        {"disable", PUZZLE_CMD_DISABLE}, {"solve", PUZZLE_CMD_SOLVE},
    };
    for (size_t i = 0; i < sizeof(map) / sizeof(map[0]); i++) {
        if (strcmp(cmd, map[i].name) == 0) {
            ESP_LOGI(TAG, "command: %s", cmd);
            if (s_on_cmd) s_on_cmd(map[i].cmd);
            return;
        }
    }
    ESP_LOGW(TAG, "unknown command: %.*s", len, data);
}

static void publish_cached_status(void)
{
    char body[sizeof(s_status)];
    xSemaphoreTake(s_lock, portMAX_DELAY);
    strcpy(body, s_status);
    xSemaphoreGive(s_lock);
    if (body[0]) {
        esp_mqtt_client_publish(s_client, TOPIC_STATUS, body, 0, 1, 0);
    }
}

static void mqtt_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    (void)base;
    esp_mqtt_event_handle_t e = data;

    switch (id) {
    case MQTT_EVENT_CONNECTED:
        ESP_LOGI(TAG, "connected to AWS IoT");
        s_connected = true;
        esp_mqtt_client_subscribe(s_client, TOPIC_CMD, 1);
        esp_mqtt_client_publish(s_client, TOPIC_REGISTER,
                                "{\"deviceId\":\"" DEVICE_ID "\",\"puzzle\":\"" PUZZLE_NAME "\"}", 0, 1, 0);
        publish_settings();   /* status + switches in one message */
        break;
    case MQTT_EVENT_DATA:
        if (e->topic_len == (int)strlen(TOPIC_CMD) &&
            strncmp(e->topic, TOPIC_CMD, e->topic_len) == 0 && e->data_len > 0) {
            handle_cmd(e->data, e->data_len);
        }
        break;
    case MQTT_EVENT_DISCONNECTED:
        ESP_LOGW(TAG, "disconnected");
        s_connected = false;
        break;
    default:
        break;
    }
}

bool mqtt_app_available(void) { return true; }

bool mqtt_app_is_connected(void) { return s_connected; }

void mqtt_app_publish_status(const char *state, int a, int b, const char *phase, const char *extra)
{
    if (!s_lock) return;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    snprintf(s_status, sizeof(s_status),
             "{\"deviceId\":\"%s\",\"puzzle\":\"%s\",\"state\":\"%s\",\"ratio\":\"%d:%d\",\"phase\":\"%s\"%s%s}",
             DEVICE_ID, PUZZLE_NAME, state, a, b, phase, extra ? "," : "", extra ? extra : "");
    xSemaphoreGive(s_lock);
    ESP_LOGI(TAG, "status %s", s_status);
    if (s_connected) {
        publish_cached_status();
    }
}

void mqtt_app_start(mqtt_cmd_cb_t on_cmd)
{
    if (s_client) return;
    s_on_cmd = on_cmd;

    static const char *alpn_protos[] = { "x-amzn-mqtt-ca", NULL };
    const esp_mqtt_client_config_t cfg = {
        .broker = {
            .address.uri = AWS_IOT_ENDPOINT,
            .verification = {
                .certificate = (const char *)server_cert_pem_start,
                .alpn_protos = alpn_protos,
            },
        },
        .credentials = {
            .client_id = DEVICE_ID,
            .authentication = {
                .certificate = (const char *)device_cert_pem_start,
                .key = (const char *)device_key_pem_start,
            },
        },
        .session = {
            .last_will = {
                .topic = TOPIC_UNREG,
                .msg = "{\"deviceId\":\"" DEVICE_ID "\"}",
                .qos = 0,
                .retain = false,
            },
            .keepalive = 60,
        },
    };

    ESP_LOGI(TAG, "starting AWS IoT client id %s", DEVICE_ID);
    s_client = esp_mqtt_client_init(&cfg);
    esp_mqtt_client_register_event(s_client, ESP_EVENT_ANY_ID, mqtt_event, NULL);
    esp_mqtt_client_start(s_client);
}

void mqtt_app_init(void)
{
    if (!s_lock) s_lock = xSemaphoreCreateMutex();
}

#endif
