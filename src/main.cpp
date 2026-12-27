#include <algorithm>
#include "polling.h"
#include "dual.h"
//
// Created by awalol on 2026/3/4.
//

#include <cstdio>
#include "bsp/board_api.h"
#include "bt.h"
#include "button_functions.h"
#include "utils.h"
#include "audio.h"
#include "btstack_util.h"
#include "usb.h"
#include "hardware/clocks.h"
#include "hardware/vreg.h"
#include "hardware/watchdog.h"
#include "pico/cyw43_arch.h"
#include "pico/time.h"
#include "battery_led.h"

uint8_t reportSeqCounter = 0;
bool spk_active = false;

USBGetStateData interrupt_in_data{
    .LeftStickX = 128,
    .LeftStickY = 128,
    .RightStickX = 128,
    .RightStickY = 128,
    .DPad = None,
    .Touch = {.Finger = {{.NotTouching = 1}, {.NotTouching = 1}}},
};

static uint8_t pad4[63];
static_assert(sizeof(interrupt_in_data) == sizeof(pad4));

// Keep timestamps, accelerometer and battery/headset status intact.
void release_inputs() {
    if (is4()) {
        std::fill_n(pad4, 4, 0x80);
        pad4[4] = 8; // neutral hat, no face buttons
        pad4[5] = pad4[7] = pad4[8] = 0;
        pad4[6] &= 0xfc; // preserve the rolling counter
        std::fill_n(pad4 + 12, 6, 0); // gyro
        // Send one touch frame with both contacts lifted.
        pad4[32] = 1;
        ++pad4[33];
        pad4[34] |= 0x80;
        pad4[38] |= 0x80;
        return;
    }
    auto &r = interrupt_in_data;
    r.LeftStickX = r.LeftStickY = r.RightStickX = r.RightStickY = 128;
    r.TriggerLeft = r.TriggerRight = 0;
    r.DPad = None;
    r.ButtonSquare = r.ButtonCross = r.ButtonCircle = r.ButtonTriangle = 0;
    r.ButtonL1 = r.ButtonR1 = r.ButtonL2 = r.ButtonR2 = 0;
    r.ButtonCreate = r.ButtonOptions = r.ButtonL3 = r.ButtonR3 = 0;
    r.ButtonHome = r.ButtonPad = r.ButtonMute = 0;
    r.ButtonLeftFunction = r.ButtonRightFunction = r.ButtonLeftPaddle = r.ButtonRightPaddle = 0;
    r.AngularVelocityX = r.AngularVelocityY = r.AngularVelocityZ = 0;
    r.Touch.Finger[0].NotTouching = r.Touch.Finger[1].NotTouching = 1;
}

void __not_in_flash_func(interrupt_loop)() {
    if (usb_reconfiguring || !tud_hid_ready()) return;
    // TinyUSB copies the current report into the HID endpoint buffer.
    switch (model) {
        case Model::ds4: tud_hid_report(1, pad4, sizeof(pad4)); break;
        case Model::ds5: tud_hid_report(1, &interrupt_in_data, sizeof(interrupt_in_data)); break;
        case Model::probing: break;
    }
}

void __not_in_flash_func(on_bt_data)(CHANNEL_TYPE channel, uint8_t *data, uint16_t len) {
    if (is4()) {
        if (channel != INTERRUPT || len < 67 || data[0] != 0xa1 || data[1] < 0x11 || data[1] > 0x19) return;
        if (data[1] != 0x11) {
            ds4::audio_mic_bt_data(data, len);
            if (data[36] > 4) return;
        }
        ds4::set_headset(data[33] & 0x20);
        memcpy(pad4, data + 4, sizeof(pad4));
        bt_note_input();
        return;
    }
    if (channel == INTERRUPT && len > 2 && (data[0] == 0xa1 || data == state_init_data) && data[1] == 0x31) {
        // Mic audio: controller signals mic payload via bit1 of data[2];
        // the opus-encoded mic frame starts at data+4.
        if ((data[2] >> 1) & 1) {
            if (len >= 4) {
                mic_add_queue(data + 4, len - 4);
            }
            return;
        }
        if (len < 3 + sizeof(interrupt_in_data)) {
            return;
        }
        if ((data[56] & 1) != interrupt_in_data.PluggedHeadphones) {
            set_headset(data[56] & 1);
        }
        // Keep MuteLight in sync with the controller's current mute state,
        // primarily for handling USB Audio mute commands.
        if (((data[56] >> 2) & 1) != interrupt_in_data.MicMuted) {
            const SetStateData state{
                .AllowMuteLight = 1,
                .MuteLightMode = ((data[56] >> 2) & 1) ? MuteLight::On : MuteLight::Off,
            };
            update_state(state);
        }
        memcpy(&interrupt_in_data, data + 3, sizeof(interrupt_in_data));
        if (data != state_init_data) bt_note_input();
        battery_led_note_report();
    }
}

