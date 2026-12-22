#include "ui.h"

#include <Arduino.h>
#include <Preferences.h>
#include <lvgl.h>
#include <esp_app_desc.h>

#include <algorithm>
#include <vector>

#include "hw/battery.h"
#include "hw/display.h"
#include "ui/workout.h"
#include "hw/haptics.h"
#include "hw/knob.h"
#include "ui/knob_step.h"
#include "voltra/voltra_client.h"

// Arduino.h defines a global `class Client` (the network stream base), so the
// Voltra client gets an alias rather than a plain using-declaration.
using VClient = voltra::Client;
using voltra::ConnState;
using voltra::DeviceState;
using voltra::FoundDevice;

namespace {

// Offline development build: all BLE control paths are disabled.
#define VOLTRA_UI_DEMO 0

// ---------------------------------------------------------------------------
// Palette
// ---------------------------------------------------------------------------
#define C_BG       lv_color_hex(0x080d18)
#define C_CARD     lv_color_hex(0x172337)
#define C_TRACK    lv_color_hex(0x28364b)
#define C_TEXT     lv_color_hex(0xf8fafc)
#define C_MUTED    lv_color_hex(0x94a3b8)
#define C_UNLOADED lv_color_hex(0x3b82f6)
#define C_LOADED   lv_color_hex(0xc6fe28)
// Keep the configured weight legible before loading; state is also shown in text.
#define C_IDLE_NUM  C_TEXT
#define C_IDLE_RING lv_color_hex(0x6b7280)
#define C_CHAINS   lv_color_hex(0x4ed8d0)
#define C_ECC      lv_color_hex(0xffae72)
#define C_ECC_NEG  lv_color_hex(0x8ab4ff)
#define C_WARN     lv_color_hex(0xf59e0b)
#define C_DANGER   lv_color_hex(0xef4444)
// Same colours as text for label recolour markup ("#rrggbb text#").
#define C_BT_HEX    "3b82f6"
#define C_WHITE_HEX "f8fafc"

// Accessory icons in font_icons_26 (drawn by tools/gen_icons.py after the Voltra's own).
#define ICON_ECCENTRIC "\xEE\x80\x80"   // U+E000
#define ICON_CHAINS    "\xEE\x80\x81"   // U+E001
#define ICON_INVERSE   "\xEE\x80\x82"   // U+E002
#define ICON_MOUNTAIN  "\xEE\x80\x83"   // U+E003
#define ICON_SETTINGS  "\xEE\x80\x84"   // U+E004

// Knob stepping (fine/coarse selection and snapping) lives in ui/knob_step.h.
using knobstep::apply_step;
constexpr int STEP_COARSE_LB = knobstep::STEP_COARSE_LB;

constexpr uint32_t SEND_DEBOUNCE_MS = 150;
constexpr uint32_t EDIT_HOLD_MS = 900;
// Long enough to cover the client re-issuing the command while the Voltra steps
// through its intermediate state, so the screen says "LOADING..." rather than
// flicking back to unloaded mid-sequence.
constexpr uint32_t TOGGLE_PENDING_MS = 5000;
constexpr uint32_t AUTO_LOAD_PENDING_MS = voltra::CableCheck::gesture_ms;
// Bridge brief telemetry gaps without keeping stale countdown/force values visible.
constexpr uint32_t AUTO_LOAD_RECOVERY_MS = 6000;

enum class AutoView { Hidden, Starting, Waiting, Countdown, Syncing, Preparing, Cable, CheckWeight };

enum class Screen { Options, Main, Settings, AdjustChains, AdjustEcc, Connect, DropSets, Features };

/**
 * Chains, inverse chains and mountain are one accessory in three styles: the Voltra
 * keeps a single amount (the chains percentage) and two flags pick the style, so only
 * one of them can be on at a time.
 */
enum class ChainStyle { Chains, Inverse, Mountain };

/** Rows of the settings menu, stored in each row's user data. */
enum SettingsRow : intptr_t {
    ROW_CHAINS = 1,
    ROW_INVERSE,
    ROW_ECCENTRIC,
    ROW_MOUNTAIN,
    ROW_CLOSE,
    ROW_FEATURES,
};

struct Ui {
    // main
    lv_obj_t *scr_main = nullptr;
    lv_obj_t *unload_touch_layer = nullptr; // Global transparent touch target while loaded.
    lv_obj_t *arc_weight = nullptr;
    lv_obj_t *btn_top = nullptr;
    lv_obj_t *lbl_top = nullptr;
    lv_obj_t *lbl_reps = nullptr;
    // big set / rep counters, shown instead of the bubbles while a set is under way
    lv_obj_t *lbl_set_cap = nullptr, *lbl_set_num = nullptr;
    lv_obj_t *lbl_rep_cap = nullptr, *lbl_rep_num = nullptr;
    // before the first rep: three dots pulsing left to right, as on the Voltra
    lv_obj_t *rep_dots = nullptr;
    lv_obj_t *rep_dot[3] = {};
    bool rep_dots_running = false;
    lv_obj_t *btn_center = nullptr;
    lv_obj_t *hold_progress = nullptr;
    lv_obj_t *lbl_weight = nullptr;
    lv_obj_t *lbl_unit = nullptr;
    lv_obj_t *row_weight = nullptr;      // the weight number and its unit
    lv_obj_t *lbl_link = nullptr;        // "Not Connected" / "Connecting..." in place of the weight
    lv_obj_t *lbl_state = nullptr;
    lv_obj_t *countdown_overlay = nullptr;
    lv_obj_t *countdown_number = nullptr;
    lv_obj_t *countdown_caption = nullptr;
    lv_obj_t *auto_ring = nullptr;
    lv_obj_t *auto_cancel = nullptr;
    lv_obj_t *auto_cancel_label = nullptr;
    lv_obj_t *auto_target = nullptr;
    lv_obj_t *set_connection = nullptr;
    int auto_target_lb = -1;
    AutoView auto_view = AutoView::Hidden;
    int auto_seconds = -1;
    bool auto_set_preview = false; // Keep workout layout from engagement until the first active set.
    bool auto_dismissed = false;
    bool compact_set = false;
    bool counters_raised = false;
    bool editing_shown = false;
    lv_obj_t *btn_gear = nullptr;
    lv_obj_t *lbl_gear = nullptr;
    // active accessories either side of the settings button: eccentric left, chain style right
    struct Chip {
        lv_obj_t *btn = nullptr;
        lv_obj_t *icon = nullptr;
        lv_obj_t *primary = nullptr;     // in the unit the Voltra is set to show first
        lv_obj_t *secondary = nullptr;   // the other unit, muted
    };
    Chip chip_ecc, chip_chain;

    // Two local profiles. A legacy slot holds only the base weight.
    struct Preset {
        lv_obj_t *btn = nullptr;
        lv_obj_t *value = nullptr;
        lv_obj_t *unit = nullptr;
        int lb = 0;   // 0 = empty
        workout::Profile profile;
    };
    Preset presets[2];
    lv_obj_t *lbl_kbat = nullptr;
    int knob_pct = -1;
    workout::Backlight backlight;
    uint8_t brightness = 255;
    bool dimmed = false, preview = false, reset_preview = false;
    uint32_t preview_at = 0;
    workout::Options options, draft;
    int page = 0, field = 0;
    lv_obj_t *scr_options = nullptr, *tabs[3] = {}, *option_rows[5] = {}, *option_values[5] = {};
    char result[48] = {};
    bool confirm_load = false;
    uint8_t version_page = 0;
    int history = 0;
    lv_obj_t *check_weight = nullptr, *check_caption = nullptr;
    int check_actual = -1;
    uint32_t notice_start = 0;
    const char *notice = nullptr;

    // settings menu: one bubble per accessory
    lv_obj_t *scr_settings = nullptr;
    struct Bubble {
        lv_obj_t *btn = nullptr;
        lv_obj_t *icon = nullptr;
        lv_obj_t *title = nullptr;
        lv_obj_t *value = nullptr;
    };
    Bubble bub_ecc, bub_chains, bub_mountain, bub_inverse;
    lv_obj_t *btn_settings_done = nullptr;
    lv_obj_t *scr_features = nullptr;
    lv_obj_t *btn_drop_toggle = nullptr;
    lv_obj_t *lbl_drop_toggle = nullptr;
    lv_obj_t *btn_home_drop = nullptr;
    bool drop_enabled = false; // planner only; never executes drops

    // adjust
    lv_obj_t *scr_adjust = nullptr;
    lv_obj_t *arc_adj = nullptr;
    lv_obj_t *lbl_adj_title = nullptr;
    lv_obj_t *btn_adj_center = nullptr;
    lv_obj_t *lbl_adj_val = nullptr;
    lv_obj_t *lbl_adj_unit = nullptr;
    lv_obj_t *lbl_adj_range = nullptr;
    lv_obj_t *btn_done = nullptr;
    lv_obj_t *btn_adj_reset = nullptr;
    lv_obj_t *btn_mountain = nullptr;
    lv_obj_t *lbl_mountain = nullptr;
    ChainStyle before_mountain = ChainStyle::Chains;

    // Offline drop-set planner: configuration and preview only, no BLE actions.
    lv_obj_t *scr_drops = nullptr;
    lv_obj_t *lbl_drop_pct = nullptr;
    lv_obj_t *lbl_drop_count = nullptr;
    lv_obj_t *lbl_drop_preview = nullptr;
    lv_obj_t *btn_drop_pct = nullptr;
    lv_obj_t *btn_drop_count = nullptr;
    int drop_pct = 20;     // 5..50 percent of preceding step
    int drop_count = 3;    // 1..5 drops
    bool editing_drop_pct = true;

    // connect
    lv_obj_t *scr_connect = nullptr;
    lv_obj_t *lbl_conn_status = nullptr;
    lv_obj_t *spinner = nullptr;
    lv_obj_t *list = nullptr;
    lv_obj_t *btn_close = nullptr;

    Screen screen = Screen::Main;
    Screen adj_return = Screen::Settings;   // where the dial screen's Done goes back to

    // local (dial-edited) values
    int weight = 45;
    // Accessory amounts in the unit the Voltra is set to (see lb_mode()): percent of the
    // base weight, or pounds.
    int chains = 0;            // shared by chains, inverse chains and mountain
    int ecc = 0;
    int last_display = -2;     // Voltra lb/% setting the values above were taken in
    ChainStyle style = ChainStyle::Chains;       // what the amount currently drives
    ChainStyle adj_style = ChainStyle::Chains;   // which style the dial screen edits
    bool w_dirty = false, c_dirty = false, e_dirty = false;
    bool style_dirty = false;  // send the style flags along with the next amount
    uint32_t w_changed = 0, c_changed = 0, e_changed = 0;
    uint32_t editing_until = 0;
    uint32_t toggle_pending_until = 0;
    bool toggle_target_loaded = false;
    // Auto load was just requested: show it until the Voltra reports its own progress.
    uint32_t auto_load_pending_until = 0;
    // A set is under way: loaded and the cable has moved since the last rest.
    bool set_active = false;

    knobstep::RateTracker knob_rate;

