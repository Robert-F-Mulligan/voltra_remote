// These checks compile with either the native test suite or the ESP32 compiler.
#include <string_view>
#include "ui/workout.h"
#include "voltra/preparation.h"

using workout::AutoView;
using workout::load_view;
// Local checks stay inline, including the old 250 ms transition point.
static_assert(load_view(false, false, -1, 250) == AutoView::Hidden);
static_assert(load_view(false, false, -1, 1500) == AutoView::Hidden);
static_assert(load_view(false, true, -1, 100) == AutoView::Hidden);
static_assert(load_view(false, true, voltra::DIRECT_LOAD_ST_WAITING, 50) == AutoView::Waiting);
static_assert(load_view(false, true, voltra::DIRECT_LOAD_ST_COUNTDOWN, 30) == AutoView::Countdown);
static_assert(load_view(false, true, voltra::DIRECT_LOAD_ST_COUNTDOWN, 1200) == AutoView::Syncing);
static_assert(load_view(false, true, -1, 6000) == AutoView::Hidden);
static_assert(load_view(true, true, voltra::DIRECT_LOAD_ST_WAITING, 0) == AutoView::CheckWeight);
using voltra::CableCheck;
constexpr CableCheck::Decision choose(int rest, int position, int mode, bool hold = false) {
    CableCheck c;
    c.begin(10, hold, false);
    c.reply(25, rest, position, mode);
    return c.take(30, true);
}
static_assert(choose(50, 59, 0) == CableCheck::Plain);
static_assert(choose(50, 60, 4) == CableCheck::Direct);
static_assert(choose(0, 60, 0, true) == CableCheck::Auto);
static_assert(choose(-1, 20, 0) == CableCheck::Stop);
static_assert(choose(0, 65535, 0) == CableCheck::Stop);
static_assert(choose(0, 10, 5) == CableCheck::Stop);
static_assert(choose(0, 10, 1) == CableCheck::Stop);
static_assert(choose(0, 10, 0x23) == CableCheck::Stop);

constexpr bool timeoutAndCancel(uint32_t start) {
    CableCheck c;
    c.begin(start, false, false);
    if (c.take(start + 899, true) != CableCheck::Wait) return false;
    if (c.take(start + 900, true) != CableCheck::Stop || c.pending()) return false;
    c.reply(start + 920, 0, 5, 0);
    if (c.take(start + 930, true) != CableCheck::Wait) return false;
    c.begin(start, true, false);
    c.reply(start + 150, 0, 60, 0);
    if (c.take(start + 151, false) != CableCheck::Stop) return false;
    return c.take(start + 152, true) == CableCheck::Wait;
}
static_assert(!CableCheck::expired(3999, 0));
static_assert(CableCheck::expired(4000, 0));
static_assert(CableCheck::expired(3744, 0xffffff00u));
static_assert(timeoutAndCancel(0));
static_assert(timeoutAndCancel(0xffffff00u));

using workout::Options;
using Light = workout::Backlight;
constexpr bool displayTest(uint32_t start) {
    Options o;
    Light b;
    if (b.dimmed(o, Light::Busy, start, 90000)) return false;
    if (b.dimmed(o, Light::Home, start + 1, 80000)) return false;
    if (b.dimmed(o, Light::Home, start + 10000, 90000)) return false;
    if (!b.dimmed(o, Light::Home, start + 10001, 90000)) return false;
    if (b.dimmed(o, Light::Home, start + 10100, 0)) return false;
    if (!b.dimmed(o, Light::Rest, start + 10200, 100)) return false;
    if (b.dimmed(o, Light::Rest, start + 10300, 0, true)) return false;
    if (!b.dimmed(o, Light::Rest, start + 20300, 10000)) return false;
    if (b.dimmed(o, Light::Busy, start + 20400, 20000)) return false;
    o.value[Options::Rest] = 1;
    if (b.dimmed(o, Light::Rest, start + 20500, 20000)) return false;
    if (!b.dimmed(o, Light::Rest, start + 25500, 25000)) return false;
    o.value[Options::Rest] = 4;
    o.value[Options::Idle] = 5;
    if (b.dimmed(o, Light::Rest, start + 25600, 25000)) return false;
    b.dimmed(o, Light::Home, start + 25700, 25000);
    return o.valid() && !b.dimmed(o, Light::Home, start + 200000, 150000);
}
static_assert(displayTest(0));
static_assert(displayTest(0xffffff00u));
constexpr bool controls() {
    Options o;
    if (o.step(10,true) != 1 || o.step(10,false) != 10 || o.brightness(true) != 38) return false;
    o.value[Options::Loaded] = 0;
    if (o.step(1,true) != 0) return false;
    o.value[Options::Speed] = 1;
    if (o.step(10,false) != 5) return false;
    o.value[Options::Speed] = 0;
    if (o.step(10,false) != 1) return false;
    o.value[Options::Dim] = 100;
    return !o.valid();
}
static_assert(controls());

