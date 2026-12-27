#include "button_functions.h"
#include "bt.h"
#include "polling.h"
#include <cstdio>
#include "pico/time.h"
#include "pico/flash.h"
#include "hardware/gpio.h"
#include "hardware/sync.h"
#include "hardware/structs/ioqspi.h"
#include "hardware/structs/sio.h"
#include "pico/bootrom.h"
#if PICO_RP2350
#include "hardware/regs/sio.h"
#endif

// Each read parks the audio core. Poll faster only during a click sequence
// or while confirming a change in the physical button level.
static constexpr uint32_t IDLE_POLL_MS = 25;
static constexpr uint32_t ACTIVE_POLL_MS = 10;
static constexpr uint32_t CLICK_WINDOW_MS = 500;
static constexpr uint32_t CHECK_MS = 700;
static constexpr uint32_t CLEAR_MS = 8000;
static bool clear_allowed;
static bool connected_on_press;

enum class Gesture { idle, pressing, held, waiting };
static Gesture gesture = Gesture::idle;
static bool edge_pending = false;
static uint32_t gesture_since_ms = 0;
static int button_click_count = 0;
static uint32_t button_last_check_ms = 0;
static uint32_t last_service_ms = 0;

// Read BOOTSEL by briefly floating the QSPI CSn line. Must run with both cores
// in a known-safe state - if core 1 does an XIP read while CSn is floating it
// gets garbage and the CYW43 driver misbehaves (immediate BT disconnect on audio
// start). flash_safe_execute() handles the multicore coordination - the same SDK
// mechanism BTstack uses for its TLV flash writes.
static void __no_inline_not_in_flash_func(button_read_cb)(void *param) {
    bool *out = (bool *) param;
    const uint CS_PIN_INDEX = 1;

    hw_write_masked(&ioqspi_hw->io[CS_PIN_INDEX].ctrl,
                    GPIO_OVERRIDE_LOW << IO_QSPI_GPIO_QSPI_SS_CTRL_OEOVER_LSB,
                    IO_QSPI_GPIO_QSPI_SS_CTRL_OEOVER_BITS);

    // Keep the settling delay while the flash chip-select pin floats.
    volatile int delay = 1000;
    while (delay) delay = delay - 1;

#if PICO_RP2350
    *out = !(sio_hw->gpio_hi_in & SIO_GPIO_HI_IN_QSPI_CSN_BITS);
#else
    *out = !(sio_hw->gpio_hi_in & (1u << CS_PIN_INDEX));
#endif

    hw_write_masked(&ioqspi_hw->io[CS_PIN_INDEX].ctrl,
                    GPIO_OVERRIDE_NORMAL << IO_QSPI_GPIO_QSPI_SS_CTRL_OEOVER_LSB,
                    IO_QSPI_GPIO_QSPI_SS_CTRL_OEOVER_BITS);
}

// Act on a completed click sequence once the inter-click window closes.
static void button_dispatch(int clicks) {
    if (clicks <= 1) {
        // A pad may have connected during the half-second double-click window.
        if (connected_on_press == bt_is_connected()) bt_bootsel_click_action();
    } else if (clicks == 2) {
        rate_cycle();
    } else {
        // triple click -> reboot into BOOTSEL (USB mass storage) for reflashing.
        printf("[BTN] BOOTSEL triple click - reboot to BOOTSEL\n");
        reset_usb_boot(0, 0); // noreturn
    }
}

// Dispatch single / double / triple click + hold:
//   - hold while connected shows the rate. Only a disconnected long hold clears bonds.
//   - 1 click  -> pair / switch        2 clicks -> polling rate        3 clicks -> BOOTSEL
// Clicks are counted across the inter-click window; the action fires when it closes.
void button_check() {
    const uint32_t now = to_ms_since_boot(get_absolute_time());
    if (now - last_service_ms >= 100) {
        last_service_ms = now;
        rate_tick();
        bt_blacklist_persist_if_dirty();
    }

    const bool active = edge_pending || gesture == Gesture::pressing || gesture == Gesture::waiting;
    if (now - button_last_check_ms < (active ? ACTIVE_POLL_MS : IDLE_POLL_MS)) return;
    button_last_check_ms = now;

    bool pressed = false;
    // A failed safe read is not a release. Require two matching samples
    // before counting either edge, so switch bounce cannot add a click.
    if (flash_safe_execute(button_read_cb, &pressed, 100) != PICO_OK) return;
    const bool was_pressed = gesture == Gesture::pressing || gesture == Gesture::held;
    if (pressed != was_pressed && !edge_pending) {
        edge_pending = true;
        if (pressed) {
            clear_allowed = !bt_is_connected();
            if (gesture == Gesture::idle) connected_on_press = !clear_allowed;
        }
        return;
    }
    edge_pending = false;

    const uint32_t elapsed = now - gesture_since_ms;
    switch (gesture) {
        case Gesture::idle:
        case Gesture::waiting:
            if (pressed) {
                gesture = Gesture::pressing;
                gesture_since_ms = now;
                if (bt_is_connected()) clear_allowed = false;
            } else if (gesture == Gesture::waiting && elapsed >= CLICK_WINDOW_MS) {
                const int clicks = button_click_count;
                button_click_count = 0;
                gesture = Gesture::idle;
                button_dispatch(clicks);
            }
            break;
        case Gesture::pressing:
            if (pressed) {
                if (bt_is_connected()) clear_allowed = false;
                if (elapsed >= CHECK_MS && !clear_allowed) {
                    button_click_count = 0;
                    gesture = Gesture::held;
                    rate_show();
                } else if (elapsed >= CLEAR_MS) {
                    button_click_count = 0;
                    gesture = Gesture::held;
                    bt_bootsel_hold_action();
                }
            } else {
                if (elapsed >= CHECK_MS) {
                    button_click_count = 0;
                    gesture = Gesture::idle;
                    break;
                }
                // released before the hold threshold -> count this click and
                // wait to see whether more clicks follow
                button_click_count++;
                gesture = Gesture::waiting;
                gesture_since_ms = now;
            }
            break;
        case Gesture::held: // HELD - hold already fired, wait for release
            if (!pressed) gesture = Gesture::idle;
            break;
    }
}
