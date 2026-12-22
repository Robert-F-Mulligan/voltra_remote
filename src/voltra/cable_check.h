#pragma once
#include "voltra_protocol.h"

namespace voltra {
struct CableCheck {
    enum Decision { Wait, Stop, Plain, Direct, Auto };
    static constexpr uint32_t timeout = 900;
    static constexpr uint32_t gesture_ms = 4000;
    static constexpr bool expired(uint32_t now, uint32_t requested) {
        return now - requested >= gesture_ms;
    }
    uint32_t started = 0;
    bool active = false, automatic = false, direct = false;
    Decision result = Wait;

    constexpr bool pending() const { return active; }
    constexpr void begin(uint32_t now, bool hold, bool bypass) {
        *this = {now, true, hold, bypass, Wait};
    }
    constexpr void reply(uint32_t now, int rest, int position, int mode) {
        if (!active || now - started >= timeout || result != Wait) return;
        const int low = mode & 0xff;
        if (rest < 0 || position < 0 || rest == 65535 || position == 65535 ||
            (low != FITNESS_MODE_UNLOADED && low != FITNESS_MODE_STRENGTH_READY))
            result = Stop;
        else if (automatic) result = direct ? Direct : Auto;
        else result = cable_pulled_out(position, rest) ? Direct : Plain;
    }
    constexpr Decision take(uint32_t now, bool allowed) {
        if (!active) return Wait;
        if (!allowed || now - started >= timeout) result = Stop;
        if (result != Wait) active = false;
        return result;
    }
};
} // namespace voltra
