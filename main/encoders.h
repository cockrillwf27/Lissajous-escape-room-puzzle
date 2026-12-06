#pragma once

#include <stdbool.h>
#include <stdint.h>

/*
 * Two Adafruit STEMMA QT rotary encoders (Seesaw) on the STEMMA QT port.
 * Each encoder steps an index through 0..count-1 and stops at both ends.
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
