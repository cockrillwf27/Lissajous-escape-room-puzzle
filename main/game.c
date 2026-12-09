/*
 * Phase Lock - escape-room puzzle.
 * The player turns two knobs to change the frequency ratio and phase of an X-Y
 * (Lissajous) display. The lock opens at TARGET_RATIO / TARGET_PHASE.
 *
 *   TITLE  --any knob turn or press (when not locked)-->  PLAY  --target reached-->  SOLVED
 *     ^                                                                                  |
 *     +------------------------------ after SOLVED_SCREEN_MS ---------------------------+
 *
 * While playing:
 *  - the trace wobbles like a slightly mistuned scope signal; the closer the knobs are
 *    to the target, the steadier it gets, and it locks still when solved
 *  - the knob NeoPixels go from red through amber to green as the match improves
 *  - a timer runs; each hint (press either knob) adds HINT_PENALTY_MS
 *  - the best time is kept in flash and shown on the title screen
 * Each of these can be switched off over MQTT (see settings.h).
 */
#include "game.h"
#include "app_config.h"
#include "encoders.h"
#include "gfx.h"
#include "mqtt_app.h"
#include "nvs_store.h"
#include "settings.h"
#include "wifi_portal.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "esp_timer.h"
#include "esp_log.h"

static const char *TAG = "game";

/* ---------- puzzle parameters ----------
 * Matches the standard Lissajous reference table (rows a:b, columns phase):
 *     x(t) = -cos(b*t + phase/a)    horizontal, higher frequency
 *     y(t) = -cos(a*t)              vertical
 * Every row is an open curve at 0 and pi and a closed figure in between. The
 * reference table draws 3:5 mirrored left-right, hence its mirror flag.
 */
typedef struct { uint8_t a, b; bool mirror; } ratio_t;

static const ratio_t ratios[] = {
    {1, 1, false}, {1, 2, false}, {1, 3, false}, {2, 3, false},
    {3, 4, false}, {3, 5, true},  {4, 5, false}, {5, 6, false},
};
#define NUM_RATIOS ((int)(sizeof(ratios) / sizeof(ratios[0])))

static const float phases[] = {0.0f, (float)M_PI / 4, (float)M_PI / 2, 3.0f * (float)M_PI / 4, (float)M_PI};
static const char *const phase_screen[] = {"0", "~/4", "~/2", "3~/4", "~"};       /* '~' renders as pi */
static const char *const phase_json[]   = {"0", "pi/4", "pi/2", "3pi/4", "pi"};
#define NUM_PHASES ((int)(sizeof(phases) / sizeof(phases[0])))

/* Progressive hints: two lines each, at most 30 characters a line. */
static const char *const hints[][2] = {
    {"HINT 1: FIND THE SIMPLEST",   "SHAPE A SCOPE CAN DRAW."},
    {"HINT 2: SAME FREQUENCY ON",   "BOTH AXES MAKES ONE LOOP."},
    {"HINT 3: IN PHASE, THAT LOOP", "FLATTENS INTO A LINE."},
};
#define NUM_HINTS ((int)(sizeof(hints) / sizeof(hints[0])))

#define LED_LEVEL 70            /* NeoPixel brightness, 0..255 */
#define NVS_NS    "game"
#define NVS_BEST  "best_ms"

/* ---------- state ---------- */
typedef enum { ST_TITLE, ST_PLAY } game_state_t;

static game_state_t s_state;
static bool s_locked;                 /* title screen waits for an MQTT "enable" */
static QueueHandle_t s_cmd_q;

static uint32_t s_round_start;        /* ms; 0 = round not timed (operator solve) */
static int s_hints_used;
static int s_hint_shown = -1;         /* index of the hint on screen, -1 = none */
static uint32_t s_hint_until;
static uint32_t s_best_ms;            /* 0 = no best time yet */
static bool s_input_prev;             /* a knob button was held at the last poll */

static bool s_glow_valid;             /* afterglow: the previous frame's trace */
static float s_glow_phase;

static uint32_t now_ms(void) { return (uint32_t)(esp_timer_get_time() / 1000); }

