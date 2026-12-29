/*
 * Copyright (c) 2026 The ZMK Contributors
 * SPDX-License-Identifier: MIT
 *
 * Effect rendering, free of Zephyr dependencies so it can be tested on a PC
 * (see tests/rgb).
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

/*
 * Each half has an LED under all 21 keys, but only 7 addresses: a column of
 * keys, with its thumb key if it has one, shares one address and one color.
 * The last address seems to light nothing. "LED n" below means address n.
 */
#define CORNE_RGB_LEDS 7
#define CORNE_RGB_KEYS_PER_LED 3 // on average
#define CORNE_RGB_FPS 30

enum corne_rgb_effect {
    CORNE_RGB_LAYERS_ONLY, // dark until a layer is active
    CORNE_RGB_REACTIVE,
    CORNE_RGB_GRADIENT,
    CORNE_RGB_STARLIGHT,
    CORNE_RGB_SOLID,
    CORNE_RGB_BREATHE,
    CORNE_RGB_SPECTRUM,
    CORNE_RGB_SWIRL,
    CORNE_RGB_EFFECT_COUNT,
};

struct corne_rgb_color {
    uint8_t r, g, b;
};

struct corne_rgb_params {
    uint16_t hue;     // 0-359
    uint16_t hue_ref; // hue at which the built-in palettes are unshifted
    uint8_t sat;      // 0-100
    uint8_t brt;      // 0-100
    uint8_t speed;    // 1-5
    uint8_t effect;
    uint8_t layer;
    uint16_t max_ma; // current budget for the whole strip
};

struct corne_rgb_frame {
    uint32_t tick;
    uint32_t rng;
    uint16_t x[CORNE_RGB_LEDS]; // horizontal position, 100 units per key
    uint8_t heat[CORNE_RGB_LEDS];
    uint8_t layer_mix;
    uint8_t layer_shown;
    struct {
        uint16_t phase;
        uint8_t speed;
        uint8_t color;
    } star[CORNE_RGB_LEDS];
};

/* The LED that lights the key at this keymap position, or -1 if it has none. */
int corne_rgb_key_led(uint32_t position);

/* Advance one frame. Bit n of `hits` is set if a key lit by LED n was just pressed. */
void corne_rgb_render(struct corne_rgb_frame *f, const struct corne_rgb_params *p, uint32_t hits,
                      struct corne_rgb_color out[CORNE_RGB_LEDS]);
