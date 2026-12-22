#pragma once
#include "cable_check.h"

namespace voltra {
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