static void wait_ms(uint32_t ms) { vTaskDelay(pdMS_TO_TICKS(ms) ? pdMS_TO_TICKS(ms) : 1); }

static void format_time(char *buf, size_t len, uint32_t ms)
{
    const uint32_t s = ms / 1000;
    snprintf(buf, len, "%u:%02u", (unsigned)(s / 60), (unsigned)(s % 60));
}

/* Steps from index to target the short way round (the knobs wrap), 0..1. */
static float ring_distance(int index, int target, int count)
{
    int d = index > target ? index - target : target - index;
    if (count - d < d) d = count - d;
    return (float)d / (float)(count / 2);
}

/* 0 (far) .. 1 (on target), from how many steps each knob is away. */
static float match_level(void)
{
    const float dr = ring_distance(encoder_index(ENC_RATIO), TARGET_RATIO_INDEX, NUM_RATIOS);
    const float dp = ring_distance(encoder_index(ENC_PHASE), TARGET_PHASE_INDEX, NUM_PHASES);
    return 1.0f - 0.5f * (dr + dp);
}

static uint32_t elapsed_ms(void)
{
    if (!s_round_start) return 0;
    return now_ms() - s_round_start + (uint32_t)s_hints_used * HINT_PENALTY_MS;
}

/* ====================================================================== */
/*  Knob lights                                                           */
/* ====================================================================== */

static void leds_set(uint8_t r, uint8_t g, uint8_t b)
{
    if (!g_settings.leds) r = g = b = 0;
    encoders_set_leds(r, g, b);
}

static uint8_t scale8(float v) { return (uint8_t)lroundf(fminf(1.0f, fmaxf(0.0f, v)) * LED_LEVEL); }

/* red (m = 0) -> amber (0.5) -> green (1) */
static void leds_match(float m)
{
    float r, g;
    if (m < 0.5f) { r = 1.0f; g = 0.55f * (m / 0.5f); }
    else          { r = 1.0f - (m - 0.5f) / 0.5f; g = 0.55f + 0.45f * (m - 0.5f) / 0.5f; }
    leds_set(scale8(r), scale8(g), 0);
}

static void leds_title(uint32_t t)
{
    if (s_locked) {
        leds_set(scale8(1.0f), scale8(0.45f), 0);                 /* steady amber */
    } else {
        const float breath = 0.2f + 0.8f * (0.5f + 0.5f * sinf(2.0f * (float)M_PI * t / 3000.0f));
        leds_set(0, scale8(breath), scale8(breath * 0.15f));      /* breathing green */
    }
}

/* ====================================================================== */
/*  Drawing helpers                                                       */
/* ====================================================================== */

#define CURVE_AMP 148                       /* px */
#define CURVE_X   (GFX_W / 2 - CURVE_AMP - 4)   /* animated region around the trace */
#define CURVE_Y   (GFX_H / 2 - CURVE_AMP - 4)
#define CURVE_W   (2 * CURVE_AMP + 8)
#define CURVE_H   (2 * CURVE_AMP + 8)

static void draw_lissajous(const ratio_t *r, float phase, uint8_t color)
{
    const int cx = GFX_W / 2, cy = GFX_H / 2;
    const float amp = (float)CURVE_AMP;
    const float sx = r->mirror ? 1.0f : -1.0f;
    int px = 0, py = 0;
    for (int i = 0; i <= 1500; i++) {
        const float t = 2.0f * (float)M_PI * (float)i / 1500.0f;
        const int x = cx + (int)lroundf(amp * sx * cosf(r->b * t + phase / r->a));
        const int y = cy + (int)lroundf(amp * cosf(r->a * t));   /* -(-cos): screen y points down */
        if (i) gfx_line_thick(px, py, x, y, color);
        px = x; py = y;
    }
}

/*
 * Padlock. (cx, top) = centre/top of the body, s = scale (1.0 = 120 px wide body).
 * lift raises the shackle; swing (0..pi) rotates it about its right leg, as if
 * seen swinging open in 3-D.
 */
