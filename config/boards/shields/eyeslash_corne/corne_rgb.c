/*
 * Copyright (c) 2026 The ZMK Contributors
 * SPDX-License-Identifier: MIT
 *
 * Replaces ZMK's rgb_underglow.c behind the same API, so the stock &rgb_ug
 * behavior and ZMK Studio keep working. The dongle keeps the settings and sends
 * the active layer; each half renders on its own and reacts to its own keys.
 */

#include <stdlib.h>
#include <string.h>

#include <zephyr/device.h>
#include <zephyr/init.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/settings/settings.h>

#include <dt-bindings/zmk/rgb.h>
#include <zmk/behavior.h>
#include <zmk/event_manager.h>
#include <zmk/rgb_underglow.h>

#include "corne_rgb_effects.h"

LOG_MODULE_DECLARE(zmk, CONFIG_ZMK_LOG_LEVEL);

#define HAS_LEDS !IS_ENABLED(CONFIG_ZMK_SPLIT_ROLE_CENTRAL)

/*
 * Effect numbers from here up are commands. They travel as RGB_EFS, which ZMK
 * already forwards to both halves. The keymap uses CMD_CALIBRATE (RGB_CAL).
 */
#define CMD_LAYER 0x100
#define CMD_CALIBRATE 0x200

#define HUE_MAX 360
#define HUE_STEP 15
#define PERCENT_STEP 10
#define SPEED_MAX 5

static struct rgb_state {
    uint16_t hue;
    uint8_t sat;
    uint8_t brt;
    uint8_t speed;
    uint8_t effect;
    bool on;
} state = {
    .hue = CONFIG_CORNE_RGB_HUE_START,
    .sat = 100,
    .brt = CONFIG_CORNE_RGB_BRT_START,
    .speed = 3,
    .effect = CORNE_RGB_LAYERS_ONLY,
    .on = IS_ENABLED(CONFIG_CORNE_RGB_ON_START),
};

#if HAS_LEDS

#include <drivers/ext_power.h>
#include <zephyr/drivers/led_strip.h>
#include <zmk/activity.h>
#include <zmk/events/activity_state_changed.h>
#include <zmk/events/position_state_changed.h>
#include <zmk/events/split_peripheral_status_changed.h>
#include <zmk/workqueue.h>

#define STRIP DT_NODELABEL(led_strip)
#define LAYOUT DT_NODELABEL(eyeslash_corne_layout)

BUILD_ASSERT(DT_PROP(STRIP, chain_length) == CORNE_RGB_LEDS, "LED count mismatch");

#define KEY_X(node, prop, i) DT_PHA_BY_IDX(node, prop, i, x)
static const uint16_t key_x[] = {DT_FOREACH_PROP_ELEM_SEP(LAYOUT, keys, KEY_X, (, ))};

/* Used for LEDs whose keys are unknown: the middle of the keyboard. */
#define X_CENTER 825

/* Calibration moves on after this long without a key press. */
#define CALIBRATE_TIMEOUT_FRAMES (10 * CORNE_RGB_FPS)

/* LEDs draw power even while black, so cut their supply after this long. */
#define DARK_TIMEOUT_FRAMES (2 * CORNE_RGB_FPS)

/* Frames to resend after power-up, in case the LEDs were not ready for the first. */
#define POWER_UP_FRAMES 10

/* Time for the LED supply to rise before the first frame. */
#define POWER_UP_MS 5

/* How long the LEDs hold black before losing power, so they are dark when it drops. */
#define POWER_DOWN_MS 20

static const struct device *const strip = DEVICE_DT_GET(STRIP);
static const struct device *const ext_power = DEVICE_DT_GET(DT_INST(0, zmk_ext_power_generic));

static struct corne_rgb_frame frame = {.rng = 1};
/* Positions of the keys each LED lights, filled from the front. */
static uint8_t led_keys[CORNE_RGB_LEDS][CORNE_RGB_KEYS_PER_LED] = {
    [0 ... CORNE_RGB_LEDS - 1] = {[0 ... CORNE_RGB_KEYS_PER_LED - 1] = CORNE_RGB_NO_KEY}};

static atomic_t hits;
static atomic_t active_layer;
static atomic_t calibrate_request;
static ATOMIC_DEFINE(calibrate_keys, ARRAY_SIZE(key_x));
static bool idle;

/* Only touched by the render work. */
static int calibrate_led = -1;
static int calibrate_count;
static int calibrate_frames;

