#include "display.h"
#include "esp_lcd_panel_io.h"
#include "driver/spi_master.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "display";

#define PIN_NUM_MOSI 35
#define PIN_NUM_CLK  36
#define PIN_NUM_CS   9
#define PIN_NUM_DC   10

#define LCD_PCLK_HZ  (20 * 1000 * 1000)
#define MAX_XFER     (TFT_WIDTH * 20 * 2 + 8)   /* largest single pixel transfer */

static esp_lcd_panel_io_handle_t io_handle = NULL;

/* tx_param is a polling transfer: it first waits for queued color transfers. */
static void lcd_cmd(uint8_t cmd) {
    esp_lcd_panel_io_tx_param(io_handle, cmd, NULL, 0);
}

/* tx_color is queued (DMA); the buffer must stay valid until the next lcd_cmd. */
static void lcd_data(const void *data, size_t len) {
    esp_lcd_panel_io_tx_color(io_handle, -1, data, len);
}

esp_err_t display_init(void) {
    spi_bus_config_t buscfg = {
        .mosi_io_num = PIN_NUM_MOSI,
        .miso_io_num = -1,
        .sclk_io_num = PIN_NUM_CLK,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = MAX_XFER,
    };
    ESP_ERROR_CHECK(spi_bus_initialize(SPI2_HOST, &buscfg, SPI_DMA_CH_AUTO));

    esp_lcd_panel_io_spi_config_t io_config = {
        .dc_gpio_num = PIN_NUM_DC,
        .cs_gpio_num = PIN_NUM_CS,
        .pclk_hz = LCD_PCLK_HZ,
        .lcd_cmd_bits = 8,
        .lcd_param_bits = 8,
        .spi_mode = 0,
        .trans_queue_depth = 10,
    };
    ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)SPI2_HOST, &io_config, &io_handle));

    /* Minimal HX8357D init */
    lcd_cmd(0x01); vTaskDelay(pdMS_TO_TICKS(120));               /* SWRESET */
    lcd_cmd(0x11); vTaskDelay(pdMS_TO_TICKS(120));               /* SLPOUT  */
    static const uint8_t colmod = 0x55; lcd_cmd(0x3A); lcd_data(&colmod, 1); /* 16-bit */
    static const uint8_t madctl = 0x28; lcd_cmd(0x36); lcd_data(&madctl, 1); /* landscape */
    lcd_cmd(0x29);                                               /* DISPON  */
    vTaskDelay(pdMS_TO_TICKS(20));

    ESP_LOGI(TAG, "HX8357D initialized");
    return ESP_OK;
}

void display_begin_window(int x0, int y0, int x1, int y1) {
    static uint8_t caset[4], paset[4];   /* static: sent by DMA after we return */
    lcd_cmd(0x2A);                        /* waits for all earlier transfers */
    caset[0] = x0 >> 8; caset[1] = x0 & 0xFF; caset[2] = x1 >> 8; caset[3] = x1 & 0xFF;
    lcd_data(caset, 4);
    lcd_cmd(0x2B);
    paset[0] = y0 >> 8; paset[1] = y0 & 0xFF; paset[2] = y1 >> 8; paset[3] = y1 & 0xFF;
    lcd_data(paset, 4);
    lcd_cmd(0x2C);                        /* RAMWR */
}

void display_write_pixels(const void *data, size_t len_bytes) {
    lcd_data(data, len_bytes);
}

esp_err_t display_fill_screen(uint16_t color) {
    static uint8_t buf[TFT_WIDTH * 2];
    for (int i = 0; i < TFT_WIDTH; i++) {
        buf[i * 2]     = color >> 8;
        buf[i * 2 + 1] = color & 0xFF;
    }
    for (int y = 0; y < TFT_HEIGHT; y++) {
        display_begin_window(0, y, TFT_WIDTH - 1, y);
        display_write_pixels(buf, sizeof(buf));
    }
    return ESP_OK;
}

esp_err_t display_set_madctl(uint8_t madctl) {
    static uint8_t m;
    m = madctl;
    lcd_cmd(0x36);
    lcd_data(&m, 1);
    return ESP_OK;
}