using Prep = voltra::Preparation;
constexpr bool cold(uint32_t start, bool hold) {
    Prep p;
    p.begin(start, 45, hold, false);
    p.reply(45, 1, 0);
    if (p.next(start,true) != Prep::Read) return false;
    p.reply(45,0,0);
    if (p.next(start+50,true) != Prep::Activate) return false;
    if (p.next(start+60,true) != Prep::Wait) return false;
    if (p.next(start+300,true) != Prep::Read) return false;
    p.reply(45,1,0);
    if (p.next(start+349,true) != Prep::Wait) return false;
    if (p.next(start+350,true) != Prep::Cable || p.automatic != hold) return false;
    return p.next(start+351,true) == Prep::Wait;
}
static_assert(cold(0,false));
static_assert(cold(100,true));
static_assert(cold(0xffffff00u,false));
constexpr Prep::Step ready(int lb, int workout, int mode, bool allowed = true, uint32_t now = 100) {
    Prep p;
    p.begin(0, 45, false, false);
    p.next(0,true);
    p.reply(lb,workout,mode);
    return p.next(now,allowed);
}
static_assert(ready(45,1,0) == Prep::Cable);
static_assert(ready(50,1,0) == Prep::Stop);
static_assert(ready(45,1,5) == Prep::Stop);
static_assert(ready(45,1,1) == Prep::Stop);
static_assert(ready(45,1,0,false) == Prep::Stop);
static_assert(ready(45,1,0,true,2500) == Prep::Stop);
static_assert(ready(45,2,0) == Prep::Stop);
constexpr voltra::PresetCheck preset{true,false,false,true,15,-10};
static_assert(preset.matches(0,1,1500,-1000));
static_assert(!preset.matches(1,0,1500,-1000));
static_assert(!preset.matches(0,1,1500,-999));
static_assert(!preset.matches(0,1,0,-1000));
static_assert(voltra::PresetCheck{true,true,true,false,30,-4}.matches(1,0,30,-4));

// A saved inverse selection with zero amount should display as plain weight
// even before normalizing the record from storage.
constexpr workout::Profile saved45{45, 0, 0, 1, 0};
static_assert(std::string_view(saved45.label()) == "lb");
static_assert(std::string_view(workout::Profile{45, 0, 0, 2, 1}.label()) == "lb");
static_assert(std::string_view(workout::Profile{45, 0, 10, 1, 0}.label()) == "ECC");
static_assert(std::string_view(workout::Profile{100, 15, 0, 1, 0}.label()) == "INV");

constexpr bool plainPreset(uint8_t previous_style, uint8_t pounds) {
    workout::Profile p{100, 0, 0, previous_style, pounds};
    if (!p.canSave(false, false, false)) return false;
    p.normalize();
    return p.valid() && p.plain() && p.lb == 100 && p.style == 0 &&
           p.amount(p.chains, false) == 0 && p.amount(p.ecc, true) == 0;
}
static_assert(plainPreset(0, 0));
static_assert(plainPreset(1, 1));
static_assert(plainPreset(2, 0));
static_assert(!workout::Profile{}.canSave(false, false, false));
static_assert(!workout::Profile{100, 10, 0, 1, 0}.canSave(true, true, false));
static_assert(workout::Profile{100, 0, -10, 0, 0}.canSave(true, true, false));