// Invoked when received GET_REPORT control request
// Application must fill buffer report's content and return its length.
// Return zero will cause the stack to STALL request
uint16_t tud_hid_get_report_cb(uint8_t itf, uint8_t report_id, hid_report_type_t report_type, uint8_t *buffer,
                               uint16_t reqlen) {
    if (itf != 0 || report_type != HID_REPORT_TYPE_FEATURE) return 0;
    // Keep reserved reports F6..FB local to the bridge.
    if (report_id >= 0xf6 && report_id <= 0xfb) return 0;
    if (is4()) return ds4::feature(report_id, buffer, reqlen);

    // Query live profile slots and test results. Other features are cached.
    const bool live = report_id == 0x81 || (report_id >= 0x70 && report_id <= 0x7B);
    const auto data = live ? get_feature_data_live(report_id, 250)
                           : get_feature_data(report_id);
    const auto n = std::min<size_t>(data.size(), reqlen);
    if (n) memcpy(buffer, data.data(), n);
    return static_cast<uint16_t>(n);
}

bool tud_audio_set_itf_cb(uint8_t rhport, tusb_control_request_t const *p_request) {
    (void) rhport;
    uint8_t const itf = tu_u16_low(p_request->wIndex); // wInterface
    uint8_t const alt = tu_u16_low(p_request->wValue); // bAlternateSetting

    if (itf == 1) {
        printf("[AUDIO] Set interface Speaker to alternate setting %d\n", alt);
        spk_active = alt;
    }
    if (itf == 2) { // ITF_NUM_AUDIO_STREAMING_IN (microphone)
        printf("[AUDIO] Set interface Microphone to alternate setting %d\n", alt);
        if (is4()) ds4::set_mic_active(alt); else set_mic_active(alt);
    }

    return true;
}

// Output report 0x02 (SetStateData, without the report id) from the host,
// sent to the controller as BT output report 0x31.
static void forward_output_report(uint8_t const *data, uint16_t len) {
    // An output report with no body has nothing to forward.
    if (len == 0) {
        return;
    }
    uint8_t outputData[78]{};
    outputData[0] = 0x31;
    outputData[1] = reportSeqCounter << 4;
    reportSeqCounter = (reportSeqCounter + 1) & 0x0F;
    outputData[2] = 0x10;
    SetStateData state{};
    // A short report fills only what it carries; the rest stays zero
    // instead of being read from past the end of the transfer.
    const uint16_t n = len < sizeof(SetStateData) ? len : (uint16_t) sizeof(SetStateData);
    memcpy(&state, data, n);

    rate_filter(state);
    state.AllowAudioControl2 = 1;
    state.SpeakerCompPreGain = 2; // Stock bridge speaker gain.
    // Linux hid-playstation sends AudioControl 0 / 0x30 on every headset
    // plug/unplug; with NoiseCancelEnable cleared the speaker is attenuated
    // (#263), so keep it set here too.
    if (state.AllowAudioControl) {
        state.NoiseCancelEnable = 1;
    }
    memcpy(outputData + 3, &state, sizeof(SetStateData));
    bt_write(outputData, sizeof(outputData));
#if ENABLE_VERBOSE
    printf_hexdump(outputData,sizeof(outputData));
#endif
}

