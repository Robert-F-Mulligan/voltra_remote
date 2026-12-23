#pragma once
#include "cable_check.h"

namespace voltra {
struct StopCheck {
    bool pending = false, failed = false, probing = false, confirmed = false;
    constexpr bool blocked() const { return pending || failed; }
    constexpr void begin() { *this = {}; pending = true; }
    constexpr void sent(bool ok) { probing = pending && ok; confirmed = false; }
    constexpr void reply(int mode, bool dedicated) {
        if (mode != FITNESS_MODE_UNLOADED) confirmed = false;
        if (!probing || !dedicated) return;
        probing = false;
        confirmed = mode == FITNESS_MODE_UNLOADED;
    }
    constexpr void finish(bool success) { *this = {}; failed = !success; }
};

// Validate again at transmission because status can change during BLE pacing.
constexpr bool trigger_allowed(int workout, int mode, int progress, bool bypass) {
    if (workout != WORKOUT_STATE_ACTIVE || mode < 0) return false;
    if (bypass) return voltra_auto_loading(mode, progress) &&
        (progress == DIRECT_LOAD_ST_WAITING || progress == DIRECT_LOAD_ST_COUNTDOWN);
    return (mode & 255) == FITNESS_MODE_UNLOADED || (mode & 255) == FITNESS_MODE_STRENGTH_READY;
}

struct LoadTarget {
    int lb = -1;
    constexpr bool matches(int actual, int limit) const {
        return lb >= MIN_TARGET_LB && lb <= limit && lb == actual;
    }
};

// One preparation per explicit gesture. Neither cached state nor an async
// echo can advance it. Activation is written at most once.
struct Preparation {
    enum Step { Wait, Read, Activate, Cable, Stop };
    bool pending = false, automatic = false, direct = false;
    bool sent = false, activated = false, replied = false, failed = false;
    uint32_t start = 0, last = 0, activation = 0;
    int target = -1, workout = -1;

    constexpr void begin(uint32_t now, int lb, bool hold, bool bypass) {
        *this = {};
        pending = true;
        start = now;
        target = lb;
        automatic = hold;
        direct = bypass;
    }
    constexpr void reply(int lb, int state, int mode) {
        if (!pending || !sent) return;
        const int low = mode & 255;
        if (lb != target || (low != FITNESS_MODE_UNLOADED && low != FITNESS_MODE_STRENGTH_READY) ||
            (state != WORKOUT_STATE_ACTIVE && state != WORKOUT_STATE_INACTIVE)) failed = true;
        workout = state;
        replied = true;
    }
    constexpr Step next(uint32_t now, bool allowed) {
        if (!pending) return Wait;
        if (!allowed || failed || now - start >= 2500) {
            pending = false;
            return Stop;
        }
        if (replied && workout == WORKOUT_STATE_ACTIVE && (!activated || now - activation >= 300)) {
            pending = false;
            return Cable;
        }
        if (replied && !activated && workout == WORKOUT_STATE_INACTIVE) {
            activated = true;
            replied = false;
            activation = last = now;
            return Activate;
        }
        if (!sent || now - last >= 250) {
            sent = true;
            last = now;
            return Read;
        }
        return Wait;
    }
};

struct PresetCheck {
    bool pending = false, pounds = false, inverse = false, mountain = false;
    int chains = 0, ecc = 0;
    constexpr bool matches(int inv, int mtn, int c, int e) const {
        const int scale = pounds ? 1 : 100;
        return inv == int(inverse) && mtn == int(mountain) &&
               c == chains * scale && e == ecc * scale;
    }
};
} // namespace voltra
