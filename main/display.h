#pragma once

#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#define TFT_WIDTH  480
#define TFT_HEIGHT 320

/* Low-level HX8357D driver (SPI through esp_lcd panel IO). */
esp_err_t display_init(void);
esp_err_t display_fill_screen(uint16_t color);
esp_err_t display_set_madctl(uint8_t madctl);

/*
 * Start a RAM write into the rectangle (x0,y0)-(x1,y1), inclusive.
 * Blocks until every earlier transfer has finished, so a buffer passed to
 * display_write_pixels() before this call may be reused afterwards.
 */
void display_begin_window(int x0, int y0, int x1, int y1);

/* Queue RGB565 pixel data (MSB first) for the current window. Returns at once;
 * the buffer must stay untouched until the next display_begin_window(). */
void display_write_pixels(const void *data, size_t len_bytes);
