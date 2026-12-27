#include "polling.h"
#include "settings.h"
#include "dual.h"
#include "bt.h"
#include "usb.h"
#include "utils.h"
#include <iterator>

namespace {
struct Color { uint8_t r, g, b; };
struct Rate { uint8_t interval_ms; Color color; };

// Order matches the BOOTSEL cycle and the saved mode index.
constexpr Rate rates[] = {
    {4, {0, 255, 0}}, // 250 Hz
    {2, {0, 0, 255}}, // 500 Hz
    {1, {255, 0, 0}}, // 1000 Hz
};
constexpr unsigned ticks_per_second = 10;

static_assert(std::size(rates) == rate_count);
uint8_t mode = default_rate;

const Rate &selected() {
    return rates[mode];
}

Color saved_color;
uint8_t flash_on, flash_off;
unsigned remaining;
bool restoring;

void set_color(SetStateData &state, Color color) {
    state.AllowLedColor = 1;
    state.LedRed = color.r;
    state.LedGreen = color.g;
    state.LedBlue = color.b;
}

void set_color(uint8_t *payload, Color color, bool restore) {
    payload[0] |= 0x06; // color and flash timing only
    payload[5] = color.r;
    payload[6] = color.g;
    payload[7] = color.b;
    payload[8] = restore ? flash_on : 0;
    payload[9] = restore ? flash_off : 0;
}

bool paint(Color color, bool restore = false) {
    if (is4()) {
        uint8_t payload[10]{};
        set_color(payload, color, restore);
        return ds4::ds4_output(payload, sizeof(payload));
    }
    SetStateData state{};
    set_color(state, color);
    return update_state(state);
}

void show_rate(unsigned seconds) {
    if (model == Model::probing) return;
    restoring = false;
    remaining = seconds * ticks_per_second;
    paint(selected().color);
}
}

void rate_init() {
    mode = load_rate();
}

uint8_t rate_interval_ms() {
    return selected().interval_ms;
}

void rate_cycle() {
    const auto next = (mode + 1) % std::size(rates);
    if (!save_rate(next)) return;
    mode = next;
    if (model != Model::probing) usb_reconnect();
    rate_show();
}

void rate_reset() {
    saved_color = {idle_lightbar_level, idle_lightbar_level, idle_lightbar_level};
    remaining = 0;
    restoring = false;
    flash_on = flash_off = 0;
}

void rate_show() {
    show_rate(4);
}

void rate_show_on_connect() {
    show_rate(6);
}

void rate_tick() {
    if (remaining) {
        --remaining;
        if (!remaining) restoring = true;
        else if (remaining % ticks_per_second == 0) paint(selected().color);
    }
    // Retry if the Bluetooth send queue was full.
    if (restoring && paint(saved_color, true)) restoring = false;
}

// Save game updates even during the display so the latest color returns.
// All other fields, including rumble and triggers, pass through unchanged.
void rate_filter(SetStateData &state) {
    if (state.AllowLedColor) saved_color = {state.LedRed, state.LedGreen, state.LedBlue};
    if (!remaining) return;
    state.ResetLights = 0;
    set_color(state, selected().color);
}

void rate_filter_ds4(uint8_t *p) {
    if (p[0] & 2) saved_color = {p[5], p[6], p[7]};
    if (p[0] & 4) {
        flash_on = p[8];
        flash_off = p[9];
    }
    if (remaining) set_color(p, selected().color, false);
}