// Invoked when received SET_REPORT control request or
// received data on OUT endpoint ( Report ID = 0, Type = 0 )
void tud_hid_set_report_cb(uint8_t itf, uint8_t report_id, hid_report_type_t report_type, uint8_t const *buffer,
                           uint16_t bufsize) {
    if (itf != 0) return;
    if (is4()) {
        if (!report_id && bufsize > 1 && buffer[0] == 5)
            ds4::output(buffer + 1, bufsize - 1);
        else if (report_id == 5 && report_type == HID_REPORT_TYPE_OUTPUT)
            ds4::output(buffer, bufsize);
        return;
    }

    // Feature reports written by the host must reach the controller: 0x80 is
    // the test command / DSE unlock, 0x60-0x62 are profile blocks.
    // set_feature_data() adds the 0x53 BT wrapper and recomputes the CRC that
    // the USB path leaves as zero (USB does not validate it, BT does).
    if (report_type == HID_REPORT_TYPE_FEATURE &&
        (report_id == 0x80 || (report_id >= 0x60 && report_id <= 0x62))) {
        // TinyUSB owns this buffer and the BT pump can re-enter USB printf,
        // so copy it before touching anything else.
        uint8_t buf_copy[CFG_TUD_HID_EP_BUFSIZE];
        const uint16_t n = bufsize < sizeof(buf_copy) ? bufsize : (uint16_t) sizeof(buf_copy);
        memcpy(buf_copy, buffer, n);
        set_feature_data(report_id, buf_copy, n);
        return;
    }

    // Output report 0x02 arrives on the interrupt OUT endpoint (report_id 0,
    // the id in buffer[0]) or, e.g. from HidD_SetOutputReport, as SET_REPORT
    // on the control pipe (report_id 2, TinyUSB has stripped the id).
    if (report_id == 0 && bufsize > 0 && buffer[0] == 0x02) {
        forward_output_report(buffer + 1, bufsize - 1);
    } else if (report_type == HID_REPORT_TYPE_OUTPUT && report_id == 0x02) {
        forward_output_report(buffer, bufsize);
    }
}

int main() {
    vreg_set_voltage(VREG_VOLTAGE_DEFAULT);
    board_init();
    rate_init();
    tusb_rhport_init_t dev_init = {
        .role = TUSB_ROLE_DEVICE,
        .speed = TUSB_SPEED_FULL
    };
    tusb_init(BOARD_TUD_RHPORT, &dev_init);
    sleep_ms(150);
    tud_disconnect();
    board_init_after_tusb();

    if (cyw43_arch_init()) {
        // Returning here hangs the board (the watchdog isn't armed yet) until
        // it is unplugged; reboot instead so the next boot retries.
        printf("Failed to initialize CYW43, rebooting\n");
        sleep_ms(500);
        watchdog_reboot(0, 0, 0);
        while (true) {
            tight_loop_contents();
        }
    }
    cyw43_arch_gpio_put(CYW43_WL_GPIO_LED_PIN, false);

#ifdef CYW43_WL_GPIO_SMPS_PIN
    cyw43_arch_gpio_put(CYW43_WL_GPIO_SMPS_PIN, true);
#endif

    battery_led_init();

    if (watchdog_caused_reboot()) {
        printf("Rebooted by Watchdog!\n");
        // 当崩溃重启以后，闪三下灯
        for (int i = 0; i < 6; i++) {
            if (i % 2 == 0) {
                cyw43_arch_gpio_put(CYW43_WL_GPIO_LED_PIN, true);
            } else {
                cyw43_arch_gpio_put(CYW43_WL_GPIO_LED_PIN, false);
            }
            sleep_ms(500);
        }
    } else {
        printf("Clean boot\n");
    }

    bt_register_data_callback(on_bt_data);
    bt_init();

    ds4::audio_init();
    audio_init();

    watchdog_enable(1000, true);

    while (1) {
        watchdog_update();
        cyw43_arch_poll();
        tud_task();
        usb_suspend_task();
        probe_task();
        switch (model) {
            case Model::probing:
                break;
            case Model::ds4:
                ds4::jack_task();
                if (ds4::audio_exposed) ds4::audio_loop();
                break;
            case Model::ds5:
                audio_loop();
                break;
        }
        interrupt_loop();
        battery_led_tick();
        button_check();
        bt_inquiring_led();
    }
}