static void draw_padlock(int cx, int top, float s, float lift, float swing, uint8_t edge, uint8_t fill)
{
    const float R = 38.0f * s;                /* shackle centre-line radius */
    const int sr = (int)fmaxf(1.0f, 7.0f * s); /* shackle stroke radius */
    const float pivot = cx + R;
    const float arc_y = top - 30.0f * s - lift;
    const float leg_bottom = top + 8.0f * s - lift;
    const float k = cosf(swing);

    /* shackle centre line: left leg up, arc over, right leg down */
    const float step = fmaxf(1.0f, 2.0f * s);
    for (float y = leg_bottom; y >= arc_y; y -= step)
        gfx_fill_circle((int)lroundf(pivot + (cx - R - pivot) * k), (int)y, sr, edge);
    for (float a = (float)M_PI; a >= 0.0f; a -= 0.05f)
        gfx_fill_circle((int)lroundf(pivot + (cx + R * cosf(a) - pivot) * k),
                        (int)lroundf(arc_y - R * sinf(a)), sr, edge);
    for (float y = arc_y; y <= leg_bottom; y += step)
        gfx_fill_circle((int)pivot, (int)y, sr, edge);

    /* body with rounded corners */
    const int w = (int)(120 * s), h = (int)(92 * s), rad = (int)fmaxf(1.0f, 12 * s);
    const int x0 = cx - w / 2;
    gfx_fill_rect(x0 + rad, top, w - 2 * rad, h, edge);
    gfx_fill_rect(x0, top + rad, w, h - 2 * rad, edge);
    gfx_fill_circle(x0 + rad, top + rad, rad, edge);
    gfx_fill_circle(x0 + w - 1 - rad, top + rad, rad, edge);
    gfx_fill_circle(x0 + rad, top + h - 1 - rad, rad, edge);
    gfx_fill_circle(x0 + w - 1 - rad, top + h - 1 - rad, rad, edge);
    const int b = (int)fmaxf(1.0f, 4 * s);   /* border */
    gfx_fill_rect(x0 + b + rad / 2, top + b, w - 2 * b - rad, h - 2 * b, fill);
    gfx_fill_rect(x0 + b, top + b + rad / 2, w - 2 * b, h - 2 * b - rad, fill);

    /* keyhole */
    gfx_fill_circle(cx, top + (int)(34 * s), (int)fmaxf(1.0f, 10 * s), C_BLACK);
    gfx_fill_rect(cx - (int)fmaxf(1.0f, 4 * s), top + (int)(34 * s), (int)fmaxf(2.0f, 8 * s), (int)(30 * s), C_BLACK);
}

static void draw_net_status(int x_right, int y, int scale)
{
    const char *txt;
    uint8_t c;
    wifi_state_t w = wifi_portal_state();
    if (w == WIFI_STATE_SETUP)            { txt = "WIFI SETUP";   c = C_AMBER; }
    else if (!mqtt_app_available())       { txt = "OFFLINE MODE"; c = C_GREY; }
    else if (mqtt_app_is_connected())     { txt = "* ONLINE";     c = C_GREEN; }
    else if (w == WIFI_STATE_CONNECTED)   { txt = "MQTT...";      c = C_AMBER; }
    else                                  { txt = "WIFI...";      c = C_GREY; }
    gfx_text(x_right - gfx_text_width(txt, scale), y, txt, scale, c);
}

/* A number that changes whenever anything shown by draw_net_status() changes. */
static int net_signature(void)
{
    return (int)wifi_portal_state() * 4 + (mqtt_app_is_connected() ? 2 : 0) + (mqtt_app_available() ? 1 : 0);
}

static void publish_extra(const char *state, const char *extra)
{
    const ratio_t *r = &ratios[encoder_index(ENC_RATIO)];
    mqtt_app_publish_status(state, r->a, r->b, phase_json[encoder_index(ENC_PHASE)], extra);
}

static void publish(const char *state)
{
    publish_extra(state, NULL);
}

/* Either knob's push button. Returns true once per press (not while held). */
static bool input_pressed(void)
{
    const bool down = encoder_button_pressed(ENC_RATIO) || encoder_button_pressed(ENC_PHASE);
    const bool edge = down && !s_input_prev;
    s_input_prev = down;
    return edge;
}

/* ====================================================================== */
/*  Title screen                                                          */
/* ====================================================================== */

