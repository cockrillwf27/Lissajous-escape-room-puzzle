/*
 * Phase Lock - escape-room puzzle.
 * The player turns two knobs to change the frequency ratio and phase of an X-Y
 * (Lissajous) display. The lock opens at TARGET_RATIO / TARGET_PHASE.
 *
 *   TITLE  --any knob turn (when not locked)-->  PLAY  --target reached-->  SOLVED
 *     ^                                                                       |
 *     +------------------------ after SOLVED_SCREEN_MS ----------------------+
 */
#include "game.h"
#include "app_config.h"
#include "encoders.h"
#include "gfx.h"
#include "mqtt_app.h"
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

/* ---------- state ---------- */
typedef enum { ST_TITLE, ST_PLAY } game_state_t;

static game_state_t s_state;
static bool s_locked;                 /* title screen waits for an MQTT "enable" */
static QueueHandle_t s_cmd_q;

static uint32_t now_ms(void) { return (uint32_t)(esp_timer_get_time() / 1000); }

static void wait_ms(uint32_t ms) { vTaskDelay(pdMS_TO_TICKS(ms) ? pdMS_TO_TICKS(ms) : 1); }

/* ====================================================================== */
/*  Drawing helpers                                                       */
/* ====================================================================== */

static void draw_lissajous(const ratio_t *r, float phase, uint8_t color)
{
    const int cx = GFX_W / 2, cy = GFX_H / 2;
    const float amp = (float)(GFX_H / 2 - 12);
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

static void publish(const char *state)
{
    const ratio_t *r = &ratios[encoder_index(ENC_RATIO)];
    mqtt_app_publish_status(state, r->a, r->b, phase_json[encoder_index(ENC_PHASE)]);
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
    gfx_text(8, FOOTER_Y + 16, "EE-419 * ESP32-S3", 2, C_GREEN_DIM);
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
}

static void title_enter(void)
{
    s_state = ST_TITLE;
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
    wait_ms(10);
}

/* ====================================================================== */
/*  Puzzle screen                                                         */
/* ====================================================================== */

static void play_draw(uint8_t trace_color)
{
    const int ri = encoder_index(ENC_RATIO), pi = encoder_index(ENC_PHASE);
    const ratio_t *r = &ratios[ri];
    char buf[8];

    gfx_clear(C_BLACK);
    gfx_graticule(0, 0, GFX_W, GFX_H, 40);
    draw_lissajous(r, phases[pi], trace_color);

    gfx_text(8, 8, "RATIO", 2, C_GREY);
    snprintf(buf, sizeof(buf), "%d:%d", r->a, r->b);
    gfx_text(8, 28, buf, 3, C_GREEN);
    gfx_text(8, 70, "PHASE", 2, C_GREY);
    gfx_text(8, 90, phase_screen[pi], 3, C_GREEN);

    gfx_text(8, GFX_H - 22, "X-Y", 2, C_GREEN_DIM);
    draw_net_status(GFX_W - 8, 8, 1);
    gfx_flush();
}

static void play_enter(void)
{
    s_state = ST_PLAY;
    encoders_discard();                      /* the turn that started the round doesn't count */
    encoder_set_index(ENC_RATIO, START_RATIO_INDEX);
    encoder_set_index(ENC_PHASE, START_PHASE_INDEX);
    ESP_LOGI(TAG, "round started");
    play_draw(C_GREEN);
    publish("active");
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
    ESP_LOGI(TAG, "SOLVED");
    publish("solved");

    /* 1. the matched trace flashes */
    for (int i = 0; i < 3; i++) {
        play_draw(C_GREEN_HI); wait_ms(150);
        play_draw(C_GREEN);    wait_ms(100);
    }

    /* 2. padlock screen */
    gfx_clear(C_BLACK);
    gfx_graticule(0, 0, GFX_W, GFX_H, 40);
    gfx_fill_rect(0, 8, GFX_W, 30, C_BLACK);
    gfx_text_glow((GFX_W - gfx_text_width("SIGNAL MATCHED", 3)) / 2, 12, "SIGNAL MATCHED", 3, C_GREEN);
    draw_padlock(GFX_W / 2, 150, 1.0f, 0, 0, C_AMBER, C_LOCK_BODY);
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

        gfx_fill_rect(LOCK_X, LOCK_Y, LOCK_W, LOCK_H, C_BLACK);
        gfx_graticule(0, 0, GFX_W, GFX_H, 40);   /* only the lock region is flushed */
        draw_padlock(GFX_W / 2, 150, 1.0f, lift, swing,
                     open ? C_GREEN : C_AMBER, open ? C_GREEN_DIM : C_LOCK_BODY);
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

    s_locked = PUZZLE_REQUIRE_ENABLE;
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
        s_locked = PUZZLE_REQUIRE_ENABLE;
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
        solved_sequence();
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
    s_locked = PUZZLE_REQUIRE_ENABLE;
}

/* One pass of the main loop; returns after a frame or a short wait. */
static void game_step(void)
{
    puzzle_cmd_t c;
    while (xQueueReceive(s_cmd_q, &c, 0) == pdTRUE) {
        handle_cmd(c);
    }

    bool moved = false;
    const bool changed = encoders_poll(&moved);

    if (s_state == ST_TITLE) {
        if (moved && !s_locked) {
            play_enter();
        } else {
            title_frame();
        }
        return;
    }

    /* ST_PLAY */
    if (changed) {
        if (at_target()) {
            play_draw(C_GREEN);
            solved_sequence();
        } else {
            play_draw(C_GREEN);
            publish("active");
        }
    } else {
        wait_ms(20);
    }
}

void game_task(void *arg)
{
    (void)arg;
    title_enter();
    for (;;) {
        game_step();
    }
}
