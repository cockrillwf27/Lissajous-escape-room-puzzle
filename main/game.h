#pragma once

#include "mqtt_app.h"

/* Create the command queue and set encoder ranges. Call before game_task starts. */
void game_init(void);

/* FreeRTOS task: title screen -> puzzle -> solved animation -> title ... */
void game_task(void *arg);

/* Thread-safe: queue a command (called from the MQTT task). */
void game_post_cmd(puzzle_cmd_t cmd);
