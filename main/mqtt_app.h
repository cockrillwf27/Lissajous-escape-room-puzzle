#pragma once

#include <stdbool.h>

/* Commands accepted on TOPIC_ROOT/<DEVICE_ID>/cmd as {"cmd":"<name>"} (or the bare word).
 * Settings: {"cmd":"set","key":"<switch>","value":true|false}, {"cmd":"get_settings"},
 * {"cmd":"reset_settings"}; the current switches are published on .../settings. */
typedef enum {
    PUZZLE_CMD_RESET = 0,   /* "reset":   back to the title screen (locks again if gated) */
    PUZZLE_CMD_ENABLE,      /* "enable":  unlock the title screen so a knob turn starts a round */
    PUZZLE_CMD_DISABLE,     /* "disable": lock the puzzle and return to the title screen */
    PUZZLE_CMD_SOLVE,       /* "solve":   operator override, plays the solved sequence */
    PUZZLE_CMD_SETTINGS,    /* a feature switch changed ("set", "reset_settings"): redraw */
} puzzle_cmd_t;

typedef void (*mqtt_cmd_cb_t)(puzzle_cmd_t cmd);

/* False when the build has no AWS certificates (main/certs); MQTT is then a no-op. */
bool mqtt_app_available(void);

/* Call once at boot, before any other mqtt_app_* call. */
void mqtt_app_init(void);

/* Start the AWS IoT client. Safe to call more than once (starts only the first time). */
void mqtt_app_start(mqtt_cmd_cb_t on_cmd);

bool mqtt_app_is_connected(void);

/* Publish TOPIC_ROOT/<DEVICE_ID>/status. The latest status is also re-sent after every
 * reconnect, so a solve that happens while offline is still reported. */
void mqtt_app_publish_status(const char *state, int ratio_a, int ratio_b, const char *phase,
                             const char *extra_json);   /* extra fields, e.g. "\"timeMs\":1234", or NULL */