    uint32_t last_state_version = 0xFFFFFFFF;
    uint32_t last_dev_version = 0xFFFFFFFF;
    uint32_t last_kbat_ms = 0;
    DeviceState st;
    std::vector<FoundDevice> devs;
} ui;

void feedback(uint8_t effect)
{
    const int intensity = ui.options.value[workout::Options::Haptics];
    if (!intensity) return;
    if (intensity == 1) {
        if (effect == 1) effect = 26;
        else if (effect == 10) effect = 12;
        else if (effect == 47) effect = 15;
        else if (effect == 26) effect = 27;
    }
    haptics_play(effect);
}

int clampi(int v, int lo, int hi) { return v < lo ? lo : (v > hi ? hi : v); }


/** Weight ceiling: the Voltra's own max-weight setting (230 lb until it is read). */
int weight_max()
{
    return ui.st.max_weight > voltra::MIN_TARGET_LB ? ui.st.max_weight : voltra::DEFAULT_MAX_TARGET_LB;
}

/**
 * The Voltra's own lb/% setting decides the unit accessories are dialled and stored in:
 * it keeps the chosen unit authoritative and derives the other, so the knob works in the
 * same unit and shows the other alongside.
 */
bool lb_mode() { return ui.st.accessory_lb(); }
const char *accessory_unit() { return ui.st.accessory_unit(); }

/** Pound equivalent of a percentage of the current base weight, for display only. */
int pct_to_lb(int pct) { return (ui.weight * pct) / 100; }

/** Accessory amount (in the Voltra's unit) as percent and as pounds. */
int amount_pct(int v)
{
    if (!lb_mode()) return v;
    if (ui.weight <= 0) return 0;
    return (v * 100 + (v >= 0 ? ui.weight / 2 : -ui.weight / 2)) / ui.weight;
}
int amount_lb(int v) { return lb_mode() ? v : pct_to_lb(v); }

// Limits are percentages on the device; in pound mode they apply to the current base weight.
int chains_max() { return lb_mode() ? pct_to_lb(ui.st.max_chains_pct) : ui.st.max_chains_pct; }
int ecc_max() { return lb_mode() ? pct_to_lb(ui.st.max_ecc_pct) : ui.st.max_ecc_pct; }

/** An amount in the Voltra's unit, e.g. "25%", "+6 lb". */
void format_amount(char *buf, size_t n, int v, bool signed_value)
{
    if (lb_mode()) snprintf(buf, n, signed_value ? "%+d lb" : "%d lb", v);
    else snprintf(buf, n, signed_value ? "%+d%%" : "%d%%", v);
}

/** Fill a chip's two value lines: the Voltra's unit on top, the other below. */
void set_chip_values(Ui::Chip &c, int v, bool signed_value)
{
    char p[12], lb[12];
    snprintf(p, sizeof(p), signed_value ? "%+d%%" : "%d%%", amount_pct(v));
    snprintf(lb, sizeof(lb), signed_value ? "%+d lb" : "%d lb", amount_lb(v));
    lv_label_set_text(c.primary, lb_mode() ? lb : p);
    lv_label_set_text(c.secondary, lb_mode() ? p : lb);
}

/** Amount a given chain style is set to: the shared amount if it is the live style, else 0. */
int style_amount(ChainStyle s) { return ui.style == s ? ui.chains : 0; }

const char *style_name(ChainStyle s)
{
    switch (s) {
        case ChainStyle::Inverse: return "Inverse Chains";
        case ChainStyle::Mountain: return "Mountain";
        default: return "Chains";
    }
}

lv_color_t style_colour(ChainStyle s) { return s == ChainStyle::Mountain ? C_WARN : s == ChainStyle::Inverse ? lv_color_hex(0x8b5cf6) : C_CHAINS; }

/** Style the device flags describe. Both flags set is not a state the Voltra's UI makes. */
ChainStyle device_style(const DeviceState &st)
{
    if (st.mountain == 1) return ChainStyle::Mountain;
    if (st.inverse_chains == 1) return ChainStyle::Inverse;
    return ChainStyle::Chains;
}

void show(Screen s)
{
    ui.screen = s;
    lv_obj_t *scr = ui.scr_main;
    if (s == Screen::Options) scr = ui.scr_options;
    if (s == Screen::Settings) scr = ui.scr_settings;
    if (s == Screen::AdjustChains || s == Screen::AdjustEcc) scr = ui.scr_adjust;
    if (s == Screen::Connect) scr = ui.scr_connect;
    if (s == Screen::DropSets) scr = ui.scr_drops;
    if (s == Screen::Features) scr = ui.scr_features;
    lv_scr_load_anim(scr, LV_SCR_LOAD_ANIM_FADE_IN, 120, 0, false);
}

// ---------------------------------------------------------------------------
// Widget helpers
// ---------------------------------------------------------------------------
lv_obj_t *make_screen()
{
    lv_obj_t *scr = lv_obj_create(nullptr);
    lv_obj_remove_style_all(scr);
    lv_obj_set_size(scr, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_color(scr, C_BG, 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_clear_flag(scr, LV_OBJ_FLAG_SCROLLABLE);
    return scr;
}

lv_obj_t *make_label(lv_obj_t *parent, const lv_font_t *font, lv_color_t color, const char *text)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, color, 0);
    lv_label_set_text(l, text);
    return l;
}

lv_obj_t *make_ring(lv_obj_t *parent, lv_color_t color)
{
    lv_obj_t *arc = lv_arc_create(parent);
    lv_obj_remove_style(arc, nullptr, LV_PART_KNOB);
    lv_obj_clear_flag(arc, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_size(arc, 344, 344);
    lv_obj_center(arc);
    lv_arc_set_bg_angles(arc, 135, 405);
    lv_arc_set_rotation(arc, 0);
    lv_obj_set_style_arc_width(arc, 11, LV_PART_MAIN);
    lv_obj_set_style_arc_width(arc, 11, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(arc, C_TRACK, LV_PART_MAIN);
    lv_obj_set_style_arc_color(arc, color, LV_PART_INDICATOR);
    lv_obj_set_style_arc_rounded(arc, true, LV_PART_MAIN);
    lv_obj_set_style_arc_rounded(arc, true, LV_PART_INDICATOR);
    return arc;
}

lv_obj_t *make_flat_button(lv_obj_t *parent, int w, int h)
{
    lv_obj_t *b = lv_btn_create(parent);
    lv_obj_remove_style_all(b);
    lv_obj_set_size(b, w, h);
    lv_obj_set_style_radius(b, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(b, lv_color_white(), LV_STATE_PRESSED);
    lv_obj_set_style_bg_opa(b, LV_OPA_10, LV_STATE_PRESSED);
    lv_obj_add_flag(b, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_clear_flag(b, LV_OBJ_FLAG_SCROLLABLE);
    return b;
}

lv_obj_t *make_pill_button(lv_obj_t *parent, int w, int h, lv_color_t border, const char *text, lv_obj_t **out_label)
{
    lv_obj_t *b = lv_btn_create(parent);
    lv_obj_remove_style_all(b);
    lv_obj_set_size(b, w, h);
    lv_obj_set_style_radius(b, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(b, C_CARD, 0);
    lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(b, border, 0);
    lv_obj_set_style_border_width(b, 2, 0);
    lv_obj_set_style_bg_color(b, border, LV_STATE_PRESSED);
    lv_obj_set_style_bg_opa(b, LV_OPA_40, LV_STATE_PRESSED);
    lv_obj_add_flag(b, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_clear_flag(b, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_t *l = make_label(b, &font_poppins_14, C_TEXT, text);
    lv_obj_center(l);
    if (out_label) *out_label = l;
    return b;
}

/**
 * The Done / Close button of a sub-screen, in the gap at the bottom of the ring. Sized
 * for a thumb: the whole pill is the touch target, plus a margin around it.
 */
lv_obj_t *make_action_button(lv_obj_t *parent, const char *text)
{
    lv_obj_t *label = nullptr;
    lv_obj_t *b = make_pill_button(parent, 140, 46, C_MUTED, text, &label);
    lv_obj_set_style_text_font(label, &font_poppins_18, 0);
    lv_obj_set_style_text_letter_space(label, 1, 0);
    lv_obj_align(b, LV_ALIGN_CENTER, 0, 134);
    lv_obj_set_ext_click_area(b, 10);
    return b;
}

/** Big number with a small unit tucked against its baseline, as one auto-sized row. */
lv_obj_t *make_value_row(lv_obj_t *parent, const lv_font_t *big, lv_obj_t **num, lv_obj_t **unit)
{
    lv_obj_t *row = lv_obj_create(parent);
    lv_obj_remove_style_all(row);
    lv_obj_set_size(row, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(row, 6, 0);
    lv_obj_clear_flag(row, LV_OBJ_FLAG_CLICKABLE);
    *num = make_label(row, big, C_TEXT, "--");
    *unit = make_label(row, &font_poppins_22, C_MUTED, "lb");
    // Lift the unit so it sits on the number's baseline: the row aligns label bottoms,
    // and the big number's box extends base_line px below its baseline.
    lv_obj_set_style_pad_bottom(*unit, big->base_line - 1, 0);
    return row;
}

// ---------------------------------------------------------------------------
// Sending edits to the device
// ---------------------------------------------------------------------------
void mark_weight_changed()
{
    uint32_t now = millis();
    ui.w_dirty = true;
    ui.w_changed = now;
    ui.editing_until = now + EDIT_HOLD_MS;
}

void mark_chains_changed();
void mark_ecc_changed();

/**
 * Set the target weight from the knob side (dial or preset). It is sent after the usual
 * debounce, and chains / eccentric are pulled inside the limits the new weight allows.
 * @return false if the weight did not change.
 */
bool set_weight(int lb)
{
    const int v = clampi(lb, voltra::MIN_TARGET_LB, weight_max());
    if (v == ui.weight) return false;
    ui.weight = v;
    mark_weight_changed();
    int cm = chains_max();
    if (ui.chains > cm) { ui.chains = cm; mark_chains_changed(); }
    int em = ecc_max();
    if (ui.ecc > em) { ui.ecc = em; mark_ecc_changed(); }
    if (ui.ecc < -em) { ui.ecc = -em; mark_ecc_changed(); }
    return true;
}

void mark_chains_changed()
{
    uint32_t now = millis();
    ui.c_dirty = true;
    ui.c_changed = now;
    ui.editing_until = now + EDIT_HOLD_MS;
}

void mark_ecc_changed()
{
    uint32_t now = millis();
    ui.e_dirty = true;
    ui.e_changed = now;
    ui.editing_until = now + EDIT_HOLD_MS;
}

void flush_pending(uint32_t now)
{
#if VOLTRA_UI_DEMO
    // Local edits only. Never transmit commands to a resistance device.
    (void)now;
    return;
#endif
    VClient &c = VClient::instance();
    if (ui.w_dirty && now - ui.w_changed >= SEND_DEBOUNCE_MS) {
        ui.w_dirty = false;
        if (ui.st.connected()) c.setWeight(ui.weight);
    }
    if (ui.c_dirty && now - ui.c_changed >= SEND_DEBOUNCE_MS) {
        ui.c_dirty = false;
        if (ui.st.connected()) {
            // the client writes the flags before the amount
            if (ui.style_dirty) {
                c.setInverseChains(ui.style == ChainStyle::Inverse);
                c.setMountain(ui.style == ChainStyle::Mountain);
            }
            c.setChains(ui.chains, lb_mode());
        }
        ui.style_dirty = false;
    }
    if (ui.e_dirty && now - ui.e_changed >= SEND_DEBOUNCE_MS) {
        ui.e_dirty = false;
        if (ui.st.connected()) c.setEccentric(ui.ecc, lb_mode());
    }
}

// ---------------------------------------------------------------------------
// Main screen
// ---------------------------------------------------------------------------
void set_obj_hidden(lv_obj_t *o, bool hidden)
{
    if (hidden) lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_clear_flag(o, LV_OBJ_FLAG_HIDDEN);
}

void rep_dot_opa_cb(void *dot, int32_t v) { lv_obj_set_style_bg_opa((lv_obj_t *)dot, (lv_opa_t)v, 0); }

/**
 * Show or hide the waiting-for-first-rep dots. Each dot fades up and back down; the
 * starts are staggered so the pulse travels left to right. Animations only run while
 * the dots are on screen.
 */
void set_rep_dots(bool show)
{
    if (show == ui.rep_dots_running) return;
    ui.rep_dots_running = show;
    set_obj_hidden(ui.rep_dots, !show);
    for (int i = 0; i < 3; i++) {
        lv_obj_t *d = ui.rep_dot[i];
        lv_anim_del(d, rep_dot_opa_cb);
        lv_obj_set_style_bg_opa(d, LV_OPA_30, 0);
        if (!show) continue;
        lv_anim_t a;
        lv_anim_init(&a);
        lv_anim_set_var(&a, d);
        lv_anim_set_exec_cb(&a, rep_dot_opa_cb);
        lv_anim_set_values(&a, LV_OPA_30, LV_OPA_COVER);
        lv_anim_set_time(&a, 300);
        lv_anim_set_playback_time(&a, 300);
        lv_anim_set_repeat_delay(&a, 300);   // one cycle = 900 ms, a third per dot
        lv_anim_set_delay(&a, i * 300);
        lv_anim_set_repeat_count(&a, LV_ANIM_REPEAT_INFINITE);
        lv_anim_start(&a);
    }
}

// ---------------------------------------------------------------------------
// Weight presets
// ---------------------------------------------------------------------------
void refresh_main();

constexpr const char *PRESET_NS = "knob";
const char *const PRESET_KEYS[2] = {"preset0", "preset1"};

const char *const PROFILE_KEYS[] = {"profile0v1", "profile1v1"};

void notify_user(const char *message)
{
    ui.notice = message;
    ui.notice_start = millis();
    refresh_main();
}

void load_presets()
{
    Preferences p;
    if (!p.begin(PRESET_NS, true)) return;   // namespace not created yet: all empty
    for (int i = 0; i < 2; ++i) {
        auto &pr = ui.presets[i];
        if (p.getBytesLength(PROFILE_KEYS[i]) == sizeof(pr.profile) &&
            p.getBytes(PROFILE_KEYS[i], &pr.profile, sizeof(pr.profile)) == sizeof(pr.profile) &&
            pr.profile.valid()) {
            pr.profile.normalize();
            pr.lb = pr.profile.lb;
        } else {
            pr.profile = {};
            pr.lb = p.getUShort(PRESET_KEYS[i], 0);
        }
    }
    p.end();
}

bool presets_available()
{
    return !VOLTRA_UI_DEMO && ui.st.synchronized() && !ui.st.prep.pending && !ui.st.loaded() &&
        !ui.st.auto_loading() && !ui.st.cable_check.pending() && !ui.st.weight_check.pending() &&
        !ui.auto_load_pending_until && !ui.toggle_pending_until && ui.st.weight >= voltra::MIN_TARGET_LB;
}

/** Stored weight, or "+" when empty; outlined in white when it matches the current weight. */
void refresh_presets()
{
    for (auto &pr : ui.presets) {
        if (pr.lb > 0) {
            lv_label_set_text_fmt(pr.value, "%d", pr.lb);
            lv_obj_set_style_text_font(pr.value, &font_poppins_20, 0);
            lv_obj_set_style_text_color(pr.value, C_TEXT, 0);
            lv_obj_clear_flag(pr.unit, LV_OBJ_FLAG_HIDDEN);
            lv_obj_align(pr.value, LV_ALIGN_CENTER, 0, -6);
        } else {
            lv_label_set_text(pr.value, "SAVE");
            lv_obj_set_style_text_font(pr.value, &font_poppins_14, 0);
            lv_obj_set_style_text_color(pr.value, C_MUTED, 0);
            lv_obj_add_flag(pr.unit, LV_OBJ_FLAG_HIDDEN);
            lv_obj_align(pr.value, LV_ALIGN_CENTER, 0, 0);
        }
        const auto &p = pr.profile;
        const bool match = pr.lb > 0 && pr.lb == ui.weight && (!p.valid() ||
            ((!p.chains || p.style == (int)ui.style) && p.amount(p.chains, lb_mode()) == ui.chains &&
             p.amount(p.ecc, lb_mode()) == ui.ecc));
        if (pr.lb && !p.valid()) lv_label_set_text(pr.unit, "WT");
        if (p.valid()) {
            lv_label_set_text(pr.unit, p.label());
            lv_obj_set_style_text_color(pr.unit, p.plain() ? C_MUTED : style_colour((ChainStyle)p.style), 0);
        }
        lv_obj_set_style_border_color(pr.btn, match ? C_TEXT : C_TRACK, 0);
    }
}

void on_preset_tap(lv_event_t *e)
{
    const auto &pr = ui.presets[(intptr_t)lv_event_get_user_data(e)];
    if (!presets_available()) { feedback(47); notify_user("Wait for VOLTRA"); return; }
    if (!pr.lb) { notify_user("Hold to save preset"); return; }
    if (pr.lb > weight_max()) { notify_user("Above device limit"); return; }
    const auto &p = pr.profile;
    if (!p.valid()) {
        set_weight(pr.lb); // Existing weight-only slot.
    } else {
        const int chains = p.amount(p.chains, lb_mode());
        const int ecc = p.amount(p.ecc, lb_mode());
        const int cmax = lb_mode() ? pr.lb * ui.st.max_chains_pct / 100 : ui.st.max_chains_pct;
        const int emax = lb_mode() ? pr.lb * ui.st.max_ecc_pct / 100 : ui.st.max_ecc_pct;
        if (chains > cmax || abs(ecc) > emax || chains > 200 || abs(ecc) > 200) {
            notify_user("Preset exceeds limits");
            return;
        }
        if (!VClient::instance().recallProfile(pr.lb, chains, ecc, lb_mode(), p.style == 1, p.style == 2)) {
            notify_user("Wait for VOLTRA");
            return;
        }
        ui.w_dirty = ui.c_dirty = ui.e_dirty = ui.style_dirty = false;
        ui.weight = pr.lb;
        ui.style = (ChainStyle)p.style;
        ui.chains = chains;
        ui.ecc = ecc;
        ui.editing_until = millis() + EDIT_HOLD_MS;
    }
    feedback(1);
    refresh_main();
}

void on_preset_hold(lv_event_t *e)
{
    workout::Profile profile{(uint16_t)ui.weight, (int16_t)ui.chains, (int16_t)ui.ecc,
                             (uint8_t)ui.style, (uint8_t)lb_mode()};
    const bool amounts_known = lb_mode() || (ui.st.eccentric_known && ui.st.chains >= 0);
    const bool style_known = ui.st.inverse_chains >= 0 && ui.st.mountain >= 0;
    if (!presets_available() || !profile.canSave(ui.st.accessory_display >= 0, amounts_known, style_known)) {
        feedback(47);
        notify_user("Wait for VOLTRA");
        return;
    }
    const int i = (intptr_t)lv_event_get_user_data(e);
    profile.normalize();
    Preferences prefs;
    if (!prefs.begin(PRESET_NS, false) ||
        prefs.putBytes(PROFILE_KEYS[i], &profile, sizeof(profile)) != sizeof(profile)) {
        feedback(47);
        notify_user("Preset not saved");
        return;
    }
    prefs.end();
    ui.presets[i].profile = profile;
    ui.presets[i].lb = profile.lb;
    feedback(10);
    notify_user("Preset saved");
}

void make_preset(int i, int x, int y)
{
    auto &pr = ui.presets[i];
    pr.btn = make_pill_button(ui.scr_main, 56, 56, C_TRACK, "", nullptr);
    lv_obj_align(pr.btn, LV_ALIGN_CENTER, x, y);
    lv_obj_set_style_bg_color(pr.btn, C_MUTED, LV_STATE_PRESSED);
    lv_obj_set_ext_click_area(pr.btn, 6);
    // Short-clicked, not clicked: LVGL still sends CLICKED on release after a long
    // press, which would apply the preset that was just stored.
    lv_obj_add_event_cb(pr.btn, on_preset_tap, LV_EVENT_SHORT_CLICKED, (void *)(intptr_t)i);
    lv_obj_add_event_cb(pr.btn, on_preset_hold, LV_EVENT_LONG_PRESSED, (void *)(intptr_t)i);
    pr.value = make_label(pr.btn, &font_poppins_14, C_MUTED, "SAVE");
    lv_obj_align(pr.value, LV_ALIGN_CENTER, 0, -6);
    pr.unit = make_label(pr.btn, &font_poppins_14, C_MUTED, "lb");
    lv_obj_align(pr.unit, LV_ALIGN_CENTER, 0, 13);
}

// Presentation only: never changes workout state or rep counting.
void refresh_set_layout()
{
    const bool in_set = ui.st.conn == ConnState::Ready && ui.st.loaded() && (ui.set_active || ui.auto_set_preview);
    const bool raised = in_set; // Keep the same layout through pauses within a set.
    if (in_set != ui.compact_set) {
        ui.compact_set = in_set;
        lv_obj_set_style_text_font(ui.lbl_weight, in_set ? &font_poppins_bold_64 : &font_poppins_96, 0);
        lv_obj_set_style_pad_bottom(ui.lbl_unit,
            (in_set ? font_poppins_bold_64.base_line : font_poppins_96.base_line) - 1, 0);
        lv_obj_set_size(ui.btn_center, 236, in_set ? 104 : 150);
        lv_obj_align(ui.btn_center, LV_ALIGN_CENTER, 0, in_set ? -80 : -34);
        Ui::Chip *chips[] = {&ui.chip_chain, &ui.chip_ecc};
        for (int i = 0; i < 2; ++i) {
            auto &chip = *chips[i];
            lv_obj_set_size(chip.btn, in_set ? 94 : 70, in_set ? 44 : 70);
            lv_obj_align(chip.btn, LV_ALIGN_CENTER, (i ? 1 : -1) * (in_set ? 54 : 74), in_set ? 120 : 96);
            lv_obj_align(chip.icon, LV_ALIGN_CENTER, in_set ? -33 : 0, in_set ? 0 : -17);
            lv_obj_align(chip.primary, LV_ALIGN_CENTER, in_set ? 10 : 0, in_set ? 0 : 1);
            lv_obj_set_style_text_font(chip.primary, in_set ? &font_poppins_16 : &font_poppins_14, 0);
            set_obj_hidden(chip.secondary, in_set);
            lv_obj_set_ext_click_area(chip.btn, in_set ? 4 : 0);
        }
        set_obj_hidden(ui.lbl_kbat, in_set);
        set_obj_hidden(ui.btn_top, in_set);
        set_obj_hidden(ui.set_connection, !in_set);
    }
    if (raised != ui.counters_raised) {
        ui.counters_raised = raised;
        lv_obj_align(ui.lbl_set_cap, LV_ALIGN_CENTER, -64, raised ? 2 : 38);
        lv_obj_align(ui.lbl_rep_cap, LV_ALIGN_CENTER, 64, raised ? 2 : 38);
        lv_obj_align(ui.lbl_set_num, LV_ALIGN_CENTER, -64, raised ? 50 : 86);
        lv_obj_align(ui.lbl_rep_num, LV_ALIGN_CENTER, 64, raised ? 50 : 86);
        lv_obj_align(ui.rep_dots, LV_ALIGN_CENTER, 64, raised ? 64 : 100);
    }
}

void auto_ring_opa(void *obj, int32_t opacity)
{
    lv_obj_set_style_arc_opa(static_cast<lv_obj_t *>(obj), opacity, LV_PART_INDICATOR);
}

void refresh_auto_view(uint32_t now)
{
    const auto &st = ui.st;
    const bool fresh = now - st.last_rx_ms < 1200;
    const bool tap_loading = now < ui.toggle_pending_until && ui.toggle_target_loaded;
    AutoView view = AutoView::Hidden;
    if (!VOLTRA_UI_DEMO && st.conn == ConnState::Ready && !tap_loading && !ui.auto_dismissed) {
        if (voltra::fitness_mode_is_auto_load(st.fitness_mode) &&
            st.direct_load_status < voltra::DIRECT_LOAD_ST_ENGAGING && !ui.auto_set_preview) {
            if (fresh) {
                if (st.direct_load_status == voltra::DIRECT_LOAD_ST_WAITING) view = AutoView::Waiting;
                else if (st.direct_load_status == voltra::DIRECT_LOAD_ST_COUNTDOWN) view = AutoView::Countdown;
                else view = AutoView::Syncing; // Mode can arrive before progress, including device-initiated auto load.
            } else if (now - st.last_rx_ms < AUTO_LOAD_RECOVERY_MS) {
                view = AutoView::Syncing; // Keep the modal surface, but never an expired number.
            }
        }
        if (view == AutoView::Hidden && !st.loaded() && now < ui.auto_load_pending_until)
            view = AutoView::Starting;
    }
    if (st.prep.pending && !st.loaded() && now - st.prep.start >= 250) view = AutoView::Preparing;
    if (st.cable_check.pending() && !st.loaded() && now - st.cable_check.started >= 250)
        view = AutoView::Cable;
    if (st.conn == ConnState::Ready && st.weight_check.attention) view = AutoView::CheckWeight;
    if (view != ui.auto_view) {
        ui.auto_target_lb = -1;
        ui.auto_view = view;
        ui.auto_seconds = -1;
        lv_anim_del(ui.auto_ring, auto_ring_opa);
        auto_ring_opa(ui.auto_ring, LV_OPA_COVER);
        set_obj_hidden(ui.countdown_overlay, view == AutoView::Hidden);
        if (view == AutoView::Hidden) return;
        lv_obj_move_foreground(ui.countdown_overlay);
        const bool check = view == AutoView::CheckWeight;
        lv_obj_set_style_text_font(ui.countdown_caption, check ? &font_poppins_22 : &font_poppins_30, 0);
        lv_obj_align(ui.countdown_caption, LV_ALIGN_CENTER, 0, check ? -120 : -83);
        lv_obj_align(ui.countdown_number, LV_ALIGN_CENTER, 0, check ? -34 : -10);
        lv_obj_align(ui.auto_target, LV_ALIGN_CENTER, 0, 62);
        ui.check_actual = -1;
        set_obj_hidden(ui.check_weight, !check);
        set_obj_hidden(ui.check_caption, !check);
        lv_label_set_text(ui.countdown_caption, check ? "CHECK VOLTRA" : "AUTO LOAD");
        lv_label_set_text(ui.auto_cancel_label, check && st.loaded() ? "UNLOAD" : "CANCEL");
        lv_obj_set_style_text_font(ui.countdown_number,
            (view == AutoView::Countdown) ? &font_poppins_96 :
            view == AutoView::Syncing ? &font_poppins_22 : &font_poppins_30, 0);
        lv_label_set_text(ui.countdown_number, view == AutoView::Starting ? "STARTING..." :
            view == AutoView::Waiting ? "PULL & HOLD" :
            view == AutoView::Syncing ? "WAITING FOR DEVICE" : "");
        if (view == AutoView::Preparing) {
            lv_obj_set_style_text_font(ui.countdown_caption, &font_poppins_22, 0);
            lv_label_set_text(ui.countdown_caption, "PREPARING");
            lv_obj_set_style_text_font(ui.countdown_number, &font_poppins_22, 0);
            lv_label_set_text(ui.countdown_number, "Checking VOLTRA");
        }
        if (view == AutoView::Cable) {
            lv_label_set_text(ui.countdown_caption, "SYNCING");
            lv_obj_set_style_text_font(ui.countdown_number, &font_poppins_22, 0);
            lv_label_set_text(ui.countdown_number, "Checking cable");
        }
        if (view == AutoView::Starting || view == AutoView::Waiting) {
            lv_anim_t a;
            lv_anim_init(&a);
            lv_anim_set_var(&a, ui.auto_ring);
            lv_anim_set_exec_cb(&a, auto_ring_opa);
            lv_anim_set_values(&a, LV_OPA_40, LV_OPA_COVER);
            lv_anim_set_time(&a, 850);
            lv_anim_set_playback_time(&a, 850);
            lv_anim_set_repeat_count(&a, LV_ANIM_REPEAT_INFINITE);
            lv_anim_start(&a);
        }
    }

    if (view == AutoView::CheckWeight) {
        if (ui.auto_target_lb != st.weight_check.target) {
            ui.auto_target_lb = st.weight_check.target;
            lv_obj_set_style_text_font(ui.countdown_number, &font_poppins_bold_64, 0);
            lv_label_set_text_fmt(ui.countdown_number, "%d", ui.auto_target_lb);
            lv_label_set_text(ui.auto_target, st.tx_failed ? "Write failed" :
                st.modifier_mismatch ? "Preset mismatch" : "Confirm on device");
        }
        if (ui.check_actual != st.weight) {
            ui.check_actual = st.weight;
            if (st.weight >= voltra::MIN_TARGET_LB)
                lv_label_set_text_fmt(ui.check_weight, "Device   %d lb", st.weight);
            else lv_label_set_text(ui.check_weight, "Device   -- lb");
        }
        const char *action = st.loaded() ? "UNLOAD" : "CANCEL";
        if (strcmp(lv_label_get_text(ui.auto_cancel_label), action) != 0)
            lv_label_set_text(ui.auto_cancel_label, action);
        return;
    }
    if (view != AutoView::Hidden && ui.auto_target_lb != ui.weight) {
        ui.auto_target_lb = ui.weight;
        lv_label_set_text_fmt(ui.auto_target, "TARGET %d lb", ui.weight);
    }
    if (view == AutoView::Countdown) {
        const int ms = st.direct_load_countdown_ms;
        const int seconds = ms > 0 && ms <= 3000 ? (ms + 999) / 1000 : 0;
        if (seconds != ui.auto_seconds) {
            ui.auto_seconds = seconds;
            lv_obj_set_style_text_font(ui.countdown_number,
                seconds ? &font_poppins_96 : &font_poppins_30, 0);
            if (seconds) lv_label_set_text_fmt(ui.countdown_number, "%d", seconds);
            else lv_label_set_text(ui.countdown_number, "HOLD STEADY");
            lv_label_set_text(ui.countdown_caption, seconds ? "HOLD STEADY" : "AUTO LOAD");
        }
    }
}

void on_auto_cancel(lv_event_t *)
{
    // An explicit cancel/unload only; never toggle into a load if telemetry races the tap.
    ui.auto_dismissed = true;
    ui.auto_load_pending_until = 0;
    ui.toggle_target_loaded = false;
    ui.toggle_pending_until = millis() + TOGGLE_PENDING_MS;
    VClient::instance().unload();
    feedback(1);
    refresh_main();
}

void refresh_main()
{
    const DeviceState &st = ui.st;
    bool connected = st.connected();
    bool ready = st.conn == ConnState::Ready;
    uint32_t now = millis();

    // ring + weight. Until the Voltra has reported its weight there is no weight to show,
    // so the link state takes its place.
    const bool weight_known = VOLTRA_UI_DEMO || st.synchronized() || (ready && st.loaded() && st.weight >= voltra::MIN_TARGET_LB);
    lv_arc_set_range(ui.arc_weight, voltra::MIN_TARGET_LB, weight_max());
    lv_arc_set_value(ui.arc_weight, weight_known ? ui.weight : voltra::MIN_TARGET_LB);
    lv_label_set_text_fmt(ui.lbl_weight, "%d", ui.weight);
    set_obj_hidden(ui.row_weight, !weight_known);
    set_obj_hidden(ui.lbl_link, weight_known);
    if (!weight_known) lv_label_set_text(ui.lbl_link, connected ? "SYNCING" : "Not Connected");

    bool loaded = st.loaded();
    bool pending = now < ui.toggle_pending_until && loaded != ui.toggle_target_loaded;
    lv_color_t ring = loaded ? C_LOADED : C_IDLE_RING;
    if (!connected) ring = VOLTRA_UI_DEMO ? C_CHAINS : C_TRACK;
    lv_obj_set_style_arc_color(ui.arc_weight, ring, LV_PART_INDICATOR);

    // A tap-to-load runs briefly through the auto-load states; show it as loading rather
    // than asking for a pull.
    const bool tap_loading = now < ui.toggle_pending_until && ui.toggle_target_loaded;
    const bool auto_loading = connected && !tap_loading && !ui.auto_dismissed &&
                              (now - st.last_rx_ms < 1200 || now < ui.auto_load_pending_until) &&
                              (st.auto_loading() || now < ui.auto_load_pending_until);
    if (VOLTRA_UI_DEMO) {
        lv_label_set_text(ui.lbl_state, "PREVIEW ONLY  |  LOAD DISABLED");
        lv_obj_set_style_text_color(ui.lbl_state, C_WARN, 0);
        lv_obj_set_style_text_color(ui.lbl_weight, C_TEXT, 0);
    } else if (!weight_known) {
        lv_label_set_text(ui.lbl_state, "");   // the big link message says it all
    } else if (st.auto_loading() && now - st.last_rx_ms >= 1200 && !ui.auto_load_pending_until) {
        lv_label_set_text(ui.lbl_state, "WAITING FOR DEVICE");
        lv_obj_set_style_text_color(ui.lbl_state, C_WARN, 0);
        lv_obj_set_style_text_color(ui.lbl_weight, C_IDLE_NUM, 0);
    } else if (auto_loading && !loaded) {
        // The Voltra's auto load: waiting for the cable to be pulled out and held, then
        // a 3 s countdown before it loads.
        const int ms = st.direct_load_countdown_ms;
        if (ms > 0 && ms <= 3000) lv_label_set_text_fmt(ui.lbl_state, "LOADING IN %d", (ms + 999) / 1000);
        else lv_label_set_text(ui.lbl_state, "PULL & HOLD CABLE");
        lv_obj_set_style_text_color(ui.lbl_state, C_WARN, 0);
        lv_obj_set_style_text_color(ui.lbl_weight, C_IDLE_NUM, 0);
    } else if (pending) {
        lv_label_set_text(ui.lbl_state, ui.toggle_target_loaded ? "LOADING..." : "UNLOADING...");
        lv_obj_set_style_text_color(ui.lbl_state, C_WARN, 0);
        lv_obj_set_style_text_color(ui.lbl_weight, loaded ? C_LOADED : C_IDLE_NUM, 0);
    } else if (loaded) {
        lv_label_set_text(ui.lbl_state, st.workout_status == voltra::WORKOUT_STATUS_RESTING ?
            "LOADED  /  TAP TO UNLOAD" : "Tap anywhere to unload");
        lv_obj_set_style_text_color(ui.lbl_state, C_TEXT, 0);
        lv_obj_set_style_text_color(ui.lbl_weight, C_LOADED, 0);
    } else if (st.activation == 0) {
        lv_label_set_text(ui.lbl_state, "VOLTRA NOT ACTIVATED");
        lv_obj_set_style_text_color(ui.lbl_state, C_DANGER, 0);
        lv_obj_set_style_text_color(ui.lbl_weight, C_IDLE_NUM, 0);
    } else {
        lv_label_set_text(ui.lbl_state, "Tap to Load");
        lv_obj_set_style_text_color(ui.lbl_state, C_TEXT, 0);
        lv_obj_set_style_text_color(ui.lbl_weight, C_IDLE_NUM, 0);
    }

    refresh_auto_view(now);
    refresh_set_layout();
    lv_obj_set_style_text_font(ui.lbl_weight,
        ui.compact_set ? &font_poppins_bold_64 : &font_poppins_96, 0);

    // top bar: Bluetooth icon (blue when connected, white when not) and, once connected,
    // the Voltra's battery level. Recolour markup colours just the icon.
    char top[64];
    const char *bt_hex = connected ? C_BT_HEX : C_WHITE_HEX;
    if (connected && st.battery >= 0) {
        const char *sym = st.battery > 80 ? LV_SYMBOL_BATTERY_FULL
                        : st.battery > 60 ? LV_SYMBOL_BATTERY_3
                        : st.battery > 40 ? LV_SYMBOL_BATTERY_2
                        : st.battery > 15 ? LV_SYMBOL_BATTERY_1 : LV_SYMBOL_BATTERY_EMPTY;
        snprintf(top, sizeof(top), "#%s " LV_SYMBOL_BLUETOOTH "#   %s %d%%", bt_hex, sym, st.battery);
    } else {
        snprintf(top, sizeof(top), "#%s " LV_SYMBOL_BLUETOOTH "#", bt_hex);
    }
    if (VOLTRA_UI_DEMO) snprintf(top, sizeof(top), "VOLTRA LAB  /  v0.7 DEMO");
    if (ui.btn_home_drop) {
        /* Drop sets retired: shortcut stays hidden. */
        lv_obj_add_flag(ui.btn_home_drop, LV_OBJ_FLAG_HIDDEN);
    }
    const bool low_knob = ui.knob_pct >= 0 && ui.knob_pct <= 15;
    const bool low_device = st.battery >= 0 && st.battery <= 15;
    const bool warn = ready && !loaded && (low_knob || low_device);
    if (warn) {
        if (low_knob && low_device) snprintf(top, sizeof(top), "BOTH BATTERIES LOW");
        else snprintf(top, sizeof(top), "%s LOW  %d%%", low_knob ? "KNOB" : "VOLTRA",
                      low_knob ? ui.knob_pct : st.battery);
    }
    lv_label_set_text(ui.lbl_top, top);
    lv_obj_set_style_text_color(ui.lbl_top, warn ? C_WARN : C_TEXT, 0);

    // During a set the bubbles give way to big set / rep counters.
    const bool set_mode = ready && loaded && (ui.set_active || ui.auto_set_preview);
    lv_obj_t *const set_widgets[] = {ui.lbl_set_cap, ui.lbl_set_num, ui.lbl_rep_cap};
    for (lv_obj_t *o : set_widgets) {
        if (set_mode) lv_obj_clear_flag(o, LV_OBJ_FLAG_HIDDEN);
        else lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
    }
    // No rep counted yet: pulsing dots in place of a 0.
    const bool waiting_for_rep = set_mode && st.reps == 0;
    set_obj_hidden(ui.lbl_rep_num, !set_mode || waiting_for_rep);
    set_rep_dots(waiting_for_rep);
    if (set_mode) {
        lv_label_set_text_fmt(ui.lbl_set_num, "%u", (unsigned)st.sets);
        lv_label_set_text_fmt(ui.lbl_rep_num, "%u", (unsigned)st.reps);
    }

    // With an accessory on, the resistance changes through the rep. During a set the big
    // number follows it, as on the Voltra, while the cable is moving (between reps the
    // cable goes slack and the reading falls towards 0) and unless the dial is being
    // turned, when it shows the base being set.
    const bool accessory_on = ui.chains > 0 || ui.ecc != 0;
    const bool moving = st.rep_phase >= 1 && st.rep_phase <= 3;
    if (set_mode && accessory_on && moving && st.live_force_tenths >= 0 && now >= ui.editing_until) {
        lv_label_set_text_fmt(ui.lbl_weight, "%d", (st.live_force_tenths + 5) / 10);
        lv_label_set_text(ui.lbl_state, "");
        lv_obj_set_style_text_color(ui.lbl_state, C_TEXT, 0);
    }

    ui.editing_shown = weight_known && now < ui.editing_until && !pending && !auto_loading;
    if (st.weight_check.pending() && !loaded && !pending && !auto_loading)
        lv_label_set_text(ui.lbl_state, "Checking weight...");
    else if (ui.editing_shown) lv_label_set_text(ui.lbl_state, "SET WEIGHT");

    if (ready && !loaded && !pending && !auto_loading && !st.weight_check.pending() &&
        (st.load_sync_failed || ui.notice)) {
        lv_label_set_text(ui.lbl_state, ui.notice ? ui.notice : st.last_command);
        lv_obj_set_style_text_color(ui.lbl_state, C_WARN, 0);
    }
    if (loaded && !set_mode && !pending && ui.options.value[workout::Options::Loaded] == 0)
        lv_label_set_text(ui.lbl_state, "DIAL LOCKED / TAP TO UNLOAD");
    if (st.prep.pending && !loaded) lv_label_set_text(ui.lbl_state, "PREPARING");
    if (st.preset.pending && !loaded) lv_label_set_text(ui.lbl_state, "Checking preset...");
    // Ramp-up is already the workout surface, even without accessories or rep movement.
    // Keep the target visible, but never substitute it for unknown measured resistance.
    if (set_mode && ui.auto_set_preview && now >= ui.editing_until) {
        if (st.live_force_tenths >= 0) {
            lv_label_set_text_fmt(ui.lbl_weight, "%d", (st.live_force_tenths + 5) / 10);
        } else {
            lv_obj_set_style_text_font(ui.lbl_weight, &font_poppins_96, 0); // Includes hyphen glyphs.
            lv_label_set_text(ui.lbl_weight, "--");
        }
        lv_label_set_text_fmt(ui.lbl_state, "TARGET %d lb", ui.weight);
        lv_obj_set_style_text_color(ui.lbl_state, C_TEXT, 0);
    }

    // reps / live force (small line, outside a set)
    if (set_mode) {
        lv_label_set_text(ui.lbl_reps, "");
    } else if (ready && loaded) {
        if (st.reps > 0 || st.sets > 0) {
            lv_label_set_text_fmt(ui.lbl_reps, "SET %u   REP %u", (unsigned)st.sets, (unsigned)st.reps);
        } else if (st.force_known) {
            lv_label_set_text_fmt(ui.lbl_reps, "%d lb on cable", st.force_lb);
        } else {
            lv_label_set_text(ui.lbl_reps, "");
        }
    } else {
        lv_label_set_text(ui.lbl_reps, "");
    }

    // settings button: white with nothing on, green once any accessory is on
    const bool any_accessory = ui.chains > 0 || ui.ecc != 0;
    lv_obj_set_style_text_color(ui.lbl_gear, any_accessory ? C_LOADED : C_TEXT, 0);

    // Eccentric is on the right; negative values get a cool accent.
    if (ready || VOLTRA_UI_DEMO) {
        const lv_color_t ecc_col = ui.ecc < 0 ? C_ECC_NEG : C_ECC;
        lv_obj_set_style_text_color(ui.chip_ecc.icon, ecc_col, 0);
        lv_obj_set_style_border_color(ui.chip_ecc.btn, ecc_col, 0);
        set_chip_values(ui.chip_ecc, ui.ecc, true);
        lv_obj_clear_flag(ui.chip_ecc.btn, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(ui.chip_ecc.btn, LV_OBJ_FLAG_HIDDEN);
    }

    // Chains / inverse chains / mountain chip (left), whichever style is live
    if (ready || VOLTRA_UI_DEMO) {
        const char *icon = ui.style == ChainStyle::Inverse ? ICON_INVERSE
                         : ui.style == ChainStyle::Mountain ? ICON_MOUNTAIN : ICON_CHAINS;
        const lv_color_t col = style_colour(ui.style);
        lv_label_set_text(ui.chip_chain.icon, icon);
        lv_obj_set_style_text_color(ui.chip_chain.icon, col, 0);
        lv_obj_set_style_border_color(ui.chip_chain.btn, col, 0);
        lv_obj_set_style_bg_color(ui.chip_chain.btn, col, LV_STATE_PRESSED);
        set_chip_values(ui.chip_chain, ui.style == ChainStyle::Inverse ? -ui.chains : ui.chains, true);
        lv_obj_clear_flag(ui.chip_chain.btn, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(ui.chip_chain.btn, LV_OBJ_FLAG_HIDDEN);
    }

    for (auto *chip : {&ui.chip_chain, &ui.chip_ecc}) {
        const bool zero = chip == &ui.chip_chain ? ui.chains == 0 : ui.ecc == 0;
        set_obj_hidden(chip->primary, zero);
        set_obj_hidden(chip->secondary, zero || set_mode);
        lv_obj_align(chip->icon, LV_ALIGN_CENTER, !zero && set_mode ? -33 : 0,
                     zero || set_mode ? 0 : -17);
        if (zero) {
            lv_obj_set_style_text_color(chip->icon, C_MUTED, 0);
            lv_obj_set_style_border_color(chip->btn, C_TRACK, 0);
        }
        set_obj_hidden(chip->btn, !ready || (loaded && zero) || st.accessory_display < 0);
    }
    refresh_presets();

    if (loaded || pending || auto_loading || st.prep.pending || st.cable_check.pending()) {
        lv_obj_add_flag(ui.btn_gear, LV_OBJ_FLAG_HIDDEN);
        // Keep modifier chips visible throughout a set.
        for (auto &pr : ui.presets) lv_obj_add_flag(pr.btn, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_clear_flag(ui.btn_gear, LV_OBJ_FLAG_HIDDEN);
        for (auto &pr : ui.presets)
            set_obj_hidden(pr.btn, !st.synchronized() || (pr.profile.valid() && st.accessory_display < 0));
        // the chips were shown or hidden above according to the accessories
    }
}

// The top layer covers every screen, including modifier/settings screens if the
// Voltra becomes loaded externally. Also covers the orange auto-load screen for cancellation.
void refresh_unload_touch_layer()
{
    const bool active = !VOLTRA_UI_DEMO && ui.st.conn == ConnState::Ready &&
                        (ui.st.loaded() || ui.st.prep.pending || ui.st.cable_check.pending() ||
                         (ui.dimmed && ui.options.value[workout::Options::Wake]) ||
                         (ui.screen == Screen::Main && ui.auto_view != AutoView::Hidden));
    set_obj_hidden(ui.unload_touch_layer, !active);
    if (active) lv_obj_move_foreground(ui.unload_touch_layer);
}

void on_loaded_screen_pressed(lv_event_t *)
{
    // Consume the entire gesture before an unload acknowledgement can reveal the
    // controls below. Neither release nor a long hold may accidentally load again.
    if (lv_indev_t *indev = lv_indev_get_act()) lv_indev_wait_release(indev);
    ui.confirm_load = false;
    const bool cancel_auto = ui.st.prep.pending || ui.st.cable_check.pending() ||
        (ui.screen == Screen::Main && ui.auto_view != AutoView::Hidden);
    if (VOLTRA_UI_DEMO || ui.st.conn != ConnState::Ready || (!ui.st.loaded() && !cancel_auto)) return;
    const uint32_t now = millis();
    if (now < ui.toggle_pending_until && !ui.toggle_target_loaded) return;
    ui.auto_dismissed = true;
    ui.auto_load_pending_until = 0;
    ui.toggle_target_loaded = false;
    ui.toggle_pending_until = now + TOGGLE_PENDING_MS;
    ui.w_dirty = ui.c_dirty = ui.e_dirty = ui.style_dirty = false;
    ui.editing_until = 0;
    VClient::instance().unload(); // Explicit unload, never a load/unload toggle.
    feedback(1);
    if (ui.screen == Screen::Main) refresh_main();
}

void build_unload_touch_layer()
{
    ui.unload_touch_layer = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(ui.unload_touch_layer);
    lv_obj_set_size(ui.unload_touch_layer, LV_PCT(100), LV_PCT(100));
    lv_obj_center(ui.unload_touch_layer);
    lv_obj_clear_flag(ui.unload_touch_layer, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(ui.unload_touch_layer, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_event_cb(ui.unload_touch_layer, on_loaded_screen_pressed, LV_EVENT_PRESSED, nullptr);
}

void on_center_clicked(lv_event_t *)
{
#if VOLTRA_UI_DEMO
    feedback(47); // Never load in offline preview.
    return;
#endif
    VClient &c = VClient::instance();
    if (!ui.st.connected()) {
        feedback(1);
        show(Screen::Connect);
        c.scanStart();
        return;
    }
    if (ui.st.conn != ConnState::Ready) {
        feedback(47);
        return;
    }
    if (!ui.st.loaded() && ui.toggle_target_loaded && millis() < ui.toggle_pending_until) return;
    if (ui.st.prep.pending || ui.st.cable_check.pending() || ui.st.weight_check.attention ||
        (!ui.st.loaded() && !ui.st.synchronized())) { feedback(47); return; }
    ui.notice = nullptr;
    // Push any pending dial edits first so the device loads the weight on screen.
    flush_pending(millis() + SEND_DEBOUNCE_MS);
    if (!ui.st.loaded() && (ui.st.auto_loading() || millis() < ui.auto_load_pending_until)) {
        // Tapping during auto load cancels it.
        ui.auto_load_pending_until = 0;
        c.unload();
        feedback(1);
        refresh_main();
        return;
    }
    bool loaded = ui.st.loaded();
    ui.toggle_target_loaded = !loaded;
    ui.toggle_pending_until = millis() + TOGGLE_PENDING_MS;
    // load() picks a plain load or, with the cable pulled out, a direct load.
    ui.confirm_load = !loaded;
    if (loaded) c.unload(); else c.load();
    feedback(1);
    refresh_main();
}

void hold_progress_value(void *bar, int32_t value)
{
    lv_bar_set_value(static_cast<lv_obj_t *>(bar), value, LV_ANIM_OFF);
}

void clear_hold_progress()
{
    lv_anim_del(ui.hold_progress, hold_progress_value);
    set_obj_hidden(ui.hold_progress, true);
}

void on_center_touch(lv_event_t *e)
{
    clear_hold_progress();
    if (lv_event_get_code(e) != LV_EVENT_PRESSED || VOLTRA_UI_DEMO ||
        !ui.st.synchronized() || ui.st.loaded() || ui.st.auto_loading() ||
        ui.auto_load_pending_until || millis() < ui.toggle_pending_until) return;
    lv_indev_t *indev = lv_indev_get_act();
    if (!indev) return;
    lv_bar_set_value(ui.hold_progress, 0, LV_ANIM_OFF);
    set_obj_hidden(ui.hold_progress, false);
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, ui.hold_progress);
    lv_anim_set_exec_cb(&a, hold_progress_value);
    lv_anim_set_values(&a, 0, 100);
    // Follow the actual input driver's hold threshold; no second gesture timer.
    lv_anim_set_time(&a, indev->driver->long_press_time);
    lv_anim_start(&a);
}

/** Press and hold: start the Voltra's auto load (loads once the cable is pulled and held). */
void on_center_hold(lv_event_t *)
{
    clear_hold_progress();
    // The hold opens a full-screen cancel target. Do not let the same finger
    // drift onto that new target and cancel the auto-load it just requested.
    if (lv_indev_t *indev = lv_indev_get_act()) lv_indev_wait_release(indev);
#if VOLTRA_UI_DEMO
    feedback(47);
    return;
#endif
    if (ui.st.conn != ConnState::Ready || ui.st.loaded() || ui.st.auto_loading() ||
        ui.st.prep.pending || ui.st.cable_check.pending() || ui.st.weight_check.attention || !ui.st.synchronized() ||
        ui.auto_load_pending_until || millis() < ui.toggle_pending_until) {
        feedback(47);
        return;
    }
    flush_pending(millis() + SEND_DEBOUNCE_MS);
    ui.toggle_pending_until = 0;
    ui.auto_dismissed = false;
    VClient::instance().autoLoad();
    ui.auto_load_pending_until = millis() + AUTO_LOAD_PENDING_MS;
    ui.confirm_load = true;
    feedback(1);
    refresh_main();
}

void on_top_clicked(lv_event_t *)
{
#if VOLTRA_UI_DEMO
    feedback(1);
    show(Screen::DropSets);
    return;
#endif
    feedback(1);
    show(Screen::Connect);
    VClient::instance().scanStart();
}

void on_gear_clicked(lv_event_t *);
void refresh_settings();
void refresh_adjust();

/** Tapping a chip goes straight to that accessory's dial, and Done comes back here. */
void on_chip_clicked(lv_event_t *e)
{
    feedback(1);
    ui.adj_return = Screen::Main;
    if (lv_event_get_target(e) == ui.chip_ecc.btn) {
        show(Screen::AdjustEcc);
    } else {
        ui.adj_style = ui.style;
        show(Screen::AdjustChains);
    }
    refresh_adjust();
}

/** A small round button: an active accessory's icon over its amount in both units. */
void make_chip(Ui::Chip &c, const char *icon, lv_color_t colour, int x, int y)
{
    c.btn = make_pill_button(ui.scr_main, 70, 70, colour, "", nullptr);
    lv_obj_align(c.btn, LV_ALIGN_CENTER, x, y);
    lv_obj_add_event_cb(c.btn, on_chip_clicked, LV_EVENT_CLICKED, nullptr);
    c.icon = make_label(c.btn, &font_icons_18, colour, icon);
    lv_obj_align(c.icon, LV_ALIGN_CENTER, 0, -17);
    c.primary = make_label(c.btn, &font_poppins_14, C_TEXT, "");
    lv_obj_align(c.primary, LV_ALIGN_CENTER, 0, 1);
    c.secondary = make_label(c.btn, &font_poppins_14, C_MUTED, "");
    lv_obj_align(c.secondary, LV_ALIGN_CENTER, 0, 17);
    lv_obj_add_flag(c.btn, LV_OBJ_FLAG_HIDDEN);
}

void build_main()
{
    ui.scr_main = make_screen();
    ui.arc_weight = make_ring(ui.scr_main, C_IDLE_RING);
    // top bar (tap -> connect menu)
    ui.btn_top = make_flat_button(ui.scr_main, 220, 44);
    lv_obj_align(ui.btn_top, LV_ALIGN_TOP_MID, 0, 20);
    lv_obj_add_event_cb(ui.btn_top, on_top_clicked, LV_EVENT_CLICKED, nullptr);
    ui.lbl_top = make_label(ui.btn_top, &font_poppins_16, C_TEXT, "");
    lv_label_set_recolor(ui.lbl_top, true);
    lv_label_set_text(ui.lbl_top, "#" C_WHITE_HEX " " LV_SYMBOL_BLUETOOTH "#");
    lv_obj_center(ui.lbl_top);

    ui.set_connection = make_label(ui.scr_main, &font_poppins_16, C_UNLOADED, LV_SYMBOL_BLUETOOTH);
    lv_obj_align(ui.set_connection, LV_ALIGN_CENTER, 0, -145);
    lv_obj_add_flag(ui.set_connection, LV_OBJ_FLAG_HIDDEN);

    // sets / reps sit under the weight
    ui.lbl_reps = make_label(ui.scr_main, &font_poppins_14, C_MUTED, "");
    lv_obj_align(ui.lbl_reps, LV_ALIGN_CENTER, 0, 50);

    // During a set: two big counters filling the space the bubbles use at rest.
    ui.lbl_set_cap = make_label(ui.scr_main, &font_poppins_22, C_MUTED, "Set");
    ui.lbl_rep_cap = make_label(ui.scr_main, &font_poppins_22, C_MUTED, "Reps");
    ui.lbl_set_num = make_label(ui.scr_main, &font_poppins_bold_64, C_TEXT, "0");
    ui.lbl_rep_num = make_label(ui.scr_main, &font_poppins_bold_64, C_TEXT, "0");
    lv_obj_t *const caps[] = {ui.lbl_set_cap, ui.lbl_rep_cap};
    lv_obj_align(ui.lbl_set_cap, LV_ALIGN_CENTER, -64, 38);
    lv_obj_align(ui.lbl_rep_cap, LV_ALIGN_CENTER, 64, 38);
    lv_obj_t *const nums[] = {ui.lbl_set_num, ui.lbl_rep_num};
    for (lv_obj_t *o : nums) {
        // centre the digits on their column however many there are
        lv_obj_set_width(o, 120);
        lv_obj_set_style_text_align(o, LV_TEXT_ALIGN_CENTER, 0);
    }
    // digits run from ~62 to ~108 px below centre, inside the ring
    lv_obj_align(ui.lbl_set_num, LV_ALIGN_CENTER, -64, 86);
    lv_obj_align(ui.lbl_rep_num, LV_ALIGN_CENTER, 64, 86);
    for (lv_obj_t *o : caps) lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
    for (lv_obj_t *o : nums) lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);

    // Waiting-for-first-rep dots, sitting on the digits' baseline in the reps column.
    ui.rep_dots = lv_obj_create(ui.scr_main);
    lv_obj_remove_style_all(ui.rep_dots);
    lv_obj_set_size(ui.rep_dots, 72, 14);
    lv_obj_clear_flag(ui.rep_dots, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_align(ui.rep_dots, LV_ALIGN_CENTER, 64, 100);
    for (int i = 0; i < 3; i++) {
        lv_obj_t *d = lv_obj_create(ui.rep_dots);
        lv_obj_remove_style_all(d);
        lv_obj_set_size(d, 14, 14);
        lv_obj_set_style_radius(d, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(d, C_LOADED, 0);
        lv_obj_set_style_bg_opa(d, LV_OPA_30, 0);
        lv_obj_align(d, LV_ALIGN_LEFT_MID, i * 29, 0);
        ui.rep_dot[i] = d;
    }
    lv_obj_add_flag(ui.rep_dots, LV_OBJ_FLAG_HIDDEN);

    // centre: weight, tap to load/unload
    // The weight's touch target also covers the tap-to-load line at its top.
    ui.btn_center = make_flat_button(ui.scr_main, 236, 150);
    lv_obj_align(ui.btn_center, LV_ALIGN_CENTER, 0, -34);
    lv_obj_set_ext_click_area(ui.btn_center, 15); // 266 x 180; later sibling controls keep priority.
    lv_obj_add_flag(ui.btn_center, LV_OBJ_FLAG_PRESS_LOCK); // Keep a hold captured through finger drift.
    lv_obj_add_event_cb(ui.btn_center, on_center_touch, LV_EVENT_PRESSED, nullptr);
    lv_obj_add_event_cb(ui.btn_center, on_center_touch, LV_EVENT_RELEASED, nullptr);
    lv_obj_add_event_cb(ui.btn_center, on_center_touch, LV_EVENT_PRESS_LOST, nullptr);
    // Short-clicked, not clicked, so releasing a hold (auto load) is not also a tap.
    lv_obj_add_event_cb(ui.btn_center, on_center_clicked, LV_EVENT_SHORT_CLICKED, nullptr);
    lv_obj_add_event_cb(ui.btn_center, on_center_hold, LV_EVENT_LONG_PRESSED, nullptr);
    lv_obj_t *row = make_value_row(ui.btn_center, &font_poppins_96, &ui.lbl_weight, &ui.lbl_unit);
    ui.row_weight = row;
    ui.lbl_link = make_label(ui.btn_center, &font_poppins_30, C_MUTED, "Not Connected");
    lv_obj_align(ui.lbl_link, LV_ALIGN_CENTER, 0, 0);
    lv_obj_align(row, LV_ALIGN_CENTER, 0, 0);   // 8 px higher on screen than before
    ui.lbl_state = make_label(ui.btn_center, &font_poppins_14, C_MUTED, "");
    lv_obj_align(ui.lbl_state, LV_ALIGN_TOP_MID, 0, 1);

    ui.hold_progress = lv_bar_create(ui.scr_main);
    lv_obj_remove_style_all(ui.hold_progress);
    lv_obj_set_size(ui.hold_progress, 100, 6);
    lv_obj_align(ui.hold_progress, LV_ALIGN_CENTER, 0, 43);
    lv_obj_set_style_radius(ui.hold_progress, 3, LV_PART_MAIN);
    lv_obj_set_style_bg_color(ui.hold_progress, C_TRACK, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(ui.hold_progress, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_radius(ui.hold_progress, 3, LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(ui.hold_progress, C_WARN, LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(ui.hold_progress, LV_OPA_COVER, LV_PART_INDICATOR);
    lv_obj_clear_flag(ui.hold_progress, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(ui.hold_progress, LV_OBJ_FLAG_HIDDEN);
    lv_bar_set_range(ui.hold_progress, 0, 100);

    ui.btn_gear = make_pill_button(ui.scr_main, 64, 64, C_TRACK, "", nullptr);
    lv_obj_align(ui.btn_gear, LV_ALIGN_CENTER, 0, 114);
    lv_obj_add_event_cb(ui.btn_gear, on_gear_clicked, LV_EVENT_CLICKED, nullptr);
    ui.lbl_gear = make_label(ui.btn_gear, &font_icons_26, C_TEXT, ICON_SETTINGS);
    lv_obj_center(ui.lbl_gear);

    // Modal auto-load surface consumes touches over every hidden control.
    ui.countdown_overlay = lv_obj_create(ui.scr_main);
    lv_obj_remove_style_all(ui.countdown_overlay);
    lv_obj_set_size(ui.countdown_overlay, 360, 360);
    lv_obj_center(ui.countdown_overlay);
    lv_obj_set_style_radius(ui.countdown_overlay, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(ui.countdown_overlay, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(ui.countdown_overlay, C_BG, 0);
    lv_obj_add_flag(ui.countdown_overlay, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_clear_flag(ui.countdown_overlay, LV_OBJ_FLAG_SCROLLABLE);
    ui.auto_ring = make_ring(ui.countdown_overlay, C_WARN);
    lv_arc_set_bg_angles(ui.auto_ring, 0, 360);
    lv_arc_set_value(ui.auto_ring, 100);
    ui.countdown_number = make_label(ui.countdown_overlay, &font_poppins_30, C_TEXT, "");
    lv_obj_align(ui.countdown_number, LV_ALIGN_CENTER, 0, -10);
    ui.countdown_caption = make_label(ui.countdown_overlay, &font_poppins_30, C_WARN, "AUTO LOAD");
    lv_obj_align(ui.countdown_caption, LV_ALIGN_CENTER, 0, -83);
    ui.check_weight = make_label(ui.countdown_overlay, &font_poppins_22, C_TEXT, "");
    lv_obj_align(ui.check_weight, LV_ALIGN_CENTER, 0, 22);
    ui.check_caption = make_label(ui.countdown_overlay, &font_poppins_16, C_MUTED, "REQUESTED LB");
    lv_obj_align(ui.check_caption, LV_ALIGN_CENTER, 0, -87);
    lv_obj_add_flag(ui.check_caption, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(ui.check_weight, LV_OBJ_FLAG_HIDDEN);
    ui.auto_target = make_label(ui.countdown_overlay, &font_poppins_22, C_TEXT, "");
    lv_obj_align(ui.auto_target, LV_ALIGN_CENTER, 0, 62);
    ui.auto_cancel = make_pill_button(ui.countdown_overlay, 148, 48, C_WARN, "CANCEL", &ui.auto_cancel_label);
    lv_obj_set_style_text_font(ui.auto_cancel_label, &font_poppins_22, 0);
    lv_obj_align(ui.auto_cancel, LV_ALIGN_CENTER, 0, 103);
    lv_obj_add_event_cb(ui.auto_cancel, on_auto_cancel, LV_EVENT_SHORT_CLICKED, nullptr);
    lv_obj_add_flag(ui.countdown_overlay, LV_OBJ_FLAG_HIDDEN);

    // Chips for the active accessories, shown only while on. Kept inside the ring: the
    // outer edge is ~156 px from centre against the ring's 158 px.
    make_chip(ui.chip_chain, ICON_CHAINS, C_CHAINS, -74, 96);
    make_chip(ui.chip_ecc, ICON_ECCENTRIC, C_ECC, 74, 96);

    // Weight presets at the sides, just below the weight's baseline. Outer edge ~151 px
    // from centre against the ring's 158 px.
    load_presets();
    make_preset(0, -122, 30);
    make_preset(1, 122, 30);
    refresh_presets();

    // Only visible when enabled in Settings > Features. Planner remains offline-only.
    ui.btn_home_drop = make_pill_button(ui.scr_main, 86, 30, C_CHAINS, "DROPS", nullptr);
    lv_obj_align(ui.btn_home_drop, LV_ALIGN_CENTER, 0, -116);
    lv_obj_add_event_cb(ui.btn_home_drop, [](lv_event_t *) {
        feedback(1);
        show(Screen::DropSets);
    }, LV_EVENT_CLICKED, nullptr);
    lv_obj_add_flag(ui.btn_home_drop, LV_OBJ_FLAG_HIDDEN);

    // knob battery (bottom, inside the gap at the bottom of the ring)
    ui.lbl_kbat = make_label(ui.scr_main, &font_poppins_14, C_MUTED, "");
    lv_obj_align(ui.lbl_kbat, LV_ALIGN_BOTTOM_MID, 0, -6);
}

// ---------------------------------------------------------------------------
// Adjust screen (chains / eccentric)
// ---------------------------------------------------------------------------
bool can_switch_mountain()
{
    return VOLTRA_UI_DEMO || (ui.st.conn == ConnState::Ready && !ui.st.loaded() &&
           !ui.st.auto_loading() && !ui.auto_load_pending_until && !ui.toggle_pending_until);
}

void refresh_adjust()
{
    bool chains = ui.screen == Screen::AdjustChains;
    lv_label_set_text(ui.lbl_adj_unit, accessory_unit());
    if (chains) {
        lv_obj_clear_flag(ui.btn_mountain, LV_OBJ_FLAG_HIDDEN);
        const bool mountain = ui.adj_style == ChainStyle::Mountain;
        const bool available = can_switch_mountain();
        lv_label_set_text(ui.lbl_mountain, !available ? (ui.st.conn != ConnState::Ready ? "CONNECT TO SWITCH" : "UNLOAD TO SWITCH") :
                          mountain ? "MOUNTAIN  ON" : "MOUNTAIN  OFF");
        lv_obj_set_style_border_color(ui.btn_mountain, mountain ? C_WARN : C_TRACK, 0);
        lv_obj_set_style_text_color(ui.lbl_mountain, mountain ? C_WARN : C_TEXT, 0);
        if (available) lv_obj_clear_state(ui.btn_mountain, LV_STATE_DISABLED);
        else lv_obj_add_state(ui.btn_mountain, LV_STATE_DISABLED);
    } else {
        lv_obj_add_flag(ui.btn_mountain, LV_OBJ_FLAG_HIDDEN);
    }
    if (chains) {
        int mx = chains_max();
        const bool signed_chain = ui.adj_return == Screen::Main && ui.adj_style != ChainStyle::Mountain;
        const int v = signed_chain && ui.style == ChainStyle::Inverse ? -ui.chains : style_amount(ui.adj_style);
        const lv_color_t col = signed_chain ? style_colour(v < 0 ? ChainStyle::Inverse : ChainStyle::Chains) : style_colour(ui.adj_style);
        lv_label_set_text(ui.lbl_adj_title, signed_chain ? (v < 0 ? "Inverse Chains" : "Chains") : style_name(ui.adj_style));
        lv_obj_set_style_text_color(ui.lbl_adj_title, col, 0);
        lv_obj_set_style_arc_color(ui.arc_adj, col, LV_PART_INDICATOR);
        lv_arc_set_mode(ui.arc_adj, LV_ARC_MODE_NORMAL);
        lv_arc_set_range(ui.arc_adj, signed_chain ? -std::max(mx, STEP_COARSE_LB) : 0, std::max(mx, STEP_COARSE_LB));
        lv_arc_set_value(ui.arc_adj, v);
        lv_label_set_text_fmt(ui.lbl_adj_val, signed_chain ? "%+d" : "%d", v);
        if (lb_mode()) {
            lv_label_set_text_fmt(ui.lbl_adj_range, "0 - %d lb   =  %d%% of %d lb",
                                  mx, amount_pct(v), ui.weight);
        } else {
            lv_label_set_text_fmt(ui.lbl_adj_range, "0 - %d%%   =  %d lb of %d lb",
                                  mx, pct_to_lb(v), ui.weight);
        }
    } else {
        int mx = ecc_max();
        lv_label_set_text(ui.lbl_adj_title, "Eccentric");
        const lv_color_t ecc_col = ui.ecc < 0 ? C_ECC_NEG : C_ECC;
        lv_obj_set_style_text_color(ui.lbl_adj_title, ecc_col, 0);
        lv_obj_set_style_arc_color(ui.arc_adj, ecc_col, LV_PART_INDICATOR);
        lv_arc_set_mode(ui.arc_adj, LV_ARC_MODE_SYMMETRICAL);
        lv_arc_set_range(ui.arc_adj, -std::max(mx, STEP_COARSE_LB), std::max(mx, STEP_COARSE_LB));
        lv_arc_set_value(ui.arc_adj, ui.ecc);
        lv_label_set_text_fmt(ui.lbl_adj_val, "%+d", ui.ecc);
        if (lb_mode()) {
            lv_label_set_text_fmt(ui.lbl_adj_range, "-%d to +%d lb  |  %+d%% of %d lb",
                                  mx, mx, amount_pct(ui.ecc), ui.weight);
        } else {
            lv_label_set_text_fmt(ui.lbl_adj_range, "-%d to +%d%%  |  %+d lb of %d lb",
                                  mx, mx, pct_to_lb(ui.ecc), ui.weight);
        }
    }
}

void refresh_settings();

void on_adjust_done(lv_event_t *)
{
    feedback(1);
    flush_pending(millis() + SEND_DEBOUNCE_MS);
    show(ui.adj_return);
    if (ui.adj_return == Screen::Main) refresh_main();
    else refresh_settings();
}

void on_adjust_reset(lv_event_t *)
{
    if (ui.screen == Screen::AdjustChains) {
        ui.chains = 0;
        mark_chains_changed();
    } else if (ui.screen == Screen::AdjustEcc) {
        ui.ecc = 0;
        mark_ecc_changed();
    } else return;
    feedback(1);
    refresh_adjust();
}

void on_mountain_toggle(lv_event_t *)
{
    if (ui.screen != Screen::AdjustChains || !can_switch_mountain()) return;
    if (ui.adj_style == ChainStyle::Mountain) {
        ui.adj_style = ui.before_mountain;
    } else {
        ui.before_mountain = ui.adj_style;
        ui.adj_style = ChainStyle::Mountain;
    }
    ui.style = ui.adj_style;
    ui.style_dirty = true;
    // All three curves share one nonnegative amount. Preserve its magnitude.
    mark_chains_changed();
    feedback(1);
    refresh_adjust();
}

void on_gear_clicked(lv_event_t *)
{
    feedback(1);
    show(Screen::Settings);
    refresh_settings();
}

void build_adjust()
{
    ui.scr_adjust = make_screen();
    ui.arc_adj = make_ring(ui.scr_adjust, C_CHAINS);

    ui.lbl_adj_title = make_label(ui.scr_adjust, &font_poppins_18, C_CHAINS, "Chains");
    lv_obj_align(ui.lbl_adj_title, LV_ALIGN_TOP_MID, 0, 40);

    ui.btn_adj_center = make_flat_button(ui.scr_adjust, 230, 130);
    lv_obj_align(ui.btn_adj_center, LV_ALIGN_CENTER, 0, -38);
    lv_obj_add_event_cb(ui.btn_adj_center, on_adjust_done, LV_EVENT_CLICKED, nullptr);
    lv_obj_t *row = make_value_row(ui.btn_adj_center, &font_poppins_96, &ui.lbl_adj_val, &ui.lbl_adj_unit);
    lv_obj_center(row);

    ui.lbl_adj_range = make_label(ui.scr_adjust, &font_poppins_14, C_MUTED, "");
    lv_obj_align(ui.lbl_adj_range, LV_ALIGN_CENTER, 0, 30);

    ui.btn_mountain = make_pill_button(ui.scr_adjust, 208, 44, C_TRACK,
                                       "MOUNTAIN  OFF", &ui.lbl_mountain);
    lv_obj_set_style_text_font(ui.lbl_mountain, &font_poppins_16, 0);
    lv_obj_align(ui.btn_mountain, LV_ALIGN_CENTER, 0, 73);
    lv_obj_add_event_cb(ui.btn_mountain, on_mountain_toggle, LV_EVENT_CLICKED, nullptr);

    lv_obj_t *reset_label = nullptr;
    ui.btn_adj_reset = make_pill_button(ui.scr_adjust, 100, 44, C_TRACK, "RESET", &reset_label);
    lv_obj_set_style_text_font(reset_label, &font_poppins_22, 0);
    lv_obj_align(ui.btn_adj_reset, LV_ALIGN_CENTER, -56, 123);
    lv_obj_add_event_cb(ui.btn_adj_reset, on_adjust_reset, LV_EVENT_CLICKED, nullptr);

    lv_obj_t *done_label = nullptr;
    ui.btn_done = make_pill_button(ui.scr_adjust, 100, 44, C_TRACK, "DONE", &done_label);
    lv_obj_set_style_text_font(done_label, &font_poppins_22, 0);
    lv_obj_align(ui.btn_done, LV_ALIGN_CENTER, 56, 123);
    lv_obj_add_event_cb(ui.btn_done, on_adjust_done, LV_EVENT_CLICKED, nullptr);
}


// ---------------------------------------------------------------------------
// Settings menu (chains, inverse chains, eccentric, mountain)
// ---------------------------------------------------------------------------
void on_settings_row(lv_event_t *e)
{
    lv_obj_t *btn = lv_event_get_target(e);
    const intptr_t row = (intptr_t)lv_obj_get_user_data(btn);
    feedback(1);
    switch (row) {
        case ROW_CHAINS:
        case ROW_INVERSE:
        case ROW_MOUNTAIN:
            ui.adj_style = row == ROW_INVERSE ? ChainStyle::Inverse
                         : row == ROW_MOUNTAIN ? ChainStyle::Mountain : ChainStyle::Chains;
            ui.adj_return = Screen::Settings;
            show(Screen::AdjustChains);
            refresh_adjust();
            break;
        case ROW_ECCENTRIC:
            ui.adj_return = Screen::Settings;
            show(Screen::AdjustEcc);
            refresh_adjust();
            break;
        case ROW_FEATURES:
            show(Screen::Features);
            break;
        case ROW_CLOSE:
        default:
            show(Screen::Main);
            refresh_main();
            break;
    }
}

/** One round accessory button: the accessory's icon, a small title, and its current value. */
void make_bubble(Ui::Bubble &b, const char *icon, const char *title, intptr_t row, int x, int y)
{
    b.btn = make_pill_button(ui.scr_settings, 96, 96, C_TRACK, "", nullptr);
    lv_obj_align(b.btn, LV_ALIGN_CENTER, x, y);
    lv_obj_set_user_data(b.btn, (void *)row);
    lv_obj_add_event_cb(b.btn, on_settings_row, LV_EVENT_CLICKED, nullptr);
    b.icon = make_label(b.btn, &font_icons_26, C_TEXT, icon);
    lv_obj_align(b.icon, LV_ALIGN_CENTER, 0, -22);
    b.title = make_label(b.btn, &font_poppins_14, C_MUTED, title);
    lv_obj_align(b.title, LV_ALIGN_CENTER, 0, 1);
    b.value = make_label(b.btn, &font_poppins_22, C_TEXT, "--");
    lv_obj_align(b.value, LV_ALIGN_CENTER, 0, 22);
}

void set_bubble(Ui::Bubble &b, const char *value, bool active, lv_color_t colour)
{
    lv_label_set_text(b.value, value);
    lv_obj_set_style_border_color(b.btn, active ? colour : C_TRACK, 0);
    lv_obj_set_style_bg_color(b.btn, active ? colour : C_CARD, 0);
    lv_obj_set_style_bg_opa(b.btn, active ? LV_OPA_20 : LV_OPA_COVER, 0);
    lv_obj_set_style_text_color(b.icon, active ? colour : C_TEXT, 0);
    lv_obj_set_style_text_color(b.title, active ? colour : C_MUTED, 0);
}

void refresh_settings()
{
    char buf[16];

    if (ui.ecc != 0) format_amount(buf, sizeof(buf), ui.ecc, true);
    else snprintf(buf, sizeof(buf), "OFF");
    set_bubble(ui.bub_ecc, buf, ui.ecc != 0, C_ECC);

    // one amount, three styles: only the live style's bubble shows it
    const struct { Ui::Bubble &b; ChainStyle s; } chain_bubbles[] = {
        {ui.bub_chains, ChainStyle::Chains},
        {ui.bub_inverse, ChainStyle::Inverse},
        {ui.bub_mountain, ChainStyle::Mountain},
    };
    for (const auto &cb : chain_bubbles) {
        const int v = style_amount(cb.s);
        if (v > 0) format_amount(buf, sizeof(buf), v, false);
        else snprintf(buf, sizeof(buf), "OFF");
        set_bubble(cb.b, buf, v > 0, style_colour(cb.s));
    }
}

using Option = workout::Options;
void refresh_options()
{
    const int page = ui.page;
    for (int i = 0; i < 3; ++i)
        lv_obj_set_style_border_color(ui.tabs[i], i == page ? C_CHAINS : C_TRACK, 0);
    constexpr const char *names[] = {"Rest dim", "Idle dim", "Dim light", "Active light",
        "First tap", "Speed", "Loaded", "Haptics", "Direction"};
    constexpr const char *speeds[] = {"Fine", "Normal", "Turbo"};
    constexpr const char *loaded[] = {"Locked", "1 lb", "Normal"};
    constexpr const char *feedback[] = {"Off", "Light", "Strong"};
    const auto &o = ui.draft;
    for (int i = 0; i < 5; ++i) {
        auto *row = ui.option_rows[i];
        const int field = page == 1 ? i + 5 : i;
        set_obj_hidden(row, page == 1 && i == 4);
        if (page == 1 && i == 4) continue;
        char value[48] = {};
        const char *name = names[field];
        const int index = o.value[field];
        if (page == 2) {
            name = "";
            switch (i) {
                case 0:
                    if (ui.version_page == 1) snprintf(value, sizeof(value), "Remote FW  %.12s",
                        esp_app_get_description()->version);
                    else if (ui.version_page == 2) snprintf(value, sizeof(value), "VOLTRA  %.12s",
                        ui.st.firmware[0] ? ui.st.firmware : "Unavailable");
                    else snprintf(value, sizeof(value), "Remote  %s", __DATE__);
                    break;
                case 1: snprintf(value, sizeof(value), "%s", ui.st.conn == ConnState::Ready ?
                         "BLE connected" : "Disconnected"); break;
                case 2: {
                    char a[16] = "--", b[16] = "--";
                    if (ui.knob_pct >= 0) snprintf(a, sizeof(a), "%d%%", ui.knob_pct);
                    if (ui.st.battery >= 0) snprintf(b, sizeof(b), "%d%%", ui.st.battery);
                    snprintf(value, sizeof(value), "Knob %s  /  Voltra %s", a, b);
                    break;
                }
                case 3: {
                    const char *entry = ui.history ? ui.st.previous_commands[ui.history - 1] : ui.st.last_command;
                    snprintf(value, sizeof(value), "%d  %s", ui.history + 1, entry ? entry : "--");
                    break;
                }
                case 4: snprintf(value, sizeof(value), "%s", ui.reset_preview ? "Defaults selected" : "Reset options"); break;
            }
        } else if (field <= Option::Idle) {
            uint32_t ms = o.delayMs(field == Option::Rest);
            if (!ms || ms == UINT32_MAX) strcpy(value, ms ? "Off" : "Now");
            else snprintf(value, sizeof(value), "%u s", (unsigned)(ms / 1000));
        } else if (field <= Option::Active) {
            snprintf(value, sizeof(value), "%d%%", o.percent(field == Option::Dim));
        } else {
            const char *str = field == Option::Wake ? (index ? "Wake" : "Act") :
                field == Option::Speed ? speeds[index] : field == Option::Loaded ? loaded[index] :
                field == Option::Haptics ? feedback[index] : index ? "Reverse" : "Normal";
            snprintf(value, sizeof(value), "%s", str);
        }
        lv_label_set_text_fmt(ui.option_values[i], "%s%s%s", name, *name ? "   " : "", value);
        lv_obj_set_style_border_color(row, page == 2 ? (i == 4 ? C_WARN : C_BG) :
            ui.field == field ? C_CHAINS : C_TRACK, 0);
    }
}

void edit_option(int delta)
{
    if (ui.page == 2) return;
    auto &v = ui.draft.value[ui.field];
    v = clampi(int(v) + (delta > 0 ? 1 : -1), 0, Option::maximum(ui.field));
    ui.reset_preview = false;
    ui.preview_at = millis();
    ui.preview = ui.field == Option::Dim || ui.field == Option::Active;
    if (ui.draft.value[Option::Haptics]) haptics_play(ui.draft.value[Option::Haptics] == 1 ? 26 : 1);
    refresh_options();
}

void build_options()
{
    ui.scr_options = make_screen();
    const char *tabs[] = {"Light", "Dial", "Device"};
    for (int i = 0; i < 3; ++i) {
        auto *tab = ui.tabs[i] = make_pill_button(ui.scr_options, 76, 40, C_TRACK, tabs[i], nullptr);
        lv_obj_align(tab, LV_ALIGN_CENTER, (i - 1)*80, -106);
        lv_obj_add_event_cb(tab, [](lv_event_t *e) {
            ui.page = (intptr_t)lv_event_get_user_data(e);
            ui.field = ui.page == 1 ? Option::Speed : Option::Rest;
            ui.preview = false;
            refresh_options();
            feedback(1);
        }, LV_EVENT_CLICKED, (void *)(intptr_t)i);
    }
    for (int i = 0; i < 5; ++i) {
        auto *row = ui.option_rows[i] = make_pill_button(ui.scr_options, i == 4 ? 216 : 242,
            37, C_TRACK, "", &ui.option_values[i]);
        lv_obj_align(row, LV_ALIGN_CENTER, 0, -62 + i*40);
        lv_obj_set_style_text_font(ui.option_values[i], &font_poppins_16, 0);
        lv_obj_add_event_cb(row, [](lv_event_t *e) {
            const int n = (intptr_t)lv_event_get_user_data(e);
            if (ui.page == 2) {
                if (n == 0) ui.version_page = (ui.version_page + 1) % 3;
                else if (n == 3) ui.history = (ui.history + 1) % 4;
                else if (n == 4) {
                    ui.draft = {};
                    ui.reset_preview = true;
                } else return;
            } else {
                ui.field = ui.page == 1 ? n + 5 : n;
                ui.preview = ui.field == Option::Dim || ui.field == Option::Active;
                ui.preview_at = millis();
            }
            refresh_options();
            feedback(1);
        }, LV_EVENT_CLICKED, (void *)(intptr_t)i);
    }
    for (int i = 0; i < 2; ++i) {
        auto *b = make_pill_button(ui.scr_options, 82, 36, i ? C_CHAINS : C_MUTED, i ? "SAVE" : "CANCEL", nullptr);
        lv_obj_align(b, LV_ALIGN_CENTER, i ? 44 : -44, 139);
        lv_obj_add_event_cb(b, [](lv_event_t *e) {
            if (lv_event_get_user_data(e)) {
                Preferences p;
                if (!p.begin("voltra-ui", false) ||
                    p.putBytes("options-v1", &ui.draft, sizeof(ui.draft)) != sizeof(ui.draft)) {
                    feedback(47);
                    return;
                }
                p.end();
                ui.options = ui.draft;
            }
            ui.preview = false;
            ui.knob_rate.reset();
            show(Screen::Settings);
            feedback(1);
        }, LV_EVENT_CLICKED, (void *)(intptr_t)i);
    }
}

void build_settings()
{
    ui.scr_settings = make_screen();
    lv_obj_t *ring = make_ring(ui.scr_settings, C_TRACK);
    lv_arc_set_value(ring, 0);


    // 2x2 grid, in the order eccentric, chains / mountain, inverse chains. Kept inside the
    // ring: the farthest bubble edge is ~126 px from centre against the ring's 158 px.
    make_bubble(ui.bub_ecc,      ICON_ECCENTRIC, "Eccentric", ROW_ECCENTRIC, -52, -46);
    make_bubble(ui.bub_chains,   ICON_CHAINS,    "Chains",    ROW_CHAINS,     52, -46);
    make_bubble(ui.bub_mountain, ICON_MOUNTAIN,  "Mountain",  ROW_MOUNTAIN,  -52,  58);
    make_bubble(ui.bub_inverse,  ICON_INVERSE,   "Inverse",   ROW_INVERSE,    52,  58);

    auto *options = make_pill_button(ui.scr_settings, 150, 40, C_CHAINS, "OPTIONS", nullptr);
    lv_obj_align(options, LV_ALIGN_CENTER, 0, -124);
    lv_obj_add_event_cb(options, [](lv_event_t *) {
        ui.draft = ui.options;
        ui.reset_preview = ui.preview = false;
        ui.page = ui.field = ui.history = 0;
        ui.version_page = 0;
        refresh_options();
        show(Screen::Options);
        feedback(1);
    }, LV_EVENT_CLICKED, nullptr);

    // Done sits in the gap at the bottom of the ring.
    ui.btn_settings_done = make_action_button(ui.scr_settings, "DONE");
    lv_obj_set_user_data(ui.btn_settings_done, (void *)(intptr_t)ROW_CLOSE);
    lv_obj_add_event_cb(ui.btn_settings_done, on_settings_row, LV_EVENT_CLICKED, nullptr);
}

// ---------------------------------------------------------------------------
// Optional features — drop sets only.
// ---------------------------------------------------------------------------
void refresh_features()
{
    lv_label_set_text(ui.lbl_drop_toggle, ui.drop_enabled ? "DROP SETS  ON" : "DROP SETS  OFF");
    lv_obj_set_style_border_color(ui.btn_drop_toggle, ui.drop_enabled ? C_CHAINS : C_TRACK, 0);
}

[[maybe_unused]] void build_features()
{
    ui.scr_features = make_screen();
    make_ring(ui.scr_features, C_TRACK);
    lv_obj_t *title = make_label(ui.scr_features, &font_poppins_22, C_TEXT, "FEATURES");
    lv_obj_align(title, LV_ALIGN_CENTER, 0, -119);

    ui.btn_drop_toggle = make_pill_button(ui.scr_features, 226, 50, C_TRACK, "", &ui.lbl_drop_toggle);
    lv_obj_align(ui.btn_drop_toggle, LV_ALIGN_CENTER, 0, -54);
    lv_obj_add_event_cb(ui.btn_drop_toggle, [](lv_event_t *) {
        ui.drop_enabled = !ui.drop_enabled;
        { Preferences prefs; if (prefs.begin("voltra-ui", false)) { prefs.putBool("drops", ui.drop_enabled); prefs.end(); } }
        feedback(1);
        refresh_features();
        refresh_main();
    }, LV_EVENT_CLICKED, nullptr);

    lv_obj_t *configure = make_pill_button(ui.scr_features, 226, 46, C_CHAINS, "CONFIGURE DROPS", nullptr);
    lv_obj_align(configure, LV_ALIGN_CENTER, 0, 8);
    lv_obj_add_event_cb(configure, [](lv_event_t *) { feedback(1); show(Screen::DropSets); }, LV_EVENT_CLICKED, nullptr);

    lv_obj_t *done = make_action_button(ui.scr_features, "BACK");
    lv_obj_add_event_cb(done, [](lv_event_t *) { feedback(1); show(Screen::Settings); }, LV_EVENT_CLICKED, nullptr);
    refresh_features();
}

// ---------------------------------------------------------------------------
// Drop-set planner — OFFLINE ONLY. No load, unload, or BLE commands.
// ---------------------------------------------------------------------------
void refresh_drops()
{
    lv_label_set_text_fmt(ui.lbl_drop_pct, "%d%%", ui.drop_pct);
    lv_label_set_text_fmt(ui.lbl_drop_count, "%d", ui.drop_count);
    lv_obj_set_style_border_color(ui.btn_drop_pct,
                                  ui.editing_drop_pct ? C_CHAINS : C_TRACK, 0);
    lv_obj_set_style_border_color(ui.btn_drop_count,
                                  ui.editing_drop_pct ? C_TRACK : C_CHAINS, 0);
    char buf[220];
    int n = snprintf(buf, sizeof(buf), "START   %d lb\n", ui.weight);
    int current = ui.weight;
    for (int i = 0; i < ui.drop_count && n > 0 && n < (int)sizeof(buf); ++i) {
        current = (current * (100 - ui.drop_pct) + 50) / 100;
        if (current < voltra::MIN_TARGET_LB) current = voltra::MIN_TARGET_LB;
        n += snprintf(buf + n, sizeof(buf) - n, "DROP %d   %d lb\n", i + 1, current);
    }
    lv_label_set_text(ui.lbl_drop_preview, buf);
}

void on_drop_field(lv_event_t *e)
{
    ui.editing_drop_pct = lv_event_get_target(e) == ui.btn_drop_pct;
    feedback(1);
    refresh_drops();
}

void on_drop_done(lv_event_t *)
{
    feedback(1);
    show(Screen::Features);
    refresh_main();
}

[[maybe_unused]] void build_drops()
{
    ui.scr_drops = make_screen();
    lv_obj_t *ring = make_ring(ui.scr_drops, C_CHAINS);
    lv_arc_set_value(ring, 0);
    lv_obj_t *title = make_label(ui.scr_drops, &font_poppins_22, C_TEXT, "DROP SET PLANNER");
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 36);
    lv_obj_t *offline = make_label(ui.scr_drops, &font_poppins_14, C_WARN, "DEMO ONLY  /  NO RESISTANCE");
    lv_obj_align(offline, LV_ALIGN_TOP_MID, 0, 69);

    lv_obj_t *pct_title = make_label(ui.scr_drops, &font_poppins_14, C_MUTED, "DROP BY");
    lv_obj_align(pct_title, LV_ALIGN_CENTER, -78, -70);
    lv_obj_t *count_title = make_label(ui.scr_drops, &font_poppins_14, C_MUTED, "DROPS");
    lv_obj_align(count_title, LV_ALIGN_CENTER, 78, -70);

    ui.btn_drop_pct = make_pill_button(ui.scr_drops, 118, 56, C_CHAINS, "", nullptr);
    lv_obj_align(ui.btn_drop_pct, LV_ALIGN_CENTER, -78, -32);
    ui.lbl_drop_pct = make_label(ui.btn_drop_pct, &font_poppins_30, C_TEXT, "20%");
    lv_obj_center(ui.lbl_drop_pct);
    lv_obj_add_event_cb(ui.btn_drop_pct, on_drop_field, LV_EVENT_CLICKED, nullptr);

    ui.btn_drop_count = make_pill_button(ui.scr_drops, 118, 56, C_TRACK, "", nullptr);
    lv_obj_align(ui.btn_drop_count, LV_ALIGN_CENTER, 78, -32);
    ui.lbl_drop_count = make_label(ui.btn_drop_count, &font_poppins_30, C_TEXT, "3");
    lv_obj_center(ui.lbl_drop_count);
    lv_obj_add_event_cb(ui.btn_drop_count, on_drop_field, LV_EVENT_CLICKED, nullptr);

    lv_obj_t *hint = make_label(ui.scr_drops, &font_poppins_14, C_MUTED, "Tap a value, then rotate knob");
    lv_obj_align(hint, LV_ALIGN_CENTER, 0, 16);
    ui.lbl_drop_preview = make_label(ui.scr_drops, &font_poppins_18, C_TEXT, "");
    lv_obj_set_style_text_line_space(ui.lbl_drop_preview, 1, 0);
    lv_obj_align(ui.lbl_drop_preview, LV_ALIGN_CENTER, 0, 75);

    lv_obj_t *done = make_action_button(ui.scr_drops, "DONE");
    lv_obj_add_event_cb(done, on_drop_done, LV_EVENT_CLICKED, nullptr);
    refresh_drops();
}

// ---------------------------------------------------------------------------
// Connect screen
// ---------------------------------------------------------------------------
void on_device_clicked(lv_event_t *e)
{
#if VOLTRA_UI_DEMO
    (void)e;
    return;
#endif
    lv_obj_t *btn = lv_event_get_target(e);
    intptr_t idx = (intptr_t)lv_obj_get_user_data(btn);
    feedback(1);
    VClient &c = VClient::instance();
    if (idx < 0) {
        c.disconnect();
        c.scanStart();
        return;
    }
    if ((size_t)idx < ui.devs.size()) {
        c.scanStop();
        c.connectTo(ui.devs[idx]);
        show(Screen::Main);
        refresh_main();
    }
}

void on_close_clicked(lv_event_t *)
{
#if VOLTRA_UI_DEMO
    show(Screen::Main);
    return;
#endif
    feedback(1);
    VClient::instance().scanStop();
    show(Screen::Main);
    refresh_main();
}

void rebuild_device_list()
{
    lv_obj_clean(ui.list);
    const DeviceState &st = ui.st;
    if (st.connected() || st.conn == ConnState::Connecting || st.conn == ConnState::Reconnecting) {
        const char *name = st.device_name[0] ? st.device_name : "Voltra";
        char buf[48];
        snprintf(buf, sizeof(buf), "Disconnect %s", name);
        lv_obj_t *b = lv_list_add_btn(ui.list, LV_SYMBOL_CLOSE, buf);
        lv_obj_set_user_data(b, (void *)(intptr_t)-1);
        lv_obj_set_style_text_color(b, C_DANGER, 0);
        lv_obj_add_event_cb(b, on_device_clicked, LV_EVENT_CLICKED, nullptr);
    }
    for (size_t i = 0; i < ui.devs.size(); i++) {
        const FoundDevice &d = ui.devs[i];
        if (st.connected() && strcmp(d.address.c_str(), st.address) == 0) continue;
        char buf[48];
        snprintf(buf, sizeof(buf), "%s  (%d dBm)", d.name.c_str(), d.rssi);
        lv_obj_t *b = lv_list_add_btn(ui.list, LV_SYMBOL_BLUETOOTH, buf);
        lv_obj_set_user_data(b, (void *)(intptr_t)i);
        lv_obj_set_style_text_color(b, C_TEXT, 0);
        lv_obj_add_event_cb(b, on_device_clicked, LV_EVENT_CLICKED, nullptr);
    }
    if (ui.devs.empty() && !st.connected()) {
        lv_obj_t *t = lv_list_add_text(ui.list, "No Voltra found yet.\nSwitch the Voltra on.");
        lv_obj_set_style_text_color(t, C_MUTED, 0);
    }
}

void refresh_connect()
{
    const DeviceState &st = ui.st;
    if (st.conn == ConnState::Scanning) {
        lv_label_set_text(ui.lbl_conn_status, "Scanning for VTR- devices");
    } else {
        lv_label_set_text(ui.lbl_conn_status, st.status);
    }
    // The scan runs in repeating windows while this screen is open.
    lv_obj_clear_flag(ui.spinner, LV_OBJ_FLAG_HIDDEN);
}

void build_connect()
{
    ui.scr_connect = make_screen();
    lv_obj_t *ring = make_ring(ui.scr_connect, C_TRACK);
    lv_obj_set_style_arc_color(ring, C_TRACK, LV_PART_INDICATOR);
    lv_arc_set_value(ring, 0);

    lv_obj_t *title = make_label(ui.scr_connect, &font_poppins_18, C_TEXT, "CONNECT");
    lv_obj_set_style_text_letter_space(title, 2, 0);
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 34);

    ui.lbl_conn_status = make_label(ui.scr_connect, &font_poppins_14, C_MUTED, "");
    lv_obj_align(ui.lbl_conn_status, LV_ALIGN_TOP_MID, 0, 62);

    ui.spinner = lv_spinner_create(ui.scr_connect, 1200, 60);
    lv_obj_set_size(ui.spinner, 26, 26);
    lv_obj_set_style_arc_width(ui.spinner, 3, LV_PART_MAIN);
    lv_obj_set_style_arc_width(ui.spinner, 3, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(ui.spinner, C_TRACK, LV_PART_MAIN);
    lv_obj_set_style_arc_color(ui.spinner, C_UNLOADED, LV_PART_INDICATOR);
    lv_obj_align(ui.spinner, LV_ALIGN_TOP_MID, 0, 88);

    ui.list = lv_list_create(ui.scr_connect);
    lv_obj_set_size(ui.list, 236, 150);
    lv_obj_align(ui.list, LV_ALIGN_CENTER, 0, 18);
    lv_obj_set_style_bg_color(ui.list, C_CARD, 0);
    lv_obj_set_style_border_width(ui.list, 0, 0);
    lv_obj_set_style_radius(ui.list, 18, 0);
    lv_obj_set_style_pad_all(ui.list, 6, 0);
    lv_obj_set_style_text_font(ui.list, &font_poppins_16, 0);
    lv_obj_set_scrollbar_mode(ui.list, LV_SCROLLBAR_MODE_OFF);

    ui.btn_close = make_action_button(ui.scr_connect, "CLOSE");
    lv_obj_add_event_cb(ui.btn_close, on_close_clicked, LV_EVENT_CLICKED, nullptr);
}

// ---------------------------------------------------------------------------
// Periodic poll: knob, device state, debounced sends
// ---------------------------------------------------------------------------
void handle_knob(int delta)
{
    if (ui.options.value[Option::Reverse]) delta = -delta;
    if (ui.screen == Screen::Main && !VOLTRA_UI_DEMO &&
        (!ui.st.synchronized() || ui.auto_view != AutoView::Hidden ||
         ui.st.preset.pending || ui.st.weight_check.attention)) {
        ui.knob_rate.reset();
        feedback(47);
        return;
    }
    const int weight_step = ui.options.step(ui.knob_rate.step(delta, millis()), ui.st.loaded());
    // Turbo is reserved for main weight. Keep modifier controls at 1/5.
    const int step = weight_step > knobstep::STEP_COARSE_LB
                   ? knobstep::STEP_COARSE_LB : weight_step;

    switch (ui.screen) {
        case Screen::Main: {
            if (!weight_step) {
                feedback(47);
                break;
            }
            if (ui.auto_view != AutoView::Hidden) break;
            if (!VOLTRA_UI_DEMO && (ui.st.conn != ConnState::Ready || ui.st.weight < voltra::MIN_TARGET_LB)) break;
            if (set_weight(apply_step(ui.weight, delta, weight_step))) {
                feedback(26);
                refresh_main();
            }
            break;
        }
        case Screen::AdjustChains: {
            // Main-screen Chains chip: one signed axis. Negative values select
            // inverse chains; positive values select normal chains. Mountain
            // retains its existing independent settings-screen behavior.
            const bool signed_chain = ui.adj_return == Screen::Main && ui.adj_style != ChainStyle::Mountain;
            const int cur = signed_chain && ui.style == ChainStyle::Inverse
                          ? -ui.chains : style_amount(ui.adj_style);
            const int max_amount = chains_max();
            const int v = clampi(apply_step(cur, delta, step),
                                 signed_chain ? -max_amount : 0, max_amount);
            if (v != cur) {
                ChainStyle next_style = ui.adj_style;
                if (signed_chain) next_style = v < 0 ? ChainStyle::Inverse : ChainStyle::Chains;
                if (v != 0 && ui.style != next_style) {
                    ui.style = next_style;
                    ui.style_dirty = true;
                }
                ui.adj_style = next_style;
                ui.chains = v < 0 ? -v : v;
                mark_chains_changed();
                feedback(26);
                refresh_adjust();
            }
            break;
        }
        case Screen::AdjustEcc: {
            int m = ecc_max();
            int v = clampi(apply_step(ui.ecc, delta, step), -m, m);
            if (v != ui.ecc) {
                ui.ecc = v;
                mark_ecc_changed();
                feedback(26);
                refresh_adjust();
            }
            break;
        }
        case Screen::DropSets: {
            if (ui.editing_drop_pct) {
                int next = clampi(ui.drop_pct + (delta > 0 ? 5 : -5), 5, 50);
                if (next != ui.drop_pct) { ui.drop_pct = next; feedback(26); refresh_drops(); }
            } else {
                int next = clampi(ui.drop_count + (delta > 0 ? 1 : -1), 1, 5);
                if (next != ui.drop_count) { ui.drop_count = next; feedback(26); refresh_drops(); }
            }
            break;
        }
        case Screen::Options:
            edit_option(delta);
            break;
        case Screen::Features:
        case Screen::Settings:
            break;   // all four bubbles are visible at once; selection is by touch
        case Screen::Connect:
            lv_obj_scroll_by(ui.list, 0, -delta * 44, LV_ANIM_ON);
            break;
    }
}

void poll_cb(lv_timer_t *)
{
    VClient &c = VClient::instance();
    uint32_t now = millis();

    int delta = knob_take_delta();
    if (ui.notice && (delta || now - ui.notice_start >= 2200)) {
        ui.notice = nullptr;
        if (ui.screen == Screen::Main) refresh_main();
    }
    bool state_changed = !VOLTRA_UI_DEMO && c.version() != ui.last_state_version;
    bool devs_changed = !VOLTRA_UI_DEMO && c.devicesVersion() != ui.last_dev_version;

    // last_rx_ms updates for every received packet, but unchanged values do not
    // bump the client version. Refresh freshness even when the UI values are unchanged.
    if (!VOLTRA_UI_DEMO && !state_changed) ui.st.last_rx_ms = c.state().last_rx_ms;

    if (state_changed) {
        ui.last_state_version = c.version();
        const DeviceState previous = ui.st;
        ui.st = c.state();
        if (previous.synchronized() != ui.st.synchronized()) ui.knob_rate.reset();
        const bool external_load = ui.st.loaded() || ui.st.auto_loading();
        if ((ui.screen != Screen::Main && ui.screen != Screen::Connect && external_load) ||
            (ui.screen == Screen::Options &&
             (ui.st.weight_check.attention || (previous.connected() && !ui.st.connected())))) {
            if (external_load) ui.w_dirty = ui.c_dirty = ui.e_dirty = ui.style_dirty = false;
            ui.preview = false;
            show(Screen::Main);
        }
        if (ui.confirm_load && !previous.loaded() && ui.st.loaded()) {
            feedback(10);
            ui.confirm_load = false;
        }
        if (previous.weight_check.pending() && !ui.st.weight_check.pending() &&
            ui.st.conn == ConnState::Ready && previous.weight_check.target == ui.st.weight &&
            !previous.preset.pending && !ui.w_dirty && !ui.confirm_load)
            feedback(10);
        if (ui.st.preset_confirmations != previous.preset_confirmations) {
            char chain[14], ecc[14];
            format_amount(chain, sizeof(chain), ui.st.preset.chains, false);
            format_amount(ecc, sizeof(ecc), ui.st.preset.ecc, true);
            const auto &p = ui.st.preset;
            if (!p.chains && !p.ecc) snprintf(ui.result, sizeof(ui.result), "Plain weight verified");
            else snprintf(ui.result, sizeof(ui.result), "%s%s%s%s", p.chains ?
                (p.inverse ? "INV " : p.mountain ? "MTN " : "CHN ") : "", p.chains ? chain : "",
                p.ecc ? " ECC " : "", p.ecc ? ecc : "");
            ui.notice = ui.result;
            ui.notice_start = now;
            feedback(10);
        }
        if (!previous.weight_check.attention && ui.st.weight_check.attention) {
            if (ui.options.value[Option::Haptics]) haptics_play(14);
            ui.confirm_load = false;
        }
        if (ui.st.conn != ConnState::Ready ||
            (ui.st.load_sync_failed && !previous.load_sync_failed)) {
            ui.auto_load_pending_until = ui.toggle_pending_until = 0;
            ui.confirm_load = false;
            if (ui.st.load_sync_failed) {
                ui.notice = nullptr;
                feedback(47);
            }
        }
        if (ui.st.conn != ConnState::Ready) {
            ui.w_dirty = ui.c_dirty = ui.e_dirty = ui.style_dirty = false;
            ui.editing_until = 0;
        }
        if (ui.st.weight_check.attention) {
            ui.auto_load_pending_until = 0;
            if (ui.toggle_target_loaded) ui.toggle_pending_until = 0;
            ui.w_dirty = false;
            ui.editing_until = 0;
            if (ui.screen != Screen::Main) show(Screen::Main);
        }
        if (previous.weight_check.pending() && !ui.st.weight_check.pending() && !ui.w_dirty)
            ui.editing_until = 0;
        const bool tap_loading = now < ui.toggle_pending_until && ui.toggle_target_loaded;
        if (!tap_loading && !ui.auto_dismissed && !previous.loaded() && ui.st.loaded() &&
            (voltra::fitness_mode_is_auto_load(previous.fitness_mode) ||
             voltra::fitness_mode_is_auto_load(ui.st.fitness_mode))) {
            ui.auto_set_preview = true;
        }
        if (!voltra::fitness_mode_is_auto_load(ui.st.fitness_mode)) ui.auto_dismissed = false;
        if (ui.st.accessory_display != ui.last_display) {
            ui.last_display = ui.st.accessory_display;
            ui.c_dirty = ui.e_dirty = ui.style_dirty = false;
            if (!ui.w_dirty && !ui.st.weight_check.pending()) ui.editing_until = 0;
        }
        // Adopt device values unless the user is mid-edit on the dial.
        if (now >= ui.editing_until) {
            if (ui.st.weight >= voltra::MIN_TARGET_LB && !ui.w_dirty && !ui.st.weight_check.pending())
                ui.weight = ui.st.weight;
            if (lb_mode()) {
                if (!ui.c_dirty) ui.chains = ui.st.chains_lb;
                if (!ui.e_dirty) ui.ecc = ui.st.eccentric_lb;
            } else {
                if (ui.st.chains >= 0 && !ui.c_dirty) ui.chains = ui.st.chains;
                if (ui.st.eccentric_known && !ui.e_dirty) ui.ecc = ui.st.eccentric;
            }
            if (!ui.c_dirty) ui.style = device_style(ui.st);
        }
        if (now < ui.toggle_pending_until && ui.st.loaded() == ui.toggle_target_loaded) {
            ui.toggle_pending_until = 0;   // confirmed
        }
    }
    if (state_changed) {
        // A set is under way while the Voltra's workout status says so and the cable
        // has actually moved (the status turns "active" on loading, before any rep).
        // It ends the moment the status goes to resting or unloading. The fitness mode
        // cannot do this: it stays at 1 through every set after the first.
        const bool moving = ui.st.rep_phase >= 1 && ui.st.rep_phase <= 3;
        const int ws = ui.st.workout_status;
        if (!ui.st.loaded()) {
            ui.set_active = false;
        } else if (ws >= 0) {
            if (ws != voltra::WORKOUT_STATUS_ACTIVE) ui.set_active = false;
            else if (moving) ui.set_active = true;
        } else {
            // no status seen yet: fall back to the mode, which covers the first set
            const int mode = ui.st.fitness_mode >= 0 ? (ui.st.fitness_mode & 0xFF) : -1;
            if (mode == voltra::FITNESS_MODE_STRENGTH_IDLE) ui.set_active = false;
            else if (moving) ui.set_active = true;
        }
    }
    // Once real workout activity takes over, ordinary rest/set handling owns the layout.
    const bool still_ramping = voltra::fitness_mode_is_auto_load(ui.st.fitness_mode) &&
                               ui.st.direct_load_status == voltra::DIRECT_LOAD_ST_ENGAGING;
    if (ui.st.conn != ConnState::Ready || !ui.st.loaded() ||
        ui.st.workout_status == voltra::WORKOUT_STATUS_RESTING || (ui.set_active && !still_ramping))
        ui.auto_set_preview = false;
    if (ui.auto_load_pending_until && (ui.st.auto_loading() || ui.st.loaded())) {
        ui.auto_load_pending_until = 0;   // the Voltra has taken over
    }
    if (ui.auto_load_pending_until && now >= ui.auto_load_pending_until) {
        if (ui.confirm_load) { ui.confirm_load = false; feedback(47); }
        ui.auto_load_pending_until = 0;
        if (ui.screen == Screen::Main) refresh_main();
    }
    bool pending_expired = ui.toggle_pending_until && now >= ui.toggle_pending_until;
    if (pending_expired) {
        ui.toggle_pending_until = 0;
        if (ui.confirm_load) { ui.confirm_load = false; feedback(47); }
    }

    // Consume the dial only after adopting the newest BLE snapshot. Never
    // replay turns made during synchronization or let them accelerate the next edit.
    if (delta) {
        lv_disp_trig_activity(nullptr);
        const bool wake_only = ui.st.loaded() && ui.dimmed;
        if (!wake_only && !ui.st.prep.pending && !ui.st.cable_check.pending() &&
            !ui.auto_load_pending_until && !(ui.toggle_target_loaded && now < ui.toggle_pending_until))
            handle_knob(delta);
        else ui.knob_rate.reset();
    }
    flush_pending(millis());

    if (devs_changed) {
        ui.last_dev_version = c.devicesVersion();
        ui.devs = c.devices();
    }

    switch (ui.screen) {
        case Screen::Main:
            if (!ui.st.connected()) { ui.auto_load_pending_until = 0; ui.auto_dismissed = false; }
            if (state_changed || pending_expired || (ui.editing_shown && now >= ui.editing_until)) refresh_main();
            // Deadlines and animation cleanup must run even when BLE telemetry stops.
            refresh_set_layout();
            {
                const AutoView previous_view = ui.auto_view;
                refresh_auto_view(now);
                if (previous_view != AutoView::Hidden && ui.auto_view == AutoView::Hidden) refresh_main();
            }
            break;
        case Screen::Options:
            if (state_changed && ui.page == 2) refresh_options();
            break;
        case Screen::Features:
            break;
        case Screen::Settings:
            if (state_changed) refresh_settings();
            break;
        case Screen::AdjustChains:
        case Screen::AdjustEcc:
            if (state_changed) refresh_adjust();
            break;
        case Screen::DropSets:
            break;
        case Screen::Connect:
            if (state_changed || devs_changed) {
                rebuild_device_list();
                refresh_connect();
            }
            break;
    }


    if (ui.screen != Screen::Main || ui.st.conn != ConnState::Ready || ui.st.loaded() ||
        ui.auto_view != AutoView::Hidden) clear_hold_progress();
    // Mode 1 can also mean an active set. Only explicit workout status 3
    // indicates rest with the cable loaded. Keep pending actions visible.
    const bool resting = ui.st.loaded() && ui.st.workout_status == voltra::WORKOUT_STATUS_RESTING;
    const bool can_dim = ui.screen == Screen::Main && ui.st.conn == ConnState::Ready &&
        ui.st.weight >= voltra::MIN_TARGET_LB && !ui.st.auto_loading() && !still_ramping &&
        !ui.toggle_pending_until && !ui.auto_load_pending_until && !ui.st.cable_check.pending() &&
        !ui.st.weight_check.pending() && ui.auto_view == AutoView::Hidden;
    using Light = workout::Backlight;
    const auto mode = resting ? Light::Rest : can_dim && !ui.st.loaded() ? Light::Home : Light::Busy;
    const bool want_dim = ui.backlight.dimmed(ui.options, mode, now, lv_disp_get_inactive_time(nullptr), delta != 0);
    ui.dimmed = can_dim && !ui.st.prep.pending && want_dim;
    uint8_t level = ui.options.brightness(ui.dimmed);
    if (ui.screen == Screen::Options && ui.preview && now - ui.preview_at < 1800 &&
        !ui.st.loaded() && !ui.st.auto_loading()) level = ui.draft.brightness(ui.field == Option::Dim);
    if (ui.st.weight_check.attention) level = 255;
    if (level != ui.brightness && display_set_backlight(level)) ui.brightness = level;
    refresh_unload_touch_layer();


    // knob battery, every 10 s
    if (!ui.last_kbat_ms || now - ui.last_kbat_ms > 10000) {
        ui.last_kbat_ms = now;
        int pct = battery_percent();
        if (pct != ui.knob_pct) {
            ui.knob_pct = pct;
            if (ui.screen == Screen::Main) refresh_main();
            if (ui.screen == Screen::Options && ui.page == 2) refresh_options();
        }
        if (pct >= 0) {
            const char *sym = pct > 80 ? LV_SYMBOL_BATTERY_FULL : pct > 60 ? LV_SYMBOL_BATTERY_3
                            : pct > 40 ? LV_SYMBOL_BATTERY_2 : pct > 15 ? LV_SYMBOL_BATTERY_1 : LV_SYMBOL_BATTERY_EMPTY;
            lv_label_set_text_fmt(ui.lbl_kbat, "%s %d%%", sym, pct);
        } else {
            lv_label_set_text(ui.lbl_kbat, LV_SYMBOL_USB);
        }
    }
}

}  // namespace

void ui_init()
{
    { Preferences prefs; if (prefs.begin("voltra-ui", true)) { ui.drop_enabled = false; prefs.end(); } }
    Preferences settings;
    if (settings.begin("voltra-ui", true)) {
        workout::Options saved;
        if (settings.getBytesLength("options-v1") == sizeof(saved) &&
            settings.getBytes("options-v1", &saved, sizeof(saved)) == sizeof(saved) && saved.valid())
            ui.options = saved;
        settings.end();
    }
    build_main();
    build_options();
    build_settings();
    // Retired planner screens have no navigation entry. Keep their widgets out of the LVGL heap.
    build_adjust();
    build_connect();

    build_unload_touch_layer();
    lv_scr_load(ui.scr_main);
    ui.st = VClient::instance().state();
    refresh_main();
    refresh_unload_touch_layer();
    lv_timer_create(poll_cb, 25, nullptr);
}