#define TITLE_Y      14
#define SUB_Y        70
#define STRIP_Y      92
#define STRIP_H      146
#define PROMPT_Y     246      /* prompt band: PROMPT_TOP .. PROMPT_TOP+PROMPT_H */
#define PROMPT_TOP   238
#define PROMPT_H     38
#define FOOTER_Y     282

static void title_draw_prompt(bool visible)
{
    gfx_fill_rect(0, PROMPT_TOP, GFX_W, PROMPT_H, C_BLACK);
    if (!visible) return;
    if (s_locked) {
        const char *t = "LOCKED * AWAITING SIGNAL";
        const int w = gfx_text_width(t, 2);
        const int x = (GFX_W - w + 34) / 2;
        draw_padlock(x - 20, PROMPT_Y + 8, 0.2f, 0, 0, C_AMBER, C_AMBER_DIM);
        gfx_text(x, PROMPT_Y + 6, t, 2, C_AMBER);
    } else {
        gfx_text_centered(PROMPT_Y, "TURN A KNOB TO BEGIN", 3, C_GREEN);
    }
}

static void title_draw_footer(void)
{
    gfx_fill_rect(0, FOOTER_Y - 4, GFX_W, GFX_H - FOOTER_Y + 4, C_BLACK);
    if (wifi_portal_state() == WIFI_STATE_SETUP) {
        gfx_text_centered(FOOTER_Y, "WIFI SETUP: JOIN " SETUP_AP_SSID, 2, C_AMBER);
        gfx_text_centered(FOOTER_Y + 18, "THEN OPEN 192.168.4.1", 2, C_AMBER);
        return;
    }
    gfx_text(8, FOOTER_Y + 16, "EE-419 * VMI '27 ", 2, C_GREEN_DIM);
    draw_net_status(GFX_W - 8, FOOTER_Y + 16, 2);
}

/* Moving waves inside the strip. t in seconds. */
static void title_draw_strip(float t)
{
    gfx_fill_rect(0, STRIP_Y, GFX_W, STRIP_H, C_BLACK);
    gfx_graticule(0, STRIP_Y, GFX_W, STRIP_H, 40);

    static const struct { float cycles, speed, amp, phase2; uint8_t color; } wave[] = {
        {2.0f,  1.7f, 50.0f, 0.0f, C_GREEN},
        {3.0f, -2.4f, 36.0f, 1.3f, C_CYAN},
        {5.0f,  3.3f, 22.0f, 2.1f, C_AMBER},
    };
    const float cy = STRIP_Y + STRIP_H / 2.0f;
    for (int k = 0; k < 3; k++) {
        const float amp = wave[k].amp * (0.75f + 0.25f * sinf(0.8f * t + wave[k].phase2));
        int px = 0, py = 0;
        for (int x = 0; x <= GFX_W; x += 4) {
            const float u = 2.0f * (float)M_PI * wave[k].cycles * x / GFX_W;
            /* a little second harmonic makes the traces look like real signals */
            const float v = sinf(u - wave[k].speed * t) + 0.25f * sinf(2.0f * u + wave[k].phase2 + t);
            const int y = (int)lroundf(cy - amp * v / 1.25f);
            if (x) gfx_line_thick(px, py, x, y, wave[k].color);
            px = x; py = y;
        }
    }

    /* best time, like a scope's measurement readout */
    if (s_best_ms && g_settings.timer) {
        char buf[20], t_str[8];
        format_time(t_str, sizeof(t_str), s_best_ms);
        snprintf(buf, sizeof(buf), "BEST %s", t_str);
        const int w = gfx_text_width(buf, 2);
        gfx_fill_rect(GFX_W - w - 16, STRIP_Y + 4, w + 12, 22, C_BLACK);
        gfx_text(GFX_W - w - 10, STRIP_Y + 8, buf, 2, C_AMBER);
    }
}

