#include "gfx.h"

#include <stdlib.h>
#include <string.h>

extern const uint8_t font5x7[95][7];

static uint8_t fb[GFX_W * GFX_H / 2];            /* two pixels per byte, high nibble = even x */
static uint16_t palette[GFX_COLORS];             /* stored byte-swapped (MSB first on the wire) */
#define BAND_PIXELS (GFX_W * 20)
static uint16_t band[BAND_PIXELS] __attribute__((aligned(4)));   /* DMA source */

#define RGB565(r, g, b) (uint16_t)((((r) & 0xF8) << 8) | (((g) & 0xFC) << 3) | ((b) >> 3))

void gfx_init_palette(void)
{
    static const uint16_t pal[GFX_COLORS] = {
        [C_BLACK]     = RGB565(0, 0, 0),
        [C_GRID_DIM]  = RGB565(0, 48, 24),
        [C_GRID]      = RGB565(0, 80, 40),
        [C_GREEN_DIM] = RGB565(0, 90, 30),
        [C_GREEN_MID] = RGB565(20, 170, 60),
        [C_GREEN]     = RGB565(40, 255, 90),
        [C_GREEN_HI]  = RGB565(190, 255, 200),
        [C_AMBER]     = RGB565(255, 176, 0),
        [C_AMBER_DIM] = RGB565(120, 80, 0),
        [C_RED]       = RGB565(255, 40, 40),
        [C_RED_DIM]   = RGB565(110, 10, 10),
        [C_WHITE]     = RGB565(255, 255, 255),
        [C_GREY]      = RGB565(110, 120, 115),
        [C_CYAN]      = RGB565(0, 220, 255),
        [C_SHADOW]    = RGB565(0, 70, 25),
        [C_LOCK_BODY] = RGB565(60, 45, 0),
    };
    for (int i = 0; i < GFX_COLORS; i++) {
        palette[i] = (uint16_t)((pal[i] >> 8) | (pal[i] << 8));
    }
}

/* ---------- clipping ---------- */

static int clip_x0 = 0, clip_y0 = 0, clip_x1 = GFX_W, clip_y1 = GFX_H;   /* x1/y1 exclusive */

void gfx_set_clip(int x, int y, int w, int h)
{
    clip_x0 = x < 0 ? 0 : x;
    clip_y0 = y < 0 ? 0 : y;
    clip_x1 = x + w > GFX_W ? GFX_W : x + w;
    clip_y1 = y + h > GFX_H ? GFX_H : y + h;
}

void gfx_clear_clip(void)
{
    clip_x0 = 0; clip_y0 = 0; clip_x1 = GFX_W; clip_y1 = GFX_H;
}

/* ---------- primitives ---------- */

void gfx_pixel(int x, int y, uint8_t c)
{
    if (x < clip_x0 || x >= clip_x1 || y < clip_y0 || y >= clip_y1) return;
    uint8_t *p = &fb[(y * GFX_W + x) >> 1];
    if (x & 1) *p = (uint8_t)((*p & 0xF0) | (c & 0x0F));
    else       *p = (uint8_t)((*p & 0x0F) | (c << 4));
}

void gfx_clear(uint8_t c)
{
    memset(fb, (c << 4) | c, sizeof(fb));   /* ignores the clip rectangle */
}

void gfx_fill_rect(int x, int y, int w, int h, uint8_t c)
{
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > GFX_W) w = GFX_W - x;
    if (y + h > GFX_H) h = GFX_H - y;
    for (int j = y; j < y + h; j++)
        for (int i = x; i < x + w; i++)
            gfx_pixel(i, j, c);
}

void gfx_rect(int x, int y, int w, int h, uint8_t c)
{
    gfx_fill_rect(x, y, w, 1, c);
    gfx_fill_rect(x, y + h - 1, w, 1, c);
    gfx_fill_rect(x, y, 1, h, c);
    gfx_fill_rect(x + w - 1, y, 1, h, c);
}

void gfx_line(int x0, int y0, int x1, int y1, uint8_t c)
{
    int dx = abs(x1 - x0), sx = x0 < x1 ? 1 : -1;
    int dy = -abs(y1 - y0), sy = y0 < y1 ? 1 : -1;
    int err = dx + dy;
    for (;;) {
        gfx_pixel(x0, y0, c);
        if (x0 == x1 && y0 == y1) break;
        int e2 = 2 * err;
        if (e2 >= dy) { err += dy; x0 += sx; }
        if (e2 <= dx) { err += dx; y0 += sy; }
    }
}

