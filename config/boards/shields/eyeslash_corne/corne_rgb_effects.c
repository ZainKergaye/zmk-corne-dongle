/*
 * Copyright (c) 2026 The ZMK Contributors
 * SPDX-License-Identifier: MIT
 */

#include "corne_rgb_effects.h"

/*
 * Palette for bright rooms: fully saturated, since pale colors wash out in
 * daylight. Reactive flares blue; gradient and starlight stay between aqua and
 * purple.
 */
#define HUE_AMBIENT_FROM 165
#define HUE_AMBIENT_SPAN 125
#define HUE_REACTIVE 205

static const uint16_t star_hues[] = {170, 205, 285};

/* Layers 1, 2, 3, ...: blue, pink, green, red. Layer 0 shows the effect. */
static const uint16_t layer_hues[] = {205, 330, 105, 0};

/* The LED under each key, in keymap order. Both halves count from the middle outward. */
// clang-format off
static const int8_t key_leds[] = {
    5, 4, 3, 2, 1, 0,     -1,      0, 1, 2, 3, 4, 5,
    5, 4, 3, 2, 1, 0, -1, -1, -1,  0, 1, 2, 3, 4, 5,
    5, 4, 3, 2, 1, 0, -1, -1,      0, 1, 2, 3, 4, 5,
             2, 1, 0,              0, 1, 2,
};
// clang-format on

#define COUNT(a) (sizeof(a) / sizeof((a)[0]))

/* Datasheet current of a WS2812-class color channel at full duty, for every LED on an address. */
#define CHANNEL_MA (12 * CORNE_RGB_KEYS_PER_LED)

int corne_rgb_key_led(uint32_t position) {
    return position < COUNT(key_leds) ? key_leds[position] : -1;
}

static struct corne_rgb_color hsv(uint32_t hue, uint8_t sat, uint8_t level) {
    hue %= 360;
    uint8_t low = level * (100 - sat) / 100;
    uint8_t span = level - low;
    uint8_t rise = low + span * (hue % 60) / 60;
    uint8_t fall = low + span * (60 - hue % 60) / 60;

    switch (hue / 60) {
    case 0:
        return (struct corne_rgb_color){level, rise, low};
    case 1:
        return (struct corne_rgb_color){fall, level, low};
    case 2:
        return (struct corne_rgb_color){low, level, rise};
    case 3:
        return (struct corne_rgb_color){low, fall, level};
    case 4:
        return (struct corne_rgb_color){rise, low, level};
    default:
        return (struct corne_rgb_color){level, low, fall};
    }
}

static uint8_t lerp(uint8_t a, uint8_t b, uint8_t t) { return a + ((int)b - a) * t / 255; }

static struct corne_rgb_color blend(struct corne_rgb_color a, struct corne_rgb_color b, uint8_t t) {
    return (struct corne_rgb_color){lerp(a.r, b.r, t), lerp(a.g, b.g, t), lerp(a.b, b.b, t)};
}

/* Triangle wave: phase 0-1023 to 0-255-0. */
static uint8_t triangle(uint32_t phase) {
    phase %= 1024;
    return (phase < 512 ? phase : 1023 - phase) / 2;
}

static uint32_t rng_next(struct corne_rgb_frame *f) {
    f->rng = f->rng * 1664525 + 1013904223;
    return f->rng >> 16;
}

static struct corne_rgb_color starlight(struct corne_rgb_frame *f, int i, uint16_t shift,
                                        const struct corne_rgb_params *p) {
    if (f->star[i].speed == 0) {
        // First frame: scatter the stars so they don't all start together.
        f->star[i].phase = rng_next(f) % 1024;
        f->star[i].speed = 2 + rng_next(f) % 5;
        f->star[i].color = rng_next(f) % COUNT(star_hues);
    }

    f->star[i].phase += f->star[i].speed * p->speed;
    if (f->star[i].phase >= 1024) {
        // Fully faded out, so the color can change unseen.
        f->star[i].phase = 0;
        f->star[i].speed = 2 + rng_next(f) % 5;
        f->star[i].color = rng_next(f) % COUNT(star_hues);
    }

    return hsv(star_hues[f->star[i].color] + shift, p->sat, triangle(f->star[i].phase));
}

