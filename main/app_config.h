#pragma once

/* ---------- Device / AWS IoT ---------- */
#define DEVICE_ID          "cockrillwf27-esp32s3"   /* AWS IoT thing name = MQTT client id */
#define AWS_IOT_ENDPOINT   "mqtts://a2rgwh0228ui2o-ats.iot.us-east-2.amazonaws.com:443"
#define TOPIC_ROOT         "ee419_lab"
#define PUZZLE_NAME        "lissajous"

/* ---------- Wi-Fi one-time setup ---------- */
#define SETUP_AP_SSID      "PhaseLock-Setup"        /* open network the ESP creates for setup */
#define SETUP_DEFAULT_SSID "NEB426"                 /* pre-filled on the setup page */

/* ---------- Puzzle behaviour ---------- */
/* 0: any knob turn starts a round.
 * 1: the title screen shows LOCKED until an MQTT {"cmd":"enable"} arrives,
 *    and the puzzle locks again after each solve.
 * This is the default of the "require_enable" switch, which MQTT can change. */
#define PUZZLE_REQUIRE_ENABLE  0

#define START_RATIO_INDEX   5      /* 3:5  (see ratio table in game.c) */
#define START_PHASE_INDEX   2      /* pi/2 */
#define TARGET_RATIO_INDEX  0      /* 1:1  */
#define TARGET_PHASE_INDEX  0      /* 0    */

#define SOLVED_SCREEN_MS    4500   /* unlock animation + hold, then back to title */

/* ---------- Feature switches: defaults ----------
 * Each can be changed at runtime over MQTT ({"cmd":"set","key":"wobble","value":false});
 * changed values are saved in flash and survive reboots and re-flashing.
 * {"cmd":"reset_settings"} puts these defaults back.
 */
#define DEFAULT_LEDS        1      /* knob NeoPixels */
#define DEFAULT_WOBBLE      1      /* scope-style drift that settles near the target */
#define DEFAULT_AFTERGLOW   1      /* phosphor trail behind the trace */
#define DEFAULT_TIMER       1      /* solve timer and best time */
#define DEFAULT_HINTS       1      /* knob-press hints */

/* ---------- Hints ---------- */
#define HINT_PENALTY_MS     10000  /* added to the solve time for each hint used */
#define HINT_SHOW_MS        6000   /* how long a hint stays on screen */
