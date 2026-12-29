/*
 * Copyright (c) 2026 The ZMK Contributors
 * SPDX-License-Identifier: MIT
 *
 * Runs on a PC, no hardware or ZMK needed:
 *   cc -Wall -Iconfig/boards/shields/eyeslash_corne tests/rgb/test_effects.c \
 *      config/boards/shields/eyeslash_corne/corne_rgb_effects.c -o /tmp/t && /tmp/t
 */

#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "corne_rgb_effects.h"

static struct corne_rgb_frame f;
static struct corne_rgb_color out[CORNE_RGB_LEDS];

static struct corne_rgb_params start(uint8_t effect) {
    f = (struct corne_rgb_frame){.rng = 1};
    for (int i = 0; i < CORNE_RGB_LEDS; i++) {
        f.x[i] = i % 6 * 100;
    }
    return (struct corne_rgb_params){.hue = 25, .hue_ref = 25, .sat = 100, .brt = 100,
                                     .speed = 3, .effect = effect, .max_ma = 120};
}

static int sum(int i) { return out[i].r + out[i].g + out[i].b; }

static void test_current_budget(void) {
    for (int e = 0; e < CORNE_RGB_EFFECT_COUNT; e++) {
        for (int layer = 0; layer < 6; layer++) {
            for (int sat = 0; sat <= 100; sat += 50) {
                struct corne_rgb_params p = start(e);
                p.layer = layer;
                p.sat = sat;
                p.speed = 5;
                for (int t = 0; t < 2000; t++) {
                    int total = 0;
                    corne_rgb_render(&f, &p, t % 7 ? 0 : 0x7F, out);
                    for (int i = 0; i < CORNE_RGB_LEDS; i++) {
                        total += sum(i);
                    }
                    assert(total * 12 * CORNE_RGB_KEYS_PER_LED / 255 <= p.max_ma);
                }
            }
        }
    }
}

static void test_reactive(void) {
    struct corne_rgb_params p = start(CORNE_RGB_REACTIVE);
    corne_rgb_render(&f, &p, 0, out);
    struct corne_rgb_color base = out[0];
    assert(base.r + base.g + base.b == 0); // dark until a key is pressed

    corne_rgb_render(&f, &p, 1u << 4, out);
    assert(out[4].b > 200 && out[4].r == 0); // blue
    assert(memcmp(&out[3], &base, sizeof(base)) == 0);

    int frames = 0;
    while (memcmp(&out[4], &base, sizeof(base)) != 0) {
        corne_rgb_render(&f, &p, 0, out);
        assert(++frames < CORNE_RGB_FPS);
    }
    assert(frames > CORNE_RGB_FPS / 4);
}

static void test_dim_orange_stays_orange(void) {
    for (int brt = 10; brt <= 100; brt += 10) {
        struct corne_rgb_params p = start(CORNE_RGB_SOLID);
        p.brt = brt;
        corne_rgb_render(&f, &p, 0, out);
        assert(out[0].g > 0 && out[0].r > 3 * out[0].g && out[0].b == 0);
    }
}

static void test_layers_only_is_dark(void) {
    static const struct corne_rgb_color black[CORNE_RGB_LEDS];
    struct corne_rgb_params p = start(CORNE_RGB_LAYERS_ONLY);
    corne_rgb_render(&f, &p, 0x7F, out);
    assert(memcmp(out, black, sizeof(out)) == 0);

    p.layer = 1;
    p.brt = 10;
    corne_rgb_render(&f, &p, 0, out);
    corne_rgb_render(&f, &p, 0, out);
    assert(out[0].b > 0);

    p.layer = 0;
    for (int t = 0; t < 4; t++) {
        corne_rgb_render(&f, &p, 0x7F, out);
    }
    assert(memcmp(out, black, sizeof(out)) == 0);
}

static void test_layer_color(void) {
    for (int e = 0; e < CORNE_RGB_EFFECT_COUNT; e++) {
        struct corne_rgb_params p = start(e);
        p.layer = 1;
        for (int t = 0; t < 4; t++) {
            corne_rgb_render(&f, &p, 0, out);
        }
        for (int i = 0; i < CORNE_RGB_LEDS; i++) {
            assert(out[i].b > out[i].g && out[i].g > 0 && out[i].r == 0); // blue
            assert(memcmp(&out[i], &out[0], sizeof(out[0])) == 0);
        }
        p.layer = 0;
        for (int t = 0; t < 4; t++) {
            corne_rgb_render(&f, &p, 0, out);
        }
        assert(f.layer_mix == 0);
    }
}

static void test_ambient_stays_cool(void) {
    for (int e = CORNE_RGB_GRADIENT; e <= CORNE_RGB_STARLIGHT; e++) {
        struct corne_rgb_params p = start(e);
        int low = 999, high = 0;
        for (int t = 0; t < 3000; t++) {
            corne_rgb_render(&f, &p, 0, out);
            for (int i = 0; i < CORNE_RGB_LEDS; i++) {
                assert(out[i].r <= out[i].b);
                low = sum(i) < low ? sum(i) : low;
                high = sum(i) > high ? sum(i) : high;
            }
        }
        assert(e != CORNE_RGB_STARLIGHT || (low == 0 && high > 100));
        assert(e != CORNE_RGB_GRADIENT || low > 0);
    }
}

static void test_key_columns(void) {
    // Left: T G B Space, R F V + thumb, E D C + thumb, then three columns without one.
    static const int left[6][4] = {{5, 18, 33, 44}, {4, 17, 32, 43}, {3, 16, 31, 42},
                                   {2, 15, 30, -1}, {1, 14, 29, -1}, {0, 13, 28, -1}};
    static const int right[6][4] = {{7, 22, 36, 45},  {8, 23, 37, 46},  {9, 24, 38, 47},
                                    {10, 25, 39, -1}, {11, 26, 40, -1}, {12, 27, 41, -1}};
    int lit = 0;
    for (int led = 0; led < 6; led++) {
        for (int k = 0; k < 4; k++) {
            assert(left[led][k] < 0 || corne_rgb_key_led(left[led][k]) == led);
            assert(right[led][k] < 0 || corne_rgb_key_led(right[led][k]) == led);
        }
    }
    for (int pos = 0; pos < 100; pos++) {
        lit += corne_rgb_key_led(pos) >= 0;
    }
    assert(lit == 42); // the encoder and five-way switch have no LED
}

int main(void) {
    test_key_columns();
    test_current_budget();
    test_reactive();
    test_dim_orange_stays_orange();
    test_layers_only_is_dark();
    test_layer_color();
    test_ambient_stays_cool();
    puts("all effect tests passed");
    return 0;
}
