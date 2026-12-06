#pragma once

#include <stdbool.h>

typedef enum {
    WIFI_STATE_OFF = 0,
    WIFI_STATE_CONNECTING,   /* saved credentials, trying to join */
    WIFI_STATE_CONNECTED,    /* have an IP address */
    WIFI_STATE_SETUP,        /* setup access point + web page running */
} wifi_state_t;

typedef void (*wifi_got_ip_cb_t)(void);

/*
 * One-time Wi-Fi setup.
 * With saved credentials: joins that network (keeps retrying after the first success).
 * Without them, if joining fails, or if force_setup is true: starts the open access
 * point SETUP_AP_SSID with a page at http://192.168.4.1/ that saves SSID + password
 * to flash and reboots.
 * Blocks while the first connection attempt runs (up to ~15 s), so call it from its
 * own task. on_got_ip runs (in the event task) every time an IP address is obtained.
 */
void wifi_portal_start(bool force_setup, wifi_got_ip_cb_t on_got_ip);

wifi_state_t wifi_portal_state(void);
bool wifi_portal_is_connected(void);