static void title_enter(void)
{
    s_state = ST_TITLE;
    s_round_start = 0;
    encoder_set_index(ENC_RATIO, START_RATIO_INDEX);   /* status shows the puzzle's start values */
    encoder_set_index(ENC_PHASE, START_PHASE_INDEX);
    gfx_clear(C_BLACK);
    gfx_text_glow((GFX_W - gfx_text_width("PHASE LOCK", 7)) / 2, TITLE_Y, "PHASE LOCK", 7, C_GREEN);
    gfx_text_centered(SUB_Y, "MATCH THE SIGNAL TO UNLOCK", 2, C_GREEN_MID);
    title_draw_strip(0);
    title_draw_prompt(true);
    title_draw_footer();
    gfx_flush();
    publish(s_locked ? "locked" : "idle");
}

/* One animation frame (~15 fps). Returns after the frame is sent. */
static void title_frame(void)
{
    static uint32_t t0;
    static bool prompt_on = true;
    static int net_sig = -1;
    if (!t0) t0 = now_ms();
    const uint32_t t = now_ms() - t0;

    title_draw_strip(t / 1000.0f);
    gfx_flush_rect(0, STRIP_Y, GFX_W, STRIP_H);

    /* blink: on 800 ms, off 400 ms */
    const bool on = (t % 1200) < 800;
    if (on != prompt_on) {
        prompt_on = on;
        title_draw_prompt(on);
        gfx_flush_rect(0, PROMPT_TOP, GFX_W, PROMPT_H);
    }
    const int sig = net_signature();
    if (sig != net_sig) {
        net_sig = sig;
        title_draw_footer();
        gfx_flush_rect(0, FOOTER_Y - 4, GFX_W, GFX_H - FOOTER_Y + 4);
    }
    leds_title(t);
    wait_ms(10);
}

/* ====================================================================== */
/*  Puzzle screen                                                         */
/* ====================================================================== */

#define STATS_X 394
#define STATS_Y 26
#define STATS_W (GFX_W - STATS_X)
#define STATS_H 168
#define BANNER_X 4
#define BANNER_Y 262
#define BANNER_W 386
#define BANNER_H 52

/* Phase wobble (rad) at time t: like a slightly mistuned signal. It shrinks as the
 * match improves and is zero on target, so the trace "locks" when solved. */
static float wobble(uint32_t t)
{
    if (!g_settings.wobble) return 0.0f;
    const float d = 0.45f * (1.0f - match_level());
    const float s = t / 1000.0f;
    return d * (sinf(2.0f * (float)M_PI * 0.35f * s) + 0.5f * sinf(2.0f * (float)M_PI * 0.9f * s + 1.0f));
}

static void play_draw_stats(void)
{
    char buf[12];
    gfx_fill_rect(STATS_X, STATS_Y, STATS_W, STATS_H, C_BLACK);
    if (g_settings.hints) {
        gfx_text(STATS_X + 4, STATS_Y + 60, "HINTS", 2, C_GREY);
        snprintf(buf, sizeof(buf), "%d", s_hints_used);
        gfx_text(STATS_X + 4, STATS_Y + 80, buf, 3, s_hints_used ? C_AMBER : C_GREEN);
    }
    if (!g_settings.timer) return;
    gfx_text(STATS_X + 4, STATS_Y + 4, "TIME", 2, C_GREY);
    format_time(buf, sizeof(buf), elapsed_ms());
    gfx_text(STATS_X + 4, STATS_Y + 24, buf, 3, C_GREEN);
    gfx_text(STATS_X + 4, STATS_Y + 116, "BEST", 2, C_GREY);
    if (s_best_ms) format_time(buf, sizeof(buf), s_best_ms);
    else snprintf(buf, sizeof(buf), "--");
    gfx_text(STATS_X + 4, STATS_Y + 136, buf, 3, s_best_ms ? C_AMBER : C_GREY);
}

static void play_draw_hint_label(void)
{
    gfx_text(STATS_X + 4, 284, "PRESS A KNOB", 1, C_AMBER);
    gfx_text(STATS_X + 4, 296, "FOR A HINT", 1, C_AMBER);
}