static void locate_leds(void) {
    for (int i = 0; i < CORNE_RGB_LEDS; i++) {
        frame.x[i] = led_keys[i][0] < ARRAY_SIZE(key_x) ? key_x[led_keys[i][0]] : X_CENTER;
    }
}

#if IS_ENABLED(CONFIG_SETTINGS)
// Runs on the system queue: the low priority queue's stack is too small for flash writes.
static void save_leds(struct k_work *work) {
    settings_save_one("corne_rgb/keys", led_keys, sizeof(led_keys));
}

static K_WORK_DEFINE(save_leds_work, save_leds);
#endif

static void calibrate_start_led(int led) {
    calibrate_led = led;
    calibrate_count = 0;
    calibrate_frames = 0;
    if (led < CORNE_RGB_LEDS) {
        memset(led_keys[led], CORNE_RGB_NO_KEY, sizeof(led_keys[led]));
    }
}

static void calibrate_step(struct corne_rgb_color *out) {
    uint8_t *keys = led_keys[calibrate_led];

    calibrate_frames++;
    // The lit keys may be pressed one by one or all at once.
    for (int pos = 0; pos < ARRAY_SIZE(key_x); pos++) {
        if (!atomic_test_and_clear_bit(calibrate_keys, pos) ||
            calibrate_count == CORNE_RGB_KEYS_PER_LED ||
            memchr(keys, pos, calibrate_count) != NULL) {
            continue;
        }
        keys[calibrate_count++] = pos;
        calibrate_frames = 0;
    }

    if (calibrate_count == CORNE_RGB_KEYS_PER_LED || calibrate_frames > CALIBRATE_TIMEOUT_FRAMES) {
        calibrate_start_led(calibrate_led + 1);
    }

    if (calibrate_led == CORNE_RGB_LEDS) {
        calibrate_led = -1;
        locate_leds();
#if IS_ENABLED(CONFIG_SETTINGS)
        k_work_submit(&save_leds_work);
#endif
        return;
    }

    memset(out, 0, sizeof(*out) * CORNE_RGB_LEDS);
    out[calibrate_led] = (struct corne_rgb_color){120, 120, 120};
}

static void send(const struct corne_rgb_color *out) {
    // The driver may use the pixel buffer as scratch space, so refill it each time.
    static struct led_rgb pixels[CORNE_RGB_LEDS];

    for (int i = 0; i < CORNE_RGB_LEDS; i++) {
        pixels[i].r = out[i].r;
        pixels[i].g = out[i].g;
        pixels[i].b = out[i].b;
    }

    int err = led_strip_update_rgb(strip, pixels, CORNE_RGB_LEDS);
    if (err < 0) {
        LOG_ERR("Failed to update the RGB strip (%d)", err);
    }
}

static void render(struct k_work *work) {
    static const struct corne_rgb_color black[CORNE_RGB_LEDS];
    static struct corne_rgb_color shown[CORNE_RGB_LEDS];
    static struct corne_rgb_color out[CORNE_RGB_LEDS];
    static int dark_frames = DARK_TIMEOUT_FRAMES;
    static int resend;
    static int powered = -1; // unknown at boot
    bool lit = state.on && !idle;

    if (lit) {
        const struct corne_rgb_params params = {
            .hue = state.hue,
            .hue_ref = CONFIG_CORNE_RGB_HUE_START,
            .sat = state.sat,
            .brt = state.brt,
            .speed = state.speed,
            .effect = state.effect,
            .layer = atomic_get(&active_layer),
            .max_ma = CONFIG_CORNE_RGB_MAX_MA,
        };
        corne_rgb_render(&frame, &params, atomic_clear(&hits), out);

        if (atomic_clear(&calibrate_request)) {
            for (int pos = 0; pos < ARRAY_SIZE(key_x); pos++) {
                atomic_clear_bit(calibrate_keys, pos);
            }
            calibrate_start_led(0);
        }
        if (calibrate_led >= 0) {
            calibrate_step(out);
        }

        dark_frames = memcmp(out, black, sizeof(out)) ? 0 : dark_frames + 1;
    } else {
        calibrate_led = -1;
        memset(out, 0, sizeof(out));
        dark_frames = DARK_TIMEOUT_FRAMES;
    }

    if (dark_frames >= DARK_TIMEOUT_FRAMES) {
        dark_frames = DARK_TIMEOUT_FRAMES;
        if (powered != 0) {
            // Sent twice in case one frame is corrupted.
            send(black);
            send(black);
            k_msleep(POWER_DOWN_MS);
            ext_power_disable(ext_power);
            powered = 0;
        }
        return;
    }
    if (powered != 1) {
        ext_power_enable(ext_power);
        k_msleep(POWER_UP_MS);
        powered = 1;
        resend = POWER_UP_FRAMES;
    }

    // Skip still frames to save power, apart from one refresh a second.
    if (resend > 0) {
        resend--;
    } else if (frame.tick % CORNE_RGB_FPS && memcmp(out, shown, sizeof(out)) == 0) {
        return;
    }
    memcpy(shown, out, sizeof(out));
    send(out);
}

