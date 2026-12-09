#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "display.h"

/*
 * 4-bit indexed off-screen canvas (480x320, 75 KB) with a 16-entry RGB565 palette.
 * Draw with the gfx_* calls, then gfx_flush() / gfx_flush_rect() to send pixels
 * to the panel. Only the flushed area changes on screen, so animations redraw and
 * flush just the region that moves.
 */

#define GFX_W TFT_WIDTH
#define GFX_H TFT_HEIGHT

/* Palette slots ("oscilloscope" theme). */
enum {
    C_BLACK = 0,
    C_GRID_DIM,     /* graticule dots */
    C_GRID,         /* graticule axes */
    C_GREEN_DIM,
    C_GREEN_MID,
    C_GREEN,        /* main trace */
    C_GREEN_HI,     /* bright trace / highlights */
    C_AMBER,
    C_AMBER_DIM,
    C_RED,
    C_RED_DIM,
    C_WHITE,
    C_GREY,
    C_CYAN,
    C_SHADOW,       /* text shadow / glow */
    C_LOCK_BODY,
    GFX_COLORS
};

void gfx_init_palette(void);

/* Drawing (except gfx_clear) only touches pixels inside the clip rectangle. */
void gfx_set_clip(int x, int y, int w, int h);
void gfx_clear_clip(void);

void gfx_clear(uint8_t c);
void gfx_pixel(int x, int y, uint8_t c);
void gfx_fill_rect(int x, int y, int w, int h, uint8_t c);
void gfx_rect(int x, int y, int w, int h, uint8_t c);
void gfx_line(int x0, int y0, int x1, int y1, uint8_t c);
void gfx_line_thick(int x0, int y0, int x1, int y1, uint8_t c);   /* 2 px wide */
void gfx_fill_circle(int cx, int cy, int r, uint8_t c);
void gfx_circle(int cx, int cy, int r, uint8_t c);

/* Oscilloscope graticule over a region: dotted divisions every `div` px, solid
 * centre axes with ticks. */
void gfx_graticule(int x, int y, int w, int h, int div);

/* Text: 5x7 font, uppercase, '~' = pi, '*' = centred dot. Advance is 6*scale. */
int  gfx_text_width(const char *s, int scale);
void gfx_text(int x, int y, const char *s, int scale, uint8_t c);
void gfx_text_centered(int y, const char *s, int scale, uint8_t c);
/* Text with a 1-step drop shadow in C_SHADOW for a glow effect. */
void gfx_text_glow(int x, int y, const char *s, int scale, uint8_t c);

void gfx_flush(void);
void gfx_flush_rect(int x, int y, int w, int h);
