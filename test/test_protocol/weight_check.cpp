// Compile-time tests run with either the host or the ESP32 toolchain.
#include "voltra/weight_check.h"
using voltra::WeightCheck;
using Action = WeightCheck::Action;

constexpr bool quick_confirmation(Action action) {
    WeightCheck w;
    w.begin(120, 100);
    w.action = action;
    if (w.accept(120, 101) || w.poll(349) || !w.poll(350)) return false;
    if (w.accept(110, 360) || w.takeAction(361) != Action::None) return false;
    if (w.poll(949) || !w.poll(950) || !w.accept(120, 970)) return false;
    return !w.pending() && !w.attention && w.takeAction(980) == action &&
           w.takeAction(981) == Action::None;
}
static_assert(quick_confirmation(Action::Load));
static_assert(quick_confirmation(Action::AutoLoad));
static_assert(quick_confirmation(Action::DirectLoad));
static_assert(quick_confirmation(Action::None));

constexpr bool timeout(uint32_t start) {
    WeightCheck w;
    w.begin(115, start);
    w.action = Action::AutoLoad;
    w.tick(start + 1799);
    if (w.attention) return false;
    w.tick(start + 1800);
    if (!w.attention || w.action != Action::None || !w.poll(start + 2000)) return false;
    if (!w.accept(115, start + 2100)) return false;
    return !w.attention && !w.pending() && w.takeAction(start + 2110) == Action::None;
}
static_assert(timeout(0));
static_assert(timeout(0xffffff00u));

constexpr bool replace_and_cancel() {
    WeightCheck w;
    w.begin(110, 0);
    w.action = Action::Load;
    w.poll(300);
    w.begin(125, 320);
    if (w.action != Action::None || w.accept(125, 330)) return false;
    if (!w.poll(600) || w.accept(110, 650)) return false;
    w.action = Action::AutoLoad;
    w = {};
    return !w.pending() && !w.accept(125, 700) && w.takeAction(730) == Action::None;
}
static_assert(replace_and_cancel());

constexpr bool deadline_race() {
    WeightCheck w;
    w.begin(120, 0);
    w.action = Action::Load;
    w.poll(300);
    return w.accept(120, 1799) && w.takeAction(1800) == Action::None;
}
static_assert(deadline_race());