constexpr workout::Profile mountain{120, 15, -20, 2, 0};
constexpr workout::Profile inverse{80, 12, -16, 1, 1};
static_assert(mountain.valid() && inverse.valid());
static_assert(mountain.amount(mountain.chains, true) == 18);
static_assert(mountain.amount(mountain.ecc, true) == -24);
static_assert(inverse.amount(inverse.ecc, false) == -20);
static_assert(inverse.amount(inverse.chains, true) == 12);
static_assert(!workout::Profile{}.valid());
static_assert(!workout::Profile{100, 0, 0, 3, 1}.valid());

constexpr bool stop_requires_readback() {
    voltra::StopCheck stop;
    stop.begin();
    stop.reply(0, true); // stale before transmission
    if (stop.confirmed) return false;
    stop.sent(false);
    stop.reply(0, true);
    if (stop.confirmed) return false;
    for (int mode : {-1, 1, 4, 5, 0x23, 0x26, 0x27}) {
        stop.sent(true);
        stop.reply(0, false); // ordinary poll or async echo
        if (stop.confirmed) return false;
        stop.reply(mode, true);
        if (stop.confirmed || !stop.blocked()) return false;
    }
    stop.finish(false);
    if (!stop.blocked() || !stop.failed) return false;
    stop.begin();
    stop.sent(true);
    stop.reply(0, true);
    return stop.confirmed && !stop.failed;
}
static_assert(stop_requires_readback());
static_assert(voltra::voltra_auto_loading(0x23, 11) && voltra::voltra_auto_loading(0x23, 12));
static_assert(voltra::LoadTarget{45}.matches(45, 200));
static_assert(!voltra::LoadTarget{45}.matches(100, 200));
static_assert(!voltra::LoadTarget{45}.matches(45, 40));
static_assert(!voltra::LoadTarget{}.matches(-1, 200));

constexpr bool wake_rotation(uint32_t t) {
    using Turn = workout::WakeTurn;
    Turn turn;
    return turn.consume(t, false, true) == Turn::Adjust &&
           turn.consume(t + 25, true, true) == Turn::Wake &&
           turn.consume(t + 50, true, true) == Turn::Ignore &&
           turn.consume(t + 249, true, false) == Turn::Ignore &&
           turn.consume(t + 448, true, false) == Turn::Ignore &&
           turn.consume(t + 648, true, false) == Turn::Adjust &&
           turn.consume(t + 673, true, false) == Turn::Adjust &&
           turn.consume(t + 10673, true, true) == Turn::Wake;
}
static_assert(wake_rotation(1000));
static_assert(wake_rotation(0xfffffff0u));

static_assert(voltra::trigger_allowed(voltra::WORKOUT_STATE_ACTIVE, 0, -1, false));
static_assert(!voltra::trigger_allowed(voltra::WORKOUT_STATE_INACTIVE, 0, -1, false));
static_assert(voltra::trigger_allowed(voltra::WORKOUT_STATE_ACTIVE, 0x23, 11, true));
static_assert(voltra::trigger_allowed(voltra::WORKOUT_STATE_ACTIVE, 0x23, 12, true));
static_assert(!voltra::trigger_allowed(voltra::WORKOUT_STATE_INACTIVE, 0x23, 12, true));
static_assert(!voltra::trigger_allowed(voltra::WORKOUT_STATE_ACTIVE, 0, 12, true));
static_assert(!voltra::trigger_allowed(voltra::WORKOUT_STATE_ACTIVE, 0x23, 13, true));
static_assert(!voltra::trigger_allowed(voltra::WORKOUT_STATE_ACTIVE, 0x23, -1, true));
