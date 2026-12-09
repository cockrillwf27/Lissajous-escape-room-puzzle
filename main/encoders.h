#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "driver/i2c_master.h"

/*
 * Two Adafruit STEMMA QT rotary encoders (Seesaw) on the STEMMA QT port.
 * Each encoder steps an index through 0..count-1 and wraps around at the ends.
 */
typedef enum { ENC_RATIO = 0, ENC_PHASE = 1, ENC_COUNT } enc_id_t;

void encoders_init(void);

/* Read both encoders. Returns true if either index changed.
 * *moved is set if any rotation at all was seen (even less than one detent). */
bool encoders_poll(bool *moved);

int  encoder_index(enc_id_t id);
void encoder_set_range(enc_id_t id, int count);
void encoder_set_index(enc_id_t id, int index);

/* Throw away pending rotation (in the Seesaw and in the accumulators). */
void encoders_discard(void);

/* True while the encoder's push button is pressed. */
bool encoder_button_pressed(enc_id_t id);

/* The knob's NeoPixel. Writes only when the colour changes. */
void encoder_set_led(enc_id_t id, uint8_t r, uint8_t g, uint8_t b);
void encoders_set_leds(uint8_t r, uint8_t g, uint8_t b);

/* The shared STEMMA QT I2C bus, for any other I2C device added later. */
i2c_master_bus_handle_t encoders_i2c_bus(void);