static struct corne_rgb_color effect_color(struct corne_rgb_frame *f, int i,
                                           const struct corne_rgb_params *p) {
    // The hue keys rotate the whole palette of the multi-color effects.
    uint16_t shift = (p->hue + 360 - p->hue_ref) % 360;
    uint32_t t = f->tick * p->speed;

    switch (p->effect) {
    case CORNE_RGB_LAYERS_ONLY:
        return (struct corne_rgb_color){0};
    case CORNE_RGB_REACTIVE:
        return hsv(HUE_REACTIVE + shift, p->sat, f->heat[i]);
    case CORNE_RGB_GRADIENT:
        return hsv(HUE_AMBIENT_FROM + shift +
                       HUE_AMBIENT_SPAN * triangle(t + f->x[i] * 3 / 10) / 255,
                   p->sat, 255);
    case CORNE_RGB_STARLIGHT:
        return starlight(f, i, shift, p);
    case CORNE_RGB_BREATHE:
        return hsv(p->hue, p->sat, 40 + triangle(t * 3) * 215 / 255);
    case CORNE_RGB_SPECTRUM:
        return hsv(t / 2, p->sat, 255);
    case CORNE_RGB_SWIRL:
        return hsv(t + 360 * i / CORNE_RGB_LEDS, p->sat, 255);
    default:
        return hsv(p->hue, p->sat, 255);
    }
}

static void limit_current(struct corne_rgb_color *out, uint16_t max_ma) {
    uint32_t total = 0;
    uint32_t budget = max_ma * 255 / CHANNEL_MA;

    for (int i = 0; i < CORNE_RGB_LEDS; i++) {
        total += out[i].r + out[i].g + out[i].b;
    }
    if (total <= budget) {
        return;
    }
    for (int i = 0; i < CORNE_RGB_LEDS; i++) {
        out[i].r = out[i].r * budget / total;
        out[i].g = out[i].g * budget / total;
        out[i].b = out[i].b * budget / total;
    }
}

/*
 * LEDs are linear but eyes are not: squaring keeps fades smooth and hues true.
 * Brightness is applied after squaring, and rounded, so that dim colors keep
 * their weaker channel instead of shifting hue.
 */
static uint8_t to_duty(uint8_t level, uint8_t brt) {
    return ((uint32_t)level * level * brt + 12750) / 25500;
}

void corne_rgb_render(struct corne_rgb_frame *f, const struct corne_rgb_params *p, uint32_t hits,
                      struct corne_rgb_color out[CORNE_RGB_LEDS]) {
    uint8_t cooling = 2 + 5 * p->speed;

    if (p->layer) {
        f->layer_shown = p->layer;
        f->layer_mix = f->layer_mix > 191 ? 255 : f->layer_mix + 64;
    } else {
        f->layer_mix = f->layer_mix < 64 ? 0 : f->layer_mix - 64;
    }

    for (int i = 0; i < CORNE_RGB_LEDS; i++) {
        if (hits & (1u << i)) {
            f->heat[i] = 255;
        }

        struct corne_rgb_color c = effect_color(f, i, p);
        if (f->layer_mix) {
            uint16_t hue = layer_hues[(f->layer_shown - 1) % COUNT(layer_hues)];
            c = blend(c, hsv(hue, 100, 255), f->layer_mix);
        }

        out[i] = (struct corne_rgb_color){to_duty(c.r, p->brt), to_duty(c.g, p->brt),
                                          to_duty(c.b, p->brt)};
        f->heat[i] = f->heat[i] > cooling ? f->heat[i] - cooling : 0;
    }

    limit_current(out, p->max_ma);
    f->tick++;
}