static K_WORK_DEFINE(render_work, render);

static void on_tick(struct k_timer *timer) {
    k_work_submit_to_queue(zmk_workqueue_lowprio_work_q(), &render_work);
}

static K_TIMER_DEFINE(render_timer, on_tick, NULL);

static void apply_power(void) {
    if (state.on && !idle) {
        frame.tick = 0;
        k_timer_start(&render_timer, K_NO_WAIT, K_MSEC(1000 / CORNE_RGB_FPS));
    } else {
        k_timer_stop(&render_timer);
        k_work_submit_to_queue(zmk_workqueue_lowprio_work_q(), &render_work);
    }
}

static int on_event(const zmk_event_t *eh) {
    const struct zmk_position_state_changed *key = as_zmk_position_state_changed(eh);
    if (key != NULL) {
        if (key->state) {
            for (int i = 0; i < CORNE_RGB_LEDS; i++) {
                // Without calibration, every key flares the whole half.
                if (led_keys[i][0] == CORNE_RGB_NO_KEY ||
                    memchr(led_keys[i], key->position, sizeof(led_keys[i])) != NULL) {
                    atomic_set_bit(&hits, i);
                }
            }
            if (key->position < ARRAY_SIZE(key_x)) {
                atomic_set_bit(calibrate_keys, key->position);
            }
        }
        return ZMK_EV_EVENT_BUBBLE;
    }

    const struct zmk_split_peripheral_status_changed *split =
        as_zmk_split_peripheral_status_changed(eh);
    if (split != NULL) {
        // A layer release sent while disconnected would never arrive.
        if (!split->connected) {
            atomic_set(&active_layer, 0);
        }
        return ZMK_EV_EVENT_BUBBLE;
    }

    if (as_zmk_activity_state_changed(eh) != NULL) {
        bool now_idle = zmk_activity_get_state() != ZMK_ACTIVITY_ACTIVE;
        if (now_idle != idle) {
            idle = now_idle;
            apply_power();
        }
    }
    return ZMK_EV_EVENT_BUBBLE;
}

ZMK_LISTENER(corne_rgb, on_event);
ZMK_SUBSCRIPTION(corne_rgb, zmk_position_state_changed);
ZMK_SUBSCRIPTION(corne_rgb, zmk_split_peripheral_status_changed);
ZMK_SUBSCRIPTION(corne_rgb, zmk_activity_state_changed);

#else /* dongle */

#include <zmk/events/layer_state_changed.h>
#include <zmk/events/position_state_changed.h>
#include <zmk/keymap.h>

static void apply_power(void) {}

static int on_event(const zmk_event_t *eh) {
    static uint8_t sent;
    uint8_t layer = zmk_keymap_highest_layer_active();

    if (layer != sent) {
        sent = layer;
        const struct zmk_behavior_binding binding = {
            .behavior_dev = "rgb_ug",
            .param1 = RGB_EFS_CMD,
            .param2 = CMD_LAYER | layer,
        };
        const struct zmk_behavior_binding_event event = {
            .timestamp = k_uptime_get(),
            .source = ZMK_POSITION_STATE_CHANGE_SOURCE_LOCAL,
        };
        zmk_behavior_invoke_binding(&binding, event, true);
    }
    return ZMK_EV_EVENT_BUBBLE;
}

ZMK_LISTENER(corne_rgb, on_event);
ZMK_SUBSCRIPTION(corne_rgb, zmk_layer_state_changed);

#endif /* HAS_LEDS */

#if IS_ENABLED(CONFIG_SETTINGS)
static void save_state(struct k_work *work) {
    settings_save_one("corne_rgb/state4", &state, sizeof(state));
}

static K_WORK_DELAYABLE_DEFINE(save_work, save_state);

