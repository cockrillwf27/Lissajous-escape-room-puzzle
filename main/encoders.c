/*
 * Seesaw notes:
 *  - GPIO 7 powers the STEMMA QT port and must be driven high before I2C is used.
 *  - Rotation is read from the encoder Delta register (base 0x11, reg 0x40): the
 *    counts since the last read, cleared on read. The Position register is unused.
 *  - Every read is: write the 2-byte register address, wait, then read. The chip
 *    needs time to prepare the reply (same as Adafruit's own library).
 */
#include "encoders.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/i2c_master.h"
#include "driver/gpio.h"
#include "esp_rom_sys.h"
#include "esp_log.h"

static const char *TAG = "encoders";

#define I2C_SDA_PIN          3
#define I2C_SCL_PIN          4
#define STEMMA_POWER_PIN     7
#define I2C_PORT             I2C_NUM_0
#define I2C_FREQ_HZ          100000
#define I2C_TIMEOUT_MS       100

#define SEESAW_GPIO_BASE        0x01
#define SEESAW_GPIO_DIRCLR_BULK 0x03
#define SEESAW_GPIO_BULK        0x04
#define SEESAW_GPIO_BULK_SET    0x05
#define SEESAW_GPIO_PULLENSET   0x0B
#define SEESAW_NEOPIXEL_BASE    0x0E
#define SEESAW_NEOPIXEL_PIN     0x01
#define SEESAW_NEOPIXEL_SPEED   0x02
#define SEESAW_NEOPIXEL_BUF_LEN 0x03
#define SEESAW_NEOPIXEL_BUF     0x04
#define SEESAW_NEOPIXEL_SHOW    0x05
#define ENCODER_PIXEL_PIN       6     /* the breakout's NeoPixel is on Seesaw pin 6 */
#define SEESAW_ENCODER_BASE     0x11
#define SEESAW_ENCODER_DELTA    0x40
#define SEESAW_BUTTON_PIN       24
#define SEESAW_READ_DELAY_US    500   /* gap between register write and data read */

#define DETENT_COUNTS    2            /* delta counts per index step (2 clicks) */
#define MAX_VALID_DELTA  64           /* larger values are treated as a bad read */

typedef struct {
    const char *name;
    uint8_t addr;
    i2c_master_dev_handle_t dev;
    int32_t accum;
    int index;
    int count;
    bool faulted;
    uint32_t led;          /* last colour sent, 0xRRGGBB (0xFFFFFFFF = unknown) */
} encoder_t;

static encoder_t enc[ENC_COUNT] = {
    [ENC_RATIO] = {.name = "ratio", .addr = 0x36, .count = 1, .led = 0xFFFFFFFF},
    [ENC_PHASE] = {.name = "phase", .addr = 0x37, .count = 1, .led = 0xFFFFFFFF},
};

static i2c_master_bus_handle_t i2c_bus;

/* ---------- Seesaw I2C ---------- */

static esp_err_t seesaw_read(encoder_t *e, uint8_t base, uint8_t reg, uint8_t *buf, size_t len)
{
    const uint8_t cmd[2] = {base, reg};
    esp_err_t err = i2c_master_transmit(e->dev, cmd, sizeof(cmd), I2C_TIMEOUT_MS);
    if (err != ESP_OK) return err;
    esp_rom_delay_us(SEESAW_READ_DELAY_US);
    return i2c_master_receive(e->dev, buf, len, I2C_TIMEOUT_MS);
}

static esp_err_t seesaw_write32(encoder_t *e, uint8_t base, uint8_t reg, uint32_t v)
{
    const uint8_t buf[6] = {base, reg, (uint8_t)(v >> 24), (uint8_t)(v >> 16), (uint8_t)(v >> 8), (uint8_t)v};
    return i2c_master_transmit(e->dev, buf, sizeof(buf), I2C_TIMEOUT_MS);
}

static esp_err_t seesaw_write(encoder_t *e, const uint8_t *buf, size_t len)
{
    esp_err_t err = i2c_master_transmit(e->dev, buf, len, I2C_TIMEOUT_MS);
    esp_rom_delay_us(100);   /* give the Seesaw time to act before the next command */
    return err;
}

static void note_result(encoder_t *e, esp_err_t err)
{
    if (err != ESP_OK && !e->faulted) {
        ESP_LOGE(TAG, "%s encoder (0x%02X) read failed: %s", e->name, e->addr, esp_err_to_name(err));
        e->faulted = true;
    } else if (err == ESP_OK && e->faulted) {
        ESP_LOGI(TAG, "%s encoder (0x%02X) recovered", e->name, e->addr);
        e->faulted = false;
    }
}

/* Read and clear the Delta register. Returns 0 on error or an implausible value. */
static int32_t read_delta(encoder_t *e)
{
    uint8_t b[4] = {0};
    esp_err_t err = seesaw_read(e, SEESAW_ENCODER_BASE, SEESAW_ENCODER_DELTA, b, sizeof(b));
    note_result(e, err);
    if (err != ESP_OK) return 0;

    int32_t d = (int32_t)(((uint32_t)b[0] << 24) | ((uint32_t)b[1] << 16) | ((uint32_t)b[2] << 8) | b[3]);
    return (d > MAX_VALID_DELTA || d < -MAX_VALID_DELTA) ? 0 : d;
}

/* ---------- public API ---------- */

