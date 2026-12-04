// SPDX-License-Identifier: GPL-2.0-or-later
// Based on E24-GH/zen-keyboard main's zen_input_processor_auto_mouse.c.
// V9: run AML exit before the keymap saves its layer-state snapshot.
// V10: preserve AML at the L position for horizontal scrolling.
// Retain the V8 position listener and the V7 IME/idle fallback.
#define DT_DRV_COMPAT zen_input_processor_auto_mouse
#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/sys/atomic.h>
#include <drivers/input_processor.h>
#include <zephyr/dt-bindings/input/input-event-codes.h>
#include <zephyr/logging/log.h>
#include <zmk/keymap.h>
#include <zmk/event_manager.h>
#include <zmk/events/keycode_state_changed.h>
#include <zmk/events/position_state_changed.h>
#include <zmk/events/layer_state_changed.h>
#include "zen_pointer_settings.h"

LOG_MODULE_DECLARE(zmk, CONFIG_ZMK_LOG_LEVEL);
#if DT_HAS_COMPAT_STATUS_OKAY(DT_DRV_COMPAT)
#define ZEN_HAS_KEYMAP (!IS_ENABLED(CONFIG_ZMK_SPLIT) || IS_ENABLED(CONFIG_ZMK_SPLIT_ROLE_CENTRAL))
#if ZEN_HAS_KEYMAP
struct zen_auto_mouse_config { uint8_t layer; };
struct zen_auto_mouse_data {
    const struct device *dev;
    struct k_mutex lock;
    bool active;
    int64_t off_at;
    int64_t last_key_time;
    struct k_work_delayable work;
    atomic_t ime_exit_pending;
};

// Caller owns lock; clear bookkeeping before publishing a layer event.
static void clear_aml_locked(struct zen_auto_mouse_data *data) {
    const struct zen_auto_mouse_config *cfg = data->dev->config;
    data->off_at = 0;
    if (data->active) {
        data->active = false;
        zmk_keymap_layer_deactivate(cfg->layer);
    }
}

static void auto_mouse_work_cb(struct k_work *work) {
    struct k_work_delayable *delayable = k_work_delayable_from_work(work);
    struct zen_auto_mouse_data *data = CONTAINER_OF(delayable, struct zen_auto_mouse_data, work);
    const struct zen_auto_mouse_config *cfg = data->dev->config;
    if (k_mutex_lock(&data->lock, K_FOREVER) < 0) { return; }
    if (atomic_cas(&data->ime_exit_pending, 1, 0)) {
        clear_aml_locked(data);
        k_mutex_unlock(&data->lock);
        return;
    }
    const int64_t remaining = data->off_at - k_uptime_get();
    if (remaining > 0) {
        if (!data->active) {
            data->active = true;
            zmk_keymap_layer_activate(cfg->layer);
            LOG_DBG("auto-mouse: layer %d on", cfg->layer);
        }
        k_work_reschedule(&data->work, K_MSEC(remaining));
    } else if (data->active) {
        clear_aml_locked(data);
        LOG_DBG("auto-mouse: layer %d off", cfg->layer);
    }
    k_mutex_unlock(&data->lock);
}