static int load_setting(const char *name, size_t len, settings_read_cb read_cb, void *cb_arg) {
    // Renamed whenever the defaults change, so that older saved values don't hide them.
    if (settings_name_steq(name, "state4", NULL)) {
        struct rgb_state saved;
        if (len != sizeof(saved) || read_cb(cb_arg, &saved, sizeof(saved)) != sizeof(saved) ||
            saved.effect >= CORNE_RGB_EFFECT_COUNT) {
            return -EINVAL;
        }
        state = saved;
        return 0;
    }
#if HAS_LEDS
    if (settings_name_steq(name, "keys", NULL)) {
        if (len != sizeof(led_keys)) {
            return -EINVAL;
        }
        return MIN(read_cb(cb_arg, led_keys, sizeof(led_keys)), 0);
    }
#endif
    return -ENOENT;
}

static int settings_loaded(void) {
#if HAS_LEDS
    locate_leds();
#endif
    apply_power();
    return 0;
}

SETTINGS_STATIC_HANDLER_DEFINE(corne_rgb, "corne_rgb", NULL, load_setting, settings_loaded, NULL);
#endif

static int changed(void) {
#if IS_ENABLED(CONFIG_SETTINGS)
    return MIN(k_work_reschedule(&save_work, K_MSEC(CONFIG_ZMK_SETTINGS_SAVE_DEBOUNCE)), 0);
#else
    return 0;
#endif
}

static int set_on(bool on) {
    state.on = on;
    apply_power();
    return changed();
}

int zmk_rgb_underglow_on(void) { return set_on(true); }
int zmk_rgb_underglow_off(void) { return set_on(false); }
int zmk_rgb_underglow_toggle(void) { return set_on(!state.on); }

int zmk_rgb_underglow_get_state(bool *on) {
    *on = state.on;
    return 0;
}

int zmk_rgb_underglow_calc_effect(int direction) {
    return (state.effect + CORNE_RGB_EFFECT_COUNT + direction) % CORNE_RGB_EFFECT_COUNT;
}

int zmk_rgb_underglow_select_effect(int effect) {
#if HAS_LEDS
    if ((effect & ~0xFF) == CMD_LAYER) {
        atomic_set(&active_layer, effect & 0xFF);
        return 0;
    }
    if (effect == CMD_CALIBRATE) {
        atomic_set(&calibrate_request, 1);
        return state.on ? 0 : set_on(true);
    }
#else
    if (effect == CMD_CALIBRATE) {
        return state.on ? 0 : set_on(true);
    }
    if (effect >= CMD_LAYER) {
        return 0;
    }
#endif
    if (effect < 0 || effect >= CORNE_RGB_EFFECT_COUNT) {
        return -EINVAL;
    }
    state.effect = effect;
    return changed();
}

int zmk_rgb_underglow_cycle_effect(int direction) {
    return zmk_rgb_underglow_select_effect(zmk_rgb_underglow_calc_effect(direction));
}

struct zmk_led_hsb zmk_rgb_underglow_calc_hue(int direction) {
    return (struct zmk_led_hsb){
        .h = (state.hue + HUE_MAX + direction * HUE_STEP) % HUE_MAX, .s = state.sat, .b = state.brt};
}

struct zmk_led_hsb zmk_rgb_underglow_calc_sat(int direction) {
    return (struct zmk_led_hsb){.h = state.hue,
                                .s = CLAMP(state.sat + direction * PERCENT_STEP, 0, 100),
                                .b = state.brt};
}

struct zmk_led_hsb zmk_rgb_underglow_calc_brt(int direction) {
    return (struct zmk_led_hsb){
        .h = state.hue,
        .s = state.sat,
        // Stay visible at the bottom; RGB_OFF is what turns the LEDs off.
        .b = CLAMP(state.brt + direction * PERCENT_STEP, PERCENT_STEP, 100)};
}

int zmk_rgb_underglow_set_hsb(struct zmk_led_hsb color) {
    if (color.h > HUE_MAX || color.s > 100 || color.b > 100) {
        return -ENOTSUP;
    }
    state.hue = color.h % HUE_MAX;
    state.sat = color.s;
    state.brt = color.b;
    return changed();
}

int zmk_rgb_underglow_change_hue(int direction) {
    return zmk_rgb_underglow_set_hsb(zmk_rgb_underglow_calc_hue(direction));
}

int zmk_rgb_underglow_change_sat(int direction) {
    return zmk_rgb_underglow_set_hsb(zmk_rgb_underglow_calc_sat(direction));
}

int zmk_rgb_underglow_change_brt(int direction) {
    return zmk_rgb_underglow_set_hsb(zmk_rgb_underglow_calc_brt(direction));
}

int zmk_rgb_underglow_change_spd(int direction) {
    state.speed = CLAMP(state.speed + direction, 1, SPEED_MAX);
    return changed();
}