static void add_device(encoder_t *e)
{
    const i2c_device_config_t cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = e->addr,
        .scl_speed_hz = I2C_FREQ_HZ,
    };
    ESP_ERROR_CHECK(i2c_master_bus_add_device(i2c_bus, &cfg, &e->dev));

    /* push button on Seesaw pin 24: input with pull-up (pressed = low) */
    const uint32_t mask = 1UL << SEESAW_BUTTON_PIN;
    seesaw_write32(e, SEESAW_GPIO_BASE, SEESAW_GPIO_DIRCLR_BULK, mask);
    seesaw_write32(e, SEESAW_GPIO_BASE, SEESAW_GPIO_PULLENSET, mask);
    seesaw_write32(e, SEESAW_GPIO_BASE, SEESAW_GPIO_BULK_SET, mask);

    /* NeoPixel: 800 kHz, one pixel (3 bytes GRB), on pin 6 */
    const uint8_t speed[] = {SEESAW_NEOPIXEL_BASE, SEESAW_NEOPIXEL_SPEED, 1};
    const uint8_t length[] = {SEESAW_NEOPIXEL_BASE, SEESAW_NEOPIXEL_BUF_LEN, 0, 3};
    const uint8_t pin[] = {SEESAW_NEOPIXEL_BASE, SEESAW_NEOPIXEL_PIN, ENCODER_PIXEL_PIN};
    seesaw_write(e, speed, sizeof(speed));
    seesaw_write(e, length, sizeof(length));
    seesaw_write(e, pin, sizeof(pin));

    (void)read_delta(e);   /* discard counts from power-up */
}

void encoders_init(void)
{
    const gpio_config_t io = {
        .pin_bit_mask = 1ULL << STEMMA_POWER_PIN,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&io));
    ESP_ERROR_CHECK(gpio_set_level(STEMMA_POWER_PIN, 1));
    vTaskDelay(pdMS_TO_TICKS(200));   /* let the encoders boot */

    const i2c_master_bus_config_t bus_cfg = {
        .i2c_port = I2C_PORT,
        .sda_io_num = I2C_SDA_PIN,
        .scl_io_num = I2C_SCL_PIN,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    ESP_ERROR_CHECK(i2c_new_master_bus(&bus_cfg, &i2c_bus));

    for (int i = 0; i < ENC_COUNT; i++) add_device(&enc[i]);
}

bool encoders_poll(bool *moved)
{
    bool changed = false;
    if (moved) *moved = false;

    for (int i = 0; i < ENC_COUNT; i++) {
        encoder_t *e = &enc[i];
        int32_t d = read_delta(e);
        if (d == 0) continue;
        if (moved) *moved = true;

        e->accum += d;
        int32_t steps = e->accum / DETENT_COUNTS;   /* truncates toward zero */
        if (steps == 0) continue;
        e->accum -= steps * DETENT_COUNTS;

        /* wrap around at both ends */
        const int target = (int)(((e->index + steps) % e->count + e->count) % e->count);
        if (target != e->index) {
            e->index = target;
            changed = true;
        }
    }
    return changed;
}

int encoder_index(enc_id_t id) { return enc[id].index; }

void encoder_set_range(enc_id_t id, int count) { enc[id].count = count > 0 ? count : 1; }

void encoder_set_index(enc_id_t id, int index)
{
    encoder_t *e = &enc[id];
    if (index < 0) index = 0;
    if (index > e->count - 1) index = e->count - 1;
    e->index = index;
    e->accum = 0;
}

void encoders_discard(void)
{
    for (int i = 0; i < ENC_COUNT; i++) {
        (void)read_delta(&enc[i]);
        enc[i].accum = 0;
    }
}

bool encoder_button_pressed(enc_id_t id)
{
    uint8_t b[4];
    encoder_t *e = &enc[id];
    if (seesaw_read(e, SEESAW_GPIO_BASE, SEESAW_GPIO_BULK, b, sizeof(b)) != ESP_OK) return false;
    uint32_t v = ((uint32_t)b[0] << 24) | ((uint32_t)b[1] << 16) | ((uint32_t)b[2] << 8) | b[3];
    return (v & (1UL << SEESAW_BUTTON_PIN)) == 0;
}

void encoder_set_led(enc_id_t id, uint8_t r, uint8_t g, uint8_t b)
{
    encoder_t *e = &enc[id];
    const uint32_t rgb = ((uint32_t)r << 16) | ((uint32_t)g << 8) | b;
    if (rgb == e->led) return;   /* unchanged: no I2C traffic */

    const uint8_t buf[] = {SEESAW_NEOPIXEL_BASE, SEESAW_NEOPIXEL_BUF, 0, 0, g, r, b};   /* offset 0, GRB */
    const uint8_t show[] = {SEESAW_NEOPIXEL_BASE, SEESAW_NEOPIXEL_SHOW};
    if (seesaw_write(e, buf, sizeof(buf)) == ESP_OK && seesaw_write(e, show, sizeof(show)) == ESP_OK) {
        e->led = rgb;
    }
}

void encoders_set_leds(uint8_t r, uint8_t g, uint8_t b)
{
    encoder_set_led(ENC_RATIO, r, g, b);
    encoder_set_led(ENC_PHASE, r, g, b);
}

i2c_master_bus_handle_t encoders_i2c_bus(void)
{
    return i2c_bus;
}