void gfx_line_thick(int x0, int y0, int x1, int y1, uint8_t c)
{
    gfx_line(x0, y0, x1, y1, c);
    gfx_line(x0 + 1, y0, x1 + 1, y1, c);
    gfx_line(x0, y0 + 1, x1, y1 + 1, c);
}

void gfx_fill_circle(int cx, int cy, int r, uint8_t c)
{
    for (int dy = -r; dy <= r; dy++)
        for (int dx = -r; dx <= r; dx++)
            if (dx * dx + dy * dy <= r * r + r)
                gfx_pixel(cx + dx, cy + dy, c);
}

void gfx_circle(int cx, int cy, int r, uint8_t c)
{
    int x = r, y = 0, err = 1 - r;
    while (x >= y) {
        gfx_pixel(cx + x, cy + y, c); gfx_pixel(cx - x, cy + y, c);
        gfx_pixel(cx + x, cy - y, c); gfx_pixel(cx - x, cy - y, c);
        gfx_pixel(cx + y, cy + x, c); gfx_pixel(cx - y, cy + x, c);
        gfx_pixel(cx + y, cy - x, c); gfx_pixel(cx - y, cy - x, c);
        y++;
        if (err < 0) err += 2 * y + 1;
        else { x--; err += 2 * (y - x) + 1; }
    }
}

void gfx_graticule(int x, int y, int w, int h, int div)
{
    const int cx = x + w / 2, cy = y + h / 2;
    /* dotted division lines, measured outward from the centre */
    for (int gx = cx % div; gx < w + x; gx += div)
        if (gx >= x)
            for (int j = y; j < y + h; j += 4) gfx_pixel(gx, j, C_GRID_DIM);
    for (int gy = cy % div; gy < h + y; gy += div)
        if (gy >= y)
            for (int i = x; i < x + w; i += 4) gfx_pixel(i, gy, C_GRID_DIM);
    /* centre axes with minor ticks */
    gfx_fill_rect(x, cy, w, 1, C_GRID);
    gfx_fill_rect(cx, y, 1, h, C_GRID);
    for (int i = cx % (div / 5); i < x + w; i += div / 5)
        if (i >= x) gfx_fill_rect(i, cy - 2, 1, 5, C_GRID);
    for (int j = cy % (div / 5); j < y + h; j += div / 5)
        if (j >= y) gfx_fill_rect(cx - 2, j, 5, 1, C_GRID);
}

/* ---------- text ---------- */

int gfx_text_width(const char *s, int scale)
{
    int n = (int)strlen(s);
    return n ? (n * 6 - 1) * scale : 0;
}

void gfx_text(int x, int y, const char *s, int scale, uint8_t c)
{
    for (; *s; s++, x += 6 * scale) {
        unsigned ch = (unsigned char)*s;
        if (ch < 32 || ch > 126) ch = '?';
        const uint8_t *g = font5x7[ch - 32];
        for (int row = 0; row < 7; row++)
            for (int col = 0; col < 5; col++)
                if (g[row] & (0x10 >> col))
                    gfx_fill_rect(x + col * scale, y + row * scale, scale, scale, c);
    }
}

void gfx_text_centered(int y, const char *s, int scale, uint8_t c)
{
    gfx_text((GFX_W - gfx_text_width(s, scale)) / 2, y, s, scale, c);
}

void gfx_text_glow(int x, int y, const char *s, int scale, uint8_t c)
{
    int d = scale > 2 ? scale / 2 : 1;
    gfx_text(x + d, y + d, s, scale, C_SHADOW);
    gfx_text(x, y, s, scale, c);
}

/* ---------- flush ---------- */

void gfx_flush_rect(int x, int y, int w, int h)
{
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > GFX_W) w = GFX_W - x;
    if (y + h > GFX_H) h = GFX_H - y;
    if (w <= 0 || h <= 0) return;

    const int rows_per_band = BAND_PIXELS / w;
    for (int y0 = y; y0 < y + h; y0 += rows_per_band) {
        int rows = y + h - y0;
        if (rows > rows_per_band) rows = rows_per_band;

        /* waits for the previous band's DMA, so `band` is free to refill */
        display_begin_window(x, y0, x + w - 1, y0 + rows - 1);

        uint16_t *out = band;
        for (int j = y0; j < y0 + rows; j++) {
            const uint8_t *row = &fb[(j * GFX_W) >> 1];
            for (int i = x; i < x + w; i++) {
                uint8_t b = row[i >> 1];
                *out++ = palette[(i & 1) ? (b & 0x0F) : (b >> 4)];
            }
        }
        display_write_pixels(band, (size_t)rows * w * 2);
    }
}

void gfx_flush(void)
{
    gfx_flush_rect(0, 0, GFX_W, GFX_H);
}
