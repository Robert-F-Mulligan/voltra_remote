#pragma once
#include <stdint.h>
#include "voltra/voltra_protocol.h"

namespace workout {
struct WakeTurn {
    enum Action { Adjust, Wake, Ignore };
    static constexpr uint32_t PAUSE_MS = 200;
    uint32_t last = 0;
    bool consuming = false;

    // Only nonzero encoder batches extend the wake turn. Pulse once at its start.
    constexpr Action consume(uint32_t now, bool loaded, bool dimmed) {
        const bool continuing = consuming && now - last < PAUSE_MS;
        last = now;
        consuming = continuing || (loaded && dimmed);
        return continuing ? Ignore : consuming ? Wake : Adjust;
    }
};

enum class AutoView { Hidden, Waiting, Countdown, Syncing, CheckWeight };

// Local start, preparation and cable reads never request a full-screen view.
// Wait for actual device progress before prompting a pull or showing a count.
constexpr AutoView load_view(bool attention, bool auto_loading, int status, uint32_t age_ms) {
    if (attention) return AutoView::CheckWeight;
    if (!auto_loading) return AutoView::Hidden;
    if (age_ms >= 1200) return age_ms < 6000 ? AutoView::Syncing : AutoView::Hidden;
    if (status == voltra::DIRECT_LOAD_ST_WAITING) return AutoView::Waiting;
    if (status == voltra::DIRECT_LOAD_ST_COUNTDOWN) return AutoView::Countdown;
    return AutoView::Hidden;
}

// Stored as indices so an invalid NVS record cannot select arbitrary duty cycles.
struct Options {
    enum Field { Rest, Idle, Dim, Active, Wake, Speed, Loaded, Haptics, Reverse, Count };
    uint8_t value[Count] = {0, 1, 2, 10, 0, 2, 1, 2, 0};
    static constexpr int maximum(int field) {
        constexpr int limits[] = {4,5,9,10,1,2,2,2,1};
        return limits[field];
    }
    constexpr bool valid() const {
        for (int i = 0; i < Count; ++i) if (value[i] > maximum(i)) return false;
        return true;
    }
    constexpr uint32_t delayMs(bool resting) const {
        constexpr uint32_t rest[] = {0,5000,10000,30000,UINT32_MAX};
        constexpr uint32_t idle[] = {5000,10000,15000,30000,60000,UINT32_MAX};
        return resting ? rest[value[Rest]] : idle[value[Idle]];
    }
    constexpr int percent(bool dim) const {
        return dim ? 5 + 5 * value[Dim] : 50 + 5 * value[Active];
    }
    constexpr uint8_t brightness(bool dim) const { return (percent(dim)*255 + 50)/100; }
    constexpr int step(int accelerated, bool loaded) const {
        if (loaded && value[Loaded] < 2) return value[Loaded];
        return !value[Speed] ? 1 : value[Speed] == 1 && accelerated > 5 ? 5 : accelerated;
    }
};

struct Backlight {
    enum Mode { Busy, Home, Rest } previous = Busy;
    uint32_t since = 0;
    bool dial_wake = false;
    constexpr bool dimmed(const Options &o, Mode mode, uint32_t now, uint32_t idle, bool turned = false) {
        if (mode != previous) {
            previous = mode;
            since = now;
            dial_wake = false;
        }
        if (mode == Busy) return false;
        if (turned) dial_wake = true;
        const uint32_t delay = o.delayMs(mode == Rest);
        if (delay == UINT32_MAX || now - since < delay) return false;
        if (mode == Home) return idle >= delay;
        // Even with immediate rest dimming, allow time to see a dial edit.
        return !dial_wake || idle >= (delay < 10000 ? 10000 : delay);
    }
};

// Fixed-size NVS record. A separate key preserves legacy weight-only presets.
struct Profile {
    uint16_t lb = 0;
    int16_t chains = 0, ecc = 0;
    uint8_t style = 0;
    uint8_t pounds = 0;
    // A zero chain amount has no active style, even when the dial still
    // remembers the last selected curve. Zero is identical in lb and %.
    constexpr bool plain() const { return chains == 0 && ecc == 0; }
    constexpr const char *label() const {
        if (!chains) return ecc ? "ECC" : "lb";
        if (ecc) return style == 2 ? "MTN+" : style == 1 ? "INV+" : "CHN+";
        return style == 2 ? "MTN" : style == 1 ? "INV" : "CHN";
    }
    constexpr void normalize() {
        if (!chains) style = 0;
        if (plain()) pounds = 0;
    }
    constexpr bool canSave(bool units_known, bool amounts_known, bool style_known) const {
        return valid() && (plain() || (units_known && amounts_known && (!chains || style_known)));
    }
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