static void play_draw_banner(void)
{
    if (s_hint_shown < 0) return;
    gfx_fill_rect(BANNER_X, BANNER_Y, BANNER_W, BANNER_H, C_BLACK);
    gfx_rect(BANNER_X, BANNER_Y, BANNER_W, BANNER_H, C_AMBER);
    gfx_text(BANNER_X + 10, BANNER_Y + 10, hints[s_hint_shown][0], 2, C_AMBER);
    gfx_text(BANNER_X + 10, BANNER_Y + 30, hints[s_hint_shown][1], 2, C_AMBER);
}

/* The moving parts: trace (with afterglow) and the hint banner. */
static void play_draw_trace(float phase, uint8_t color, bool glow)
{
    const ratio_t *r = &ratios[encoder_index(ENC_RATIO)];
    gfx_set_clip(CURVE_X, CURVE_Y, CURVE_W, CURVE_H);
    gfx_fill_rect(CURVE_X, CURVE_Y, CURVE_W, CURVE_H, C_BLACK);
    gfx_graticule(0, 0, GFX_W, GFX_H, 40);
    if (glow && s_glow_valid && g_settings.afterglow) draw_lissajous(r, s_glow_phase, C_GREEN_DIM);
    draw_lissajous(r, phase, color);
    gfx_clear_clip();
    s_glow_phase = phase;
    s_glow_valid = true;
    play_draw_banner();
}

/* Whole screen: after a knob step, a hint, or entering the round. */
static void play_draw(uint8_t trace_color)
{
    const int ri = encoder_index(ENC_RATIO), pi = encoder_index(ENC_PHASE);
    const ratio_t *r = &ratios[ri];
    char buf[8];

    gfx_clear(C_BLACK);
    gfx_graticule(0, 0, GFX_W, GFX_H, 40);

    gfx_text(8, 8, "RATIO", 2, C_GREY);
    snprintf(buf, sizeof(buf), "%d:%d", r->a, r->b);
    gfx_text(8, 28, buf, 3, C_GREEN);
    gfx_text(8, 70, "PHASE", 2, C_GREY);
    gfx_text(8, 90, phase_screen[pi], 3, C_GREEN);
    gfx_text(8, GFX_H - 22, "X-Y", 2, C_GREEN_DIM);

    draw_net_status(GFX_W - 8, 8, 1);
    play_draw_stats();
    if (g_settings.hints) play_draw_hint_label();

    s_glow_valid = false;   /* a new setting starts without a ghost of the old one */
    play_draw_trace(phases[pi] + wobble(now_ms()), trace_color, false);
    gfx_flush();
}

/* One animation frame: only the trace region (and banner) are sent. */
static void play_frame(void)
{
    static uint32_t last_second = UINT32_MAX;
    const uint32_t now = now_ms();

    play_draw_trace(phases[encoder_index(ENC_PHASE)] + wobble(now), C_GREEN, true);
    gfx_flush_rect(CURVE_X, CURVE_Y, CURVE_W, CURVE_H);
    if (s_hint_shown >= 0) gfx_flush_rect(BANNER_X, BANNER_Y, BANNER_W, BANNER_H);

    const uint32_t sec = elapsed_ms() / 1000;
    if (sec != last_second) {
        last_second = sec;
        play_draw_stats();
        gfx_flush_rect(STATS_X, STATS_Y, STATS_W, STATS_H);
    }
}

static void play_enter(void)
{
    s_state = ST_PLAY;
    encoders_discard();                      /* the turn that started the round doesn't count */
    encoder_set_index(ENC_RATIO, START_RATIO_INDEX);
    encoder_set_index(ENC_PHASE, START_PHASE_INDEX);
    s_round_start = now_ms();
    s_hints_used = 0;
    s_hint_shown = -1;
    ESP_LOGI(TAG, "round started");
    leds_match(match_level());
    play_draw(C_GREEN);
    publish("active");
}

static void show_hint(void)
{
    if (s_hint_shown >= 0) return;            /* one at a time */
    const int idx = s_hints_used < NUM_HINTS ? s_hints_used : NUM_HINTS - 1;
    if (s_hints_used < NUM_HINTS) s_hints_used++;   /* repeats of the last hint are free */
    s_hint_shown = idx;
    s_hint_until = now_ms() + HINT_SHOW_MS;
    ESP_LOGI(TAG, "hint %d", idx + 1);
    play_draw(C_GREEN);

    char extra[24];
    snprintf(extra, sizeof(extra), "\"hints\":%d", s_hints_used);
    publish_extra("active", extra);
}

