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
 *    and the puzzle locks again after each solve. */
#define PUZZLE_REQUIRE_ENABLE  0

#define START_RATIO_INDEX   5      /* 3:5  (see ratio table in game.c) */
#define START_PHASE_INDEX   2      /* pi/2 */
#define TARGET_RATIO_INDEX  0      /* 1:1  */
#define TARGET_PHASE_INDEX  0      /* 0    */

#define SOLVED_SCREEN_MS    4500   /* unlock animation + hold, then back to title */