static bool is_motion(const struct input_event *event) {
    if (event->type != INPUT_EV_REL || event->value == 0) { return false; }
    switch (event->code) {
    case INPUT_REL_X: case INPUT_REL_Y: case INPUT_REL_WHEEL: case INPUT_REL_HWHEEL:
        return true;
    default: return false;
    }
}
static int zen_auto_mouse_handle_event(const struct device *dev, struct input_event *event,
                                       uint32_t param1, uint32_t param2,
                                       struct zmk_input_processor_state *state) {
    ARG_UNUSED(param1); ARG_UNUSED(param2); ARG_UNUSED(state);
    struct zen_auto_mouse_data *data = dev->data;
    const struct zen_pointer_settings_payload *settings = zen_pointer_settings_payload();
    if (!is_motion(event)) { return ZMK_INPUT_PROC_CONTINUE; }
    if (k_mutex_lock(&data->lock, K_NO_WAIT) < 0) { return ZMK_INPUT_PROC_CONTINUE; }
    if (atomic_get(&data->ime_exit_pending)) {
        k_mutex_unlock(&data->lock);
        k_work_reschedule(&data->work, K_NO_WAIT);
        return ZMK_INPUT_PROC_CONTINUE;
    }
    if (!settings->auto_mouse_enabled) {
        if (data->active) {
            data->off_at = 0;
            k_work_reschedule(&data->work, K_NO_WAIT);
        }
        k_mutex_unlock(&data->lock);
        return ZMK_INPUT_PROC_CONTINUE;
    }
    const int64_t now = k_uptime_get();
    const bool typing = settings->auto_mouse_idle_ms > 0 &&
                        now < data->last_key_time + settings->auto_mouse_idle_ms;
    if (typing && !data->active) {
        k_mutex_unlock(&data->lock);
        return ZMK_INPUT_PROC_CONTINUE;
    }
    data->off_at = now + settings->auto_mouse_timeout_ms;
    const bool poke = !data->active;
    k_mutex_unlock(&data->lock);
    if (poke) { k_work_reschedule(&data->work, K_NO_WAIT); }
    return ZMK_INPUT_PROC_CONTINUE;
}
static const struct zmk_input_processor_driver_api zen_auto_mouse_driver_api = {
    .handle_event = zen_auto_mouse_handle_event,
};
#define ZEN_AUTO_MOUSE_INST(n) \
    static struct zen_auto_mouse_data zen_auto_mouse_data_##n; \
    static const struct zen_auto_mouse_config zen_auto_mouse_config_##n = { \
        .layer = DT_INST_PROP(n, layer), \
    }; \
    static int zen_auto_mouse_init_##n(const struct device *dev) { \
        struct zen_auto_mouse_data *data = dev->data; \
        data->dev = dev; \
        k_mutex_init(&data->lock); \
        atomic_clear(&data->ime_exit_pending); \
        k_work_init_delayable(&data->work, auto_mouse_work_cb); \
        return 0; \
    } \
    DEVICE_DT_INST_DEFINE(n, zen_auto_mouse_init_##n, NULL, &zen_auto_mouse_data_##n, \
                          &zen_auto_mouse_config_##n, POST_KERNEL, \
                          CONFIG_KERNEL_INIT_PRIORITY_DEFAULT, &zen_auto_mouse_driver_api);
DT_INST_FOREACH_STATUS_OKAY(ZEN_AUTO_MOUSE_INST)

// Positions are ZEN's 0-based 50-key matrix-transform indices, not torabo's.
// The 2026-12-04 Configurator backup has 13 assigned mouse-layer positions;
// V10 adds L (position 34), with Layer 1 binding &mo 6.
// Preserve I (task view), O (middle), ; (Enter), N (shortcut), K (left),
// P (vertical scroll), / (right), quote (MB4), Shift, L (horizontal scroll),
// comma/dot (desktop), and both Ctrl keys.
static bool is_aml_excluded_position(uint32_t position) {
    switch (position) {
    case 8: case 9: case 11: case 19: case 20: case 21: case 22:
    case 23: case 24: case 34: case 35: case 36: case 38: case 42:
        return true;
    default:
        return false;
    }
}

static void note_position(struct zen_auto_mouse_data *data,
                          const struct zmk_position_state_changed *pos) {
    // Do not act on releases. The V9 pre-keymap hook guarantees that this
    // synchronous exit runs before ZMK snapshots the layer for this press,
    // even if the ordinary position listener runs later in the event chain.
    if (!pos->state || k_mutex_lock(&data->lock, K_FOREVER) < 0) { return; }
    const bool excluded = is_aml_excluded_position(pos->position);
    if (!data->active || !excluded) {
        // Also cover a physical hold-tap or &none which may not emit a HID
        // key-down immediately. Preserve the runtime-configured idle period.
        if (pos->timestamp > data->last_key_time) {
            data->last_key_time = pos->timestamp;
        }
    }
    if (!excluded || !data->active) {
        // Cancel even a pending activation if movement scheduled the worker
        // just before this keystroke. Do not deactivate a manually-owned layer.
        clear_aml_locked(data);
    }
    k_mutex_unlock(&data->lock);
}
#define NOTE_POSITION(n) note_position(&zen_auto_mouse_data_##n, pos);

// Called directly from ZMK keymap.c, before its press-time layer snapshot.
// Reusing note_position preserves the AML exceptions, cancellation of a
// pending activation, and the runtime idle guard. Repeated notification
// from the ordinary event listener is harmless (exit is idempotent).
void zen_aml_before_keymap_press(uint32_t position, int64_t timestamp) {
    const struct zmk_position_state_changed event = {
        .position = position, .state = true, .timestamp = timestamp,
    };
    const struct zmk_position_state_changed *pos = &event;
    DT_INST_FOREACH_STATUS_OKAY(NOTE_POSITION)
}

