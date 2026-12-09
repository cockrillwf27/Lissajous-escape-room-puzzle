/*
 * EE-419 Final Project - "Phase Lock" Lissajous escape-room puzzle
 * Adafruit ESP32-S3 Feather + 3.5" 480x320 TFT FeatherWing (HX8357D)
 * Two Adafruit STEMMA QT rotary encoders (Seesaw): 0x36 = ratio, 0x37 = phase
 *
 * Tasks:
 *   game  (core 1) - display, encoders, puzzle state machine
 *   net   (core 0) - Wi-Fi join / one-time setup portal, then starts MQTT
 *   MQTT commands reach the game through a queue (game_post_cmd).
 *
 * Features: knob NeoPixels, scope-style trace wobble with afterglow, solve timer
 * and best time, progressive hints (press either knob). Each can
 * be switched on/off over MQTT; see settings.h.
 *
 * Wi-Fi reset: hold either knob's push button while the board boots
 * (or the Feather's BOOT button right after reset) for 3 seconds.
 */
#include <stdbool.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"

#include "display.h"
#include "gfx.h"
#include "encoders.h"
#include "game.h"
#include "mqtt_app.h"
#include "settings.h"
#include "wifi_portal.h"

static const char *TAG = "main";

static bool s_force_setup;

static void on_got_ip(void)
{
    mqtt_app_start(game_post_cmd);   /* starts once; esp-mqtt reconnects by itself */
}

static void net_task(void *arg)
{
    (void)arg;
    wifi_portal_start(s_force_setup, on_got_ip);
    vTaskDelete(NULL);
}

static void boot_message(const char *line1, const char *line2, uint8_t color)
{
    gfx_clear(C_BLACK);
    gfx_text_centered(130, line1, 3, color);
    if (line2) gfx_text_centered(170, line2, 2, color);
    gfx_flush();
}

/* Holding a knob button for 3 s at boot erases the saved Wi-Fi network. */
static bool wifi_reset_requested(void)
{
    if (!encoder_button_pressed(ENC_RATIO) && !encoder_button_pressed(ENC_PHASE)) {
        return false;
    }
    boot_message("KEEP HOLDING", "TO RESET WI-FI SETTINGS", C_AMBER);
    for (int i = 0; i < 30; i++) {
        vTaskDelay(pdMS_TO_TICKS(100));
        if (!encoder_button_pressed(ENC_RATIO) && !encoder_button_pressed(ENC_PHASE)) {
            return false;
        }
    }
    boot_message("WI-FI RESET", "STARTING SETUP NETWORK", C_GREEN);
    vTaskDelay(pdMS_TO_TICKS(1200));
    return true;
}

void app_main(void)
{
    gfx_init_palette();
    ESP_ERROR_CHECK(display_init());
    encoders_init();
    mqtt_app_init();
    settings_init();       /* feature switches, before the game reads them */
    game_init();

    s_force_setup = wifi_reset_requested();

    xTaskCreatePinnedToCore(net_task, "net", 6144, NULL, 4, NULL, 0);
    xTaskCreatePinnedToCore(game_task, "game", 8192, NULL, 5, NULL, 1);
    ESP_LOGI(TAG, "started");
}
