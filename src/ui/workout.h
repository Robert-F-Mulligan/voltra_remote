#pragma once
#include <stdint.h>

namespace workout {
struct Rest {
    uint32_t start = 0;
    int weight = 0, reps = 0, set = 0;
    bool running = false;
    constexpr void cancel() {
        running = false;
        reps = 0;
    }
    constexpr void record(int lb, int count, int number) {
        if (count > 0 && lb > 0) {
            weight = lb;
            reps = count;
            set = number;
        }
    }
    constexpr void unloaded(uint32_t now) {
        if (!reps || running) return;
        start = now;
        running = true;
    }
    constexpr uint32_t elapsed(uint32_t now) const {
        return (now - start) / 1000;
    }
    constexpr bool dim(uint32_t now, uint32_t idle) const {
        return running && elapsed(now) >= 30 && idle >= 30000;
    }
};

// Fixed-size NVS record. A separate key preserves legacy weight-only presets.
struct Profile {
    uint16_t lb = 0;
    int16_t chains = 0, ecc = 0;
    uint8_t style = 0;
    uint8_t pounds = 0;
    constexpr bool valid() const {
        return lb >= 5 && lb <= 250 && chains >= 0 && chains <= 200 &&
            ecc >= -200 && ecc <= 200 && style <= 2 && pounds <= 1;
    }
    constexpr int amount(int value, bool want_lb) const {
        if (!lb || want_lb == bool(pounds)) return value;
        const int scale = want_lb ? lb : 100;
        const int divisor = want_lb ? 100 : lb;
        return (value * scale + (value < 0 ? -divisor : divisor) / 2) / divisor;
    }
};
static_assert(sizeof(Profile) == 8);
} // namespace workout
