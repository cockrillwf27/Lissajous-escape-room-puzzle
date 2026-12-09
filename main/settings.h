#pragma once

#include <stdbool.h>
#include <stddef.h>

/*
 * Runtime feature switches. Defaults come from app_config.h; changes made over MQTT
 * ({"cmd":"set","key":"<name>","value":true|false}) are saved in flash (NVS) and
 * survive a reboot. To add a switch: a field here, one line in the table in
 * settings.c, and a check where the feature runs.
 */
typedef struct {
    bool leds;            /* knob NeoPixels */
    bool wobble;          /* scope-style drift that settles near the target */
    bool afterglow;       /* phosphor trail behind the moving trace */
    bool timer;           /* solve timer and best time on screen */
    bool hints;           /* knob-press hints */
    bool require_enable;  /* gated mode: wait for an MQTT "enable" before each round */
} settings_t;

extern settings_t g_settings;   /* read from any task; written only via settings_set() */

/* Load defaults, then any saved values. Call once at boot, before game_init(). */
void settings_init(void);

/* Change one switch by name and save it. False if the name is unknown. */
bool settings_set(const char *key, bool value);

/* Put back the defaults from app_config.h and clear the saved values. */
void settings_reset(void);

/* {"leds":true,"wobble":true,...} into buf. Returns the length written. */
int settings_to_json(char *buf, size_t len);
