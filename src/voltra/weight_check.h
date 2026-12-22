#pragma once
#include <stdint.h>

namespace voltra {

// Only a dedicated base-weight read after the write queue drains counts.
// An async settings echo may briefly contain a value the device later rejects.
struct WeightCheck {
    enum class Action { None, Load, AutoLoad, DirectLoad };
    static constexpr uint32_t grace_ms = 1800;
    int target = -1;
    uint32_t started = 0;
    uint32_t last_poll = 0;
    bool polling = false;
    bool attention = false;
    Action action = Action::None;

    constexpr bool pending() const { return target >= 0; }
    constexpr void begin(int lb, uint32_t now) {
        *this = WeightCheck{};
        target = lb;
        started = last_poll = now;
    }
    constexpr void tick(uint32_t now) {
        if (pending() && now - started >= grace_ms) {
            attention = true;
            action = Action::None; // A late confirmation must never trigger a load.
        }
    }
    constexpr bool poll(uint32_t now) {
        if (!pending() || now - last_poll < (polling ? 600u : 250u)) return false;
        last_poll = now;
        polling = true;
        return true;
    }
    constexpr bool accept(int lb, uint32_t now) {
        if (!pending() || !polling || lb != target) return false;
        tick(now);
        target = -1;
        attention = polling = false;
        return true;
    }
    constexpr Action takeAction(uint32_t now) {
        if (pending()) return Action::None;
        const Action result = now - started < grace_ms ? action : Action::None;
        action = Action::None;
        return result;
    }
};

} // namespace voltra
