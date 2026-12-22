// These checks compile with either the native test suite or the ESP32 compiler.
#include "ui/workout.h"
#include "voltra/cable_check.h"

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

constexpr bool countUp(uint32_t start) {
    workout::Rest rest;
    rest.unloaded(start);
    if (rest.running) return false;
    rest.record(120, 9, 3);
    rest.record(120, 10, 3);
    rest.unloaded(start);
    if (!rest.running || rest.reps != 10 || rest.set != 3 || rest.elapsed(start + 999)) return false;
    if (rest.dim(start + 29999, 35000) || !rest.dim(start + 30000, 30000)) return false;
    if (rest.dim(start + 31000, 50)) return false;
    rest.unloaded(start + 60000);
    if (rest.elapsed(start + 84000) != 84 || rest.elapsed(start + 600000) != 600) return false;
    rest.cancel();
    rest.unloaded(start + 700000);
    return !rest.running && !rest.dim(start + 700000, 60000);
}
static_assert(countUp(0));
static_assert(countUp(0xffffff00u));

constexpr workout::Profile mountain{120, 15, -20, 2, 0};
constexpr workout::Profile inverse{80, 12, -16, 1, 1};
static_assert(mountain.valid() && inverse.valid());
static_assert(mountain.amount(mountain.chains, true) == 18);
static_assert(mountain.amount(mountain.ecc, true) == -24);
static_assert(inverse.amount(inverse.ecc, false) == -20);
static_assert(inverse.amount(inverse.chains, true) == 12);
static_assert(!workout::Profile{}.valid());
static_assert(!workout::Profile{100, 0, 0, 3, 1}.valid());