// HID keyboard page 0x07, International4/5 usage IDs 0x8a/0x8b.
static bool is_ime_key(const struct zmk_keycode_state_changed *key) {
    return key->usage_page == 0x07 && (key->keycode == 0x8a || key->keycode == 0x8b);
}
static void note_keystroke(struct zen_auto_mouse_data *data,
                           const struct zmk_keycode_state_changed *key) {
    const bool ime = is_ime_key(key);
    if (ime) { atomic_set(&data->ime_exit_pending, 1); }
    if (k_mutex_lock(&data->lock, K_MSEC(10)) == 0) {
        if (key->timestamp > data->last_key_time) {
            data->last_key_time = key->timestamp;
        }
        if (ime && atomic_cas(&data->ime_exit_pending, 1, 0)) {
            clear_aml_locked(data);
        }
        k_mutex_unlock(&data->lock);
    } else if (ime) {
        // Do not lose the request if a layer callback currently owns the lock.
        k_work_reschedule(&data->work, K_NO_WAIT);
    }
}
#define NOTE_KEYSTROKE(n) note_keystroke(&zen_auto_mouse_data_##n, key);
#define NOTE_LAYER_CHANGE(n) \
    { \
        struct zen_auto_mouse_data *data = &zen_auto_mouse_data_##n; \
        const struct zen_auto_mouse_config *cfg = &zen_auto_mouse_config_##n; \
        if (k_mutex_lock(&data->lock, K_MSEC(10)) == 0) { \
            if (data->active && !zmk_keymap_layer_active(cfg->layer)) { \
                data->active = false; \
                data->off_at = 0; \
            } \
            k_mutex_unlock(&data->lock); \
        } \
    }
static int zen_auto_mouse_event_listener(const zmk_event_t *eh) {
    const struct zmk_position_state_changed *pos = as_zmk_position_state_changed(eh);
    if (pos != NULL) {
        if (pos->state) { DT_INST_FOREACH_STATUS_OKAY(NOTE_POSITION) }
        return ZMK_EV_EVENT_BUBBLE;
    }
    const struct zmk_keycode_state_changed *key = as_zmk_keycode_state_changed(eh);
    if (key != NULL) {
        if (key->state) { DT_INST_FOREACH_STATUS_OKAY(NOTE_KEYSTROKE) }
        return ZMK_EV_EVENT_BUBBLE;
    }
    if (as_zmk_layer_state_changed(eh) != NULL) {
        DT_INST_FOREACH_STATUS_OKAY(NOTE_LAYER_CHANGE)
    }
    return ZMK_EV_EVENT_BUBBLE;
}
ZMK_LISTENER(zen_auto_mouse, zen_auto_mouse_event_listener);
ZMK_SUBSCRIPTION(zen_auto_mouse, zmk_position_state_changed);
ZMK_SUBSCRIPTION(zen_auto_mouse, zmk_keycode_state_changed);
ZMK_SUBSCRIPTION(zen_auto_mouse, zmk_layer_state_changed);
#else
// Split peripheral: keep the device available but do not touch the keymap.
static int zen_auto_mouse_handle_event(const struct device *dev, struct input_event *event,
                                       uint32_t param1, uint32_t param2,
                                       struct zmk_input_processor_state *state) {
    ARG_UNUSED(dev); ARG_UNUSED(event); ARG_UNUSED(param1); ARG_UNUSED(param2); ARG_UNUSED(state);
    return ZMK_INPUT_PROC_CONTINUE;
}
static const struct zmk_input_processor_driver_api zen_auto_mouse_driver_api = {
    .handle_event = zen_auto_mouse_handle_event,
};
#define ZEN_AUTO_MOUSE_STUB(n) \
    DEVICE_DT_INST_DEFINE(n, NULL, NULL, NULL, NULL, POST_KERNEL, \
                          CONFIG_KERNEL_INIT_PRIORITY_DEFAULT, &zen_auto_mouse_driver_api);
DT_INST_FOREACH_STATUS_OKAY(ZEN_AUTO_MOUSE_STUB)
#endif
#endif

// The keymap hook is installed for every ZEN central build, even if a
// configuration has no enabled auto-mouse processor (e.g. no pointing device).
#if !DT_HAS_COMPAT_STATUS_OKAY(DT_DRV_COMPAT) && \
    (!IS_ENABLED(CONFIG_ZMK_SPLIT) || IS_ENABLED(CONFIG_ZMK_SPLIT_ROLE_CENTRAL))
void zen_aml_before_keymap_press(uint32_t position, int64_t timestamp) {
    ARG_UNUSED(position);
    ARG_UNUSED(timestamp);
}
#endif
