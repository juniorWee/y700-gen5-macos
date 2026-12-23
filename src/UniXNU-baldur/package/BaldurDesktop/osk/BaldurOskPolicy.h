// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

enum BaldurOskAction {
    TB_OSK_NONE = 0,
    TB_OSK_SHOW = 1,
    TB_OSK_HIDE = 2,
};

typedef struct {
    bool initialized;
    unsigned externalCount;
    bool lastHasKeyboard;
} BaldurOskPolicy;

typedef struct {
    enum BaldurOskAction action;
    bool hasKeyboard;
    const char *reason;
} BaldurOskDecision;

static inline void tb_osk_init(BaldurOskPolicy *p) {
    memset(p, 0, sizeof(*p));
}

static inline bool tb_osk_streq(const char *a, const char *b) {
    return a && b && strcmp(a, b) == 0;
}

#define TB_OSK_HID_PAGE_GENERIC_DESKTOP 0x01u
#define TB_OSK_HID_USAGE_GD_KEYBOARD 0x06u

// Classify an IOHIDDevice as an external physical keyboard.
// Ignore Built-In devices, Virtual/software keyboards, and the tablet's own input devices. What is plugged in counts although its driver calls it
// built in (build-baldur-usb.py, so that macOS does not ask for each one); a receiver does not, a mouse alone looks the same.
static inline bool tb_osk_is_external_keyboard(bool builtIn,
                                               const char *transport,
                                               const char *product,
                                               uint32_t primaryUsagePage,
                                               uint32_t primaryUsage) {
    if (builtIn && !tb_osk_streq(transport, "USB")) return false;
    if (product && strstr(product, "Receiver")) return false;
    if (primaryUsagePage != TB_OSK_HID_PAGE_GENERIC_DESKTOP ||
        primaryUsage != TB_OSK_HID_USAGE_GD_KEYBOARD) {
        return false;
    }
    if (tb_osk_streq(transport, "Virtual")) return false;
    if (tb_osk_streq(product, "Offline HID input probe")) return false;
    if (tb_osk_streq(product, "BALDUR System Wake")) return false;
    return true;
}

static inline BaldurOskDecision tb_osk_evaluate(BaldurOskPolicy *p,
                                                 unsigned externalCount,
                                                 bool oskEnabled,
                                                 bool switchControlActive,
                                                 bool autoShowEnabled) {
    p->externalCount = externalCount;
    const bool hasKeyboard = externalCount > 0;
    BaldurOskDecision out = {TB_OSK_NONE, hasKeyboard, "unchanged"};
    const bool wasInit = p->initialized;
    const bool changed = !wasInit || (hasKeyboard != p->lastHasKeyboard);
    p->initialized = true;
    p->lastHasKeyboard = hasKeyboard;

    if (switchControlActive) {
        if (changed) out.reason = "switch-control-active";
        return out;
    }

    if (!autoShowEnabled) {
        out.reason = "auto-show-disabled";
        return out;
    }

    if (!hasKeyboard) {
        if (oskEnabled) {
            if (changed) out.reason = wasInit ? "already-shown" : "startup-already-shown";
            return out;
        }
        out.action = TB_OSK_SHOW;
        out.reason = !wasInit ? "startup-no-keyboard" : changed ? "keyboard-removed" : "closed-without-keyboard";
        return out;
    }

    if (!changed) return out;
    if (!oskEnabled) {
        out.reason = wasInit ? "already-hidden" : "startup-already-hidden";
        return out;
    }
    out.action = TB_OSK_HIDE;
    out.reason = wasInit ? "keyboard-present" : "startup-keyboard-present";
    return out;
}

#ifdef __cplusplus
}
#endif