static bool at_target(void)
{
    return encoder_index(ENC_RATIO) == TARGET_RATIO_INDEX && encoder_index(ENC_PHASE) == TARGET_PHASE_INDEX;
}

/* ====================================================================== */
/*  Solved sequence (blocking, ~SOLVED_SCREEN_MS)                          */
/* ====================================================================== */

#define LOCK_X 150
#define LOCK_Y 40
#define LOCK_W 230
#define LOCK_H 214

static void solved_sequence(void)
{
    const uint32_t start = now_ms();
    const bool timed = s_round_start != 0;
    const uint32_t t_ms = elapsed_ms();
    const bool new_best = timed && g_settings.timer && (s_best_ms == 0 || t_ms < s_best_ms);
    ESP_LOGI(TAG, "SOLVED%s", timed ? "" : " (operator)");

    char extra[64];
    if (timed) {
        snprintf(extra, sizeof(extra), "\"timeMs\":%u,\"hints\":%d,\"best\":%s",
                 (unsigned)t_ms, s_hints_used, new_best ? "true" : "false");
    } else {
        snprintf(extra, sizeof(extra), "\"operator\":true");
    }
    publish_extra("solved", extra);
    if (new_best) {
        s_best_ms = t_ms;
        nvs_store_set_u32(NVS_NS, NVS_BEST, t_ms);
    }
    s_round_start = 0;   /* stop the clock */
    s_hint_shown = -1;

    /* 1. the trace locks: no wobble, it flashes bright, the knobs flash green */
    for (int i = 0; i < 3; i++) {
        leds_set(0, LED_LEVEL * 3 > 255 ? 255 : LED_LEVEL * 3, 40);
        play_draw(C_GREEN_HI); wait_ms(150);
        leds_set(0, 0, 0);
        play_draw(C_GREEN);    wait_ms(100);
    }
    leds_set(0, scale8(1.0f), scale8(0.2f));

    /* 2. padlock screen */
    gfx_clear(C_BLACK);
    gfx_graticule(0, 0, GFX_W, GFX_H, 40);
    gfx_fill_rect(0, 8, GFX_W, 30, C_BLACK);
    gfx_text_glow((GFX_W - gfx_text_width("SIGNAL MATCHED", 3)) / 2, 12, "SIGNAL MATCHED", 3, C_GREEN);
    draw_padlock(GFX_W / 2, 150, 1.0f, 0, 0, C_AMBER, C_LOCK_BODY);

    /* result line under the padlock */
    gfx_fill_rect(0, 298, GFX_W, 22, C_BLACK);
    if (timed && g_settings.timer) {
        char t_str[8], line[48];
        format_time(t_str, sizeof(t_str), t_ms);
        snprintf(line, sizeof(line), "TIME %s * HINTS %d%s", t_str, s_hints_used, new_best ? " * NEW BEST" : "");
        gfx_text_centered(301, line, 2, new_best ? C_AMBER : C_GREEN_MID);
    }
    gfx_flush();
    wait_ms(400);

    /* 3. shackle lifts (0.45 s) then swings open (0.6 s) */
    const uint32_t t_anim = now_ms();
    for (;;) {
        const float t = (now_ms() - t_anim) / 1000.0f;
        const float lift = 26.0f * fminf(1.0f, t / 0.45f);
        const float ts = fmaxf(0.0f, (t - 0.45f) / 0.6f);
        const float swing = (float)M_PI * fminf(1.0f, ts) * (2.0f - fminf(1.0f, ts));   /* ease-out */
        const bool open = t > 0.45f;

        gfx_set_clip(LOCK_X, LOCK_Y, LOCK_W, LOCK_H);
        gfx_fill_rect(LOCK_X, LOCK_Y, LOCK_W, LOCK_H, C_BLACK);
        gfx_graticule(0, 0, GFX_W, GFX_H, 40);   /* only the lock region is flushed */
        draw_padlock(GFX_W / 2, 150, 1.0f, lift, swing,
                     open ? C_GREEN : C_AMBER, open ? C_GREEN_DIM : C_LOCK_BODY);
        gfx_clear_clip();
        gfx_flush_rect(LOCK_X, LOCK_Y, LOCK_W, LOCK_H);
        if (ts >= 1.0f) break;
        wait_ms(5);
    }

    /* 4. "ACCESS GRANTED" blinks until the screen time is up */
    bool on = false;
    while (now_ms() - start < SOLVED_SCREEN_MS) {
        on = !on;
        gfx_fill_rect(0, 272, GFX_W, 26, C_BLACK);
        if (on) gfx_text_glow((GFX_W - gfx_text_width("ACCESS GRANTED", 3)) / 2, 274, "ACCESS GRANTED", 3, C_GREEN_HI);
        gfx_flush_rect(0, 272, GFX_W, 26);
        wait_ms(on ? 450 : 200);
    }

    s_locked = g_settings.require_enable;
    encoders_discard();
    title_enter();
}

/* ====================================================================== */
/*  Commands and main loop                                                */
/* ====================================================================== */

static void handle_cmd(puzzle_cmd_t c)
{
    switch (c) {
    case PUZZLE_CMD_RESET:
        s_locked = g_settings.require_enable;
        title_enter();
        break;
    case PUZZLE_CMD_ENABLE:
        s_locked = false;
        if (s_state == ST_TITLE) title_enter();
        break;
    case PUZZLE_CMD_DISABLE:
        s_locked = true;
        title_enter();
        break;
    case PUZZLE_CMD_SOLVE:
        if (s_state == ST_TITLE) {
            encoder_set_index(ENC_RATIO, TARGET_RATIO_INDEX);
            encoder_set_index(ENC_PHASE, TARGET_PHASE_INDEX);
        }
        s_round_start = 0;   /* operator override: not a timed solve */
        solved_sequence();
        break;
    case PUZZLE_CMD_SETTINGS:
        if (!g_settings.hints) s_hint_shown = -1;
        if (s_state == ST_TITLE) {
            s_locked = g_settings.require_enable;
            title_enter();
        } else {
            leds_match(match_level());
            play_draw(C_GREEN);
        }
        break;
    }
}

void game_post_cmd(puzzle_cmd_t cmd)
{
    if (s_cmd_q) xQueueSend(s_cmd_q, &cmd, 0);
}

void game_init(void)
{
    s_cmd_q = xQueueCreate(8, sizeof(puzzle_cmd_t));
    encoder_set_range(ENC_RATIO, NUM_RATIOS);
    encoder_set_range(ENC_PHASE, NUM_PHASES);
    s_locked = g_settings.require_enable;
    if (nvs_store_get_u32(NVS_NS, NVS_BEST, &s_best_ms)) {
        ESP_LOGI(TAG, "best time %u ms", (unsigned)s_best_ms);
    } else {
        s_best_ms = 0;
    }
}

/* One pass of the main loop; returns after a frame. */
static void game_step(void)
{
    puzzle_cmd_t c;
    while (xQueueReceive(s_cmd_q, &c, 0) == pdTRUE) {
        handle_cmd(c);
    }

    bool moved = false;
    const bool changed = encoders_poll(&moved);

    if (s_state == ST_TITLE) {
        const bool pressed = input_pressed();
        if ((moved || pressed) && !s_locked) {
            play_enter();
        } else {
            title_frame();
        }
        return;
    }

    /* ST_PLAY */
    if (changed) {
        leds_match(match_level());
        if (at_target()) {
            play_draw(C_GREEN);
            solved_sequence();
            return;
        }
        play_draw(C_GREEN);
        publish("active");
        return;
    }
    if (input_pressed() && g_settings.hints) {
        show_hint();
        return;
    }
    if (s_hint_shown >= 0 && (int32_t)(now_ms() - s_hint_until) >= 0) {
        s_hint_shown = -1;
        play_draw(C_GREEN);   /* take the banner down */
        return;
    }
    play_frame();
    wait_ms(5);
}

void game_task(void *arg)
{
    (void)arg;
    title_enter();
    for (;;) {
        game_step();
    }
}
