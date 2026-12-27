#include "polling.h"
#include "dual.h"
#include "bt.h"
#include "utils.h"
#include "bsp/board_api.h"
#include <algorithm>
#include <cstring>
namespace ds4 {
static uint8_t ds4_out_hdr2 = 0x20;

void ds4_set_output_hdr2(uint8_t v) {
    ds4_out_hdr2 = v;
}

uint8_t ds4_get_output_hdr2() {
    return ds4_out_hdr2;
}

// Start/stop headset-mic streaming: EnableMic bit 2 makes the controller
// switch its input reports from 0x11 to 0x13 (state + one SBC mic frame).
// The header only takes effect with the next output report, so send a
// no-op one immediately.
void ds4_enable_mic(bool on) {
    ds4_set_output_hdr2(on ? 0x24 : 0x20);
    // Carry a mic volume with the enable: VolumeMic 0x00 has "special
    // behavior" (psdevwiki) and the enable was only seen to take effect on
    // an output that also set volumes. 0x40 is max gain: a real DS4 v2 runs
    // its mic hot (near full-scale output), so a lower value reads as
    // quieter than the real pad.
    uint8_t payload[31]{};
    payload[0] = 0x40;  // EnableVolumeMicUpdate
    payload[20] = on ? 0x40 : 0x00; // VolumeMic (0x01..0x40)
    ds4_output(payload, sizeof(payload));
}

bool ds4_output(const uint8_t *payload, uint16_t payload_len) {
    uint8_t pkt[78]{}; // 0x11 report: 74 data + 4 CRC
    pkt[0] = 0x11;
    pkt[1] = 0xC0; // HID + CRC
    pkt[2] = ds4_out_hdr2;
    if (payload_len > 71) payload_len = 71;
    memcpy(pkt + 3, payload, payload_len);
    return bt_write(pkt, sizeof(pkt));
}

void ds4_set_led(uint8_t r, uint8_t g, uint8_t b) {
    uint8_t payload[31]{};
    payload[0] = 0x02; // enable LED
    payload[5] = r;
    payload[6] = g;
    payload[7] = b;
    ds4_output(payload, sizeof(payload));
}

// Headset left/right and builtin-speaker volume, 0-255. The mic-volume field
// is deliberately left out (EnableVolumeMicUpdate, bit 0x40, cleared):
// ds4_enable_mic owns the mic gain, and updating it here would let a host
// speaker-volume change stomp it to 0 and mute the headset mic mid-session.
void ds4_set_volume(uint8_t left, uint8_t right, uint8_t speaker) {
    uint8_t payload[31]{};
    payload[0] = 0xB0; // update headset L/R (0x10/0x20) + speaker (0x80) only
    payload[18] = left;
    payload[19] = right;
    payload[21] = speaker;
    ds4_output(payload, sizeof(payload));
}

void begin() {
    ds4_set_output_hdr2(0x20);
    usb_audio_reset_volume_sync();
    get_feature_data(0xA3);
    get_feature_data(0x06);
    ds4_set_led(idle_lightbar_level, idle_lightbar_level, idle_lightbar_level);
    ds4_set_volume(0x50,0x50,0x50);
}
void output(const uint8_t *p, uint16_t n) {
    uint8_t payload[31]{};
    memcpy(payload,p,std::min<size_t>(n,sizeof(payload)));
    rate_filter_ds4(payload);
    ds4_output(payload,sizeof(payload));
}
static void ds4_calib_bt_to_usb(const uint8_t *bt, uint8_t *usb) {
    memcpy(usb, bt, 36);
    usb[6] = bt[6];   usb[7] = bt[7];   // gyro pitch plus
    usb[8] = bt[12];  usb[9] = bt[13];  // gyro pitch minus
    usb[10] = bt[8];  usb[11] = bt[9];  // gyro yaw plus
    usb[12] = bt[14]; usb[13] = bt[15]; // gyro yaw minus
    usb[14] = bt[10]; usb[15] = bt[11]; // gyro roll plus
    usb[16] = bt[16]; usb[17] = bt[17]; // gyro roll minus
}

uint16_t feature(uint8_t report_id,uint8_t* buffer,uint16_t reqlen) {
    // Auth (0xF0-0xF3): we can't proxy PS4 license auth; stall.
    if (report_id >= 0xF0 && report_id <= 0xF3) {
        return 0;
    }

    // 0x12 / 0x81: controller MAC (+ paired host MAC for 0x12). Synthesized
    // from the BT layer instead of a controller round-trip.
    if (report_id == 0x12 && reqlen >= 15) {
        uint8_t mac[6], host[6];
        bt_get_controller_mac(mac);
        bt_get_local_mac(host);
        memset(buffer, 0, 15);
        // MAC byte order is reversed (LSB first) in the report.
        for (int i = 0; i < 6; i++) buffer[i] = mac[5 - i];
        buffer[6] = 0x08;
        buffer[7] = 0x25;
        buffer[8] = 0x00;
        for (int i = 0; i < 6; i++) buffer[9 + i] = host[5 - i];
        return 15;
    }
    if (report_id == 0x81 && reqlen >= 6) {
        uint8_t mac[6];
        bt_get_controller_mac(mac);
        for (int i = 0; i < 6; i++) buffer[i] = mac[5 - i];
        return 6;
    }

    // Calibration: host asks for USB report 0x02; the data lives in BT report
    // 0x05 (already fetched at connect; re-request if the cache is cold).
    if (report_id == 0x02) {
        std::vector<uint8_t> calib = get_feature_data(0x05);
        // Cached vector: [36 bytes calibration][CRC-32]
        if (calib.size() < 36 || reqlen < 36) {
            return 0;
        }
        ds4_calib_bt_to_usb(calib.data(), buffer);
        return 36;
    }

    // Everything else: forward to the controller under the same report id.
    // BT feature responses carry a trailing CRC-32 that USB must not see.
    std::vector<uint8_t> feature_data = get_feature_data(report_id);
    if (feature_data.size() <= 4) {
        return 0;
    }
    uint16_t payload_len = feature_data.size() - 4;
    if (payload_len > reqlen) payload_len = reqlen;
    memcpy(buffer, feature_data.data(), payload_len);

    // 0xA3 firmware info: the BT payload is 3 bytes shorter than the USB
    // report. hid-playstation ("expected 49 got 45") and the dualshock-tools
    // clone check both require the full 48+id bytes; every field they parse
    // (build date, hw/sw versions, all < offset 0x2d) fits in the BT payload,
    // so zero-pad the tail.
    constexpr uint16_t A3_USB_PAYLOAD_LEN = 48;
    if (report_id == 0xA3 && payload_len < A3_USB_PAYLOAD_LEN && reqlen >= A3_USB_PAYLOAD_LEN) {
        memset(buffer + payload_len, 0, A3_USB_PAYLOAD_LEN - payload_len);
        payload_len = A3_USB_PAYLOAD_LEN;
    }
    return payload_len;
}

uint8_t mute[2] = {}; // 0: SPEAKER(0x02) 1: MIC(0x05)
// 0: SPEAKER(0x02) 1: MIC(0x05). Mic seed kept within the advertised
// -23.25..+24 dB range so GET_CUR is never out of bounds before the host
// sets it. The mic gain to the controller is fixed regardless, so this only
// affects the value echoed on the USB control.
float volume[2] = {0.0f, 0.0f};

// Whether the host has set/read the speaker volume yet. Until then, GET_CUR
// seeds volume[0] at full volume. After that, GET_CUR must return
// exactly what the host last SET: the Linux kernel probes the control with a
// SET_CUR/GET_CUR round-trip (check_sticky_volume_control in
// sound/usb/mixer.c) and, when the readback doesn't match, flags the mixer as
// "sticky", drops the volume control, and pins it at max ("sticky mixer
// values ... disabling" in dmesg). The host then falls back to software
// volume and this firmware's dB->byte mapping is never exercised.
static bool spk_volume_synced = false;

void usb_audio_reset_volume_sync() {
    spk_volume_synced = false;
}

#define UAC1_ENTITY_SPK_FEATURE_UNIT    0x02
#define UAC1_ENTITY_MIC_FEATURE_UNIT    0x05

// Measured via a headphone-jack -> line-in RMS sweep (2026-07-14):
// the DS4 headphone amp is linear in dB at 1.0 dB per byte step (0.97 measured)
// from byte ~20 up to byte 80, and saturates hard at byte 80 -- bytes 80..255
// are identical to within 0.01 dB. So the byte value IS a dB attenuation
// relative to max: byte = 80 + dB. The usable amp range is -60..0 dB.
#define DS4_VOLUME_SAT 80.0f

// The feature unit advertises the real DS4 v2's speaker range (-73..-1 dB) for
// USB indistinguishability, which is wider than the amp's usable -60..0 dB. The
// host-set dB (stored raw in volume[0] so GET_CUR echoes it exactly) is
// linearly rescaled from the advertised span onto the usable span before the
// byte mapping, so the full slider travel still spans the amp's full range.
#define SPK_ADV_MIN_DB (-73.0f)
#define SPK_ADV_MAX_DB (-1.0f)
#define SPK_USABLE_MIN_DB (-60.0f)
#define SPK_USABLE_MAX_DB (0.0f)

// Push the current USB mute/volume state to the controller as a DS4 0x11
// volume report. volume[0] is the host-set dB in the advertised range.
static void ds4_push_volume() {
    uint8_t level = 0;
    if (!mute[0]) {
        float adv = volume[0];
        if (adv < SPK_ADV_MIN_DB) adv = SPK_ADV_MIN_DB;
        if (adv > SPK_ADV_MAX_DB) adv = SPK_ADV_MAX_DB;
        const float frac = (adv - SPK_ADV_MIN_DB) / (SPK_ADV_MAX_DB - SPK_ADV_MIN_DB);
        const float usable = SPK_USABLE_MIN_DB + frac * (SPK_USABLE_MAX_DB - SPK_USABLE_MIN_DB);
        float v = DS4_VOLUME_SAT + usable;
        if (v < 0.0f) v = 0.0f;
        if (v > DS4_VOLUME_SAT) v = DS4_VOLUME_SAT;
        level = static_cast<uint8_t>(v + 0.5f);
    }
    ds4_set_volume(level, level, level);
}

/*int main() {
    board_init();

    tusb_rhport_init_t dev_init = {
        .role = TUSB_ROLE_DEVICE,
        .speed = TUSB_SPEED_AUTO
    };
    tusb_init(BOARD_TUD_RHPORT, &dev_init);

    board_init_after_tusb();

    while (1) {
        tud_task();
    }
}*/

//--------------------------------------------------------------------+
// Audio Callback Functions
//--------------------------------------------------------------------+

//--------------------------------------------------------------------+
// UAC1 Helper Functions
//--------------------------------------------------------------------+

static bool audio10_set_req_entity(tusb_control_request_t const *p_request, uint8_t *pBuff) {
    uint8_t channelNum = TU_U16_LOW(p_request->wValue);
    uint8_t ctrlSel = TU_U16_HIGH(p_request->wValue);
    uint8_t entityID = TU_U16_HIGH(p_request->wIndex);
    uint8_t index = entityID == UAC1_ENTITY_SPK_FEATURE_UNIT ? 0 : 1;

    // If request is for our speaker feature unit
    if (entityID == UAC1_ENTITY_SPK_FEATURE_UNIT || entityID == UAC1_ENTITY_MIC_FEATURE_UNIT) {
        switch (ctrlSel) {
            case AUDIO10_FU_CTRL_MUTE:
                switch (p_request->bRequest) {
                    case AUDIO10_CS_REQ_SET_CUR: {
                        // Only 1st form is supported
                        TU_VERIFY(p_request->wLength == 1);

                        mute[index] = pBuff[0];
                        ds4_push_volume();

                        TU_LOG2("    Set Mute: %d of entity: %u\r\n", mute[index], entityID);
                        return true;
                    }

                    default:
                        return false; // not supported
                }

            case AUDIO10_FU_CTRL_VOLUME:
                switch (p_request->bRequest) {
                    case AUDIO10_CS_REQ_SET_CUR:
                        // Only 1st form is supported
                        TU_VERIFY(p_request->wLength == 2);

                        volume[index] = static_cast<float>(*reinterpret_cast<int16_t const *>(pBuff)) / 256;
                        if (entityID == UAC1_ENTITY_SPK_FEATURE_UNIT) {
                            spk_volume_synced = true;
                            ds4_push_volume();
                        }
                        // The DS4 headset mic uses a fixed gain.

                        TU_LOG2("    Set Volume: %d dB of entity: %u\r\n", volume[index], entityID);
                        return true;

                    default:
                        return false; // not supported
                }

            // Unknown/Unsupported control
            default:
                TU_BREAKPOINT();
                return false;
        }
    }

    return false;
}

static bool audio10_get_req_entity(uint8_t rhport, tusb_control_request_t const *p_request) {
    uint8_t channelNum = TU_U16_LOW(p_request->wValue);
    uint8_t ctrlSel = TU_U16_HIGH(p_request->wValue);
    uint8_t entityID = TU_U16_HIGH(p_request->wIndex);
    uint8_t index = entityID == UAC1_ENTITY_SPK_FEATURE_UNIT ? 0 : 1;

    // If request is for our speaker feature unit
    if (entityID == UAC1_ENTITY_SPK_FEATURE_UNIT || entityID == UAC1_ENTITY_MIC_FEATURE_UNIT) {
        switch (ctrlSel) {
            case AUDIO10_FU_CTRL_MUTE:
                // Audio control mute cur parameter block consists of only one byte - we thus can send it right away
                // There does not exist a range parameter block for mute
                TU_LOG2("    Get Mute of entity: %u\r\n", entityID);
                return tud_audio_buffer_and_schedule_control_xfer(rhport, p_request, &mute[index], 1);

            case AUDIO10_FU_CTRL_VOLUME:
                switch (p_request->bRequest) {
                    case AUDIO10_CS_REQ_GET_CUR:
                        TU_LOG2("    Get Volume of entity: %u\r\n", entityID); {
                            if (entityID == UAC1_ENTITY_SPK_FEATURE_UNIT && !spk_volume_synced) {
                                volume[index] = SPK_ADV_MAX_DB;
                                spk_volume_synced = true;
                            }
                            int16_t vol = volume[index] * 256; // convert to 1/256 dB units
                            return tud_audio_buffer_and_schedule_control_xfer(rhport, p_request, &vol, sizeof(vol));
                        }

                    // Advertised ranges are byte-identical to a real DS4 v2
                    // (captured 2026-07-14): SPK min -73 / max -1 / res 1 dB,
                    // MIC min -23.25 / max +24 / res 0.75 dB. The advertised
                    // range is decoupled from the internal amp mapping -- the
                    // host-set dB is rescaled onto the measured -60..0 dB amp
                    // curve in ds4_push_volume, so the slider still tracks
                    // actual loudness (see SPK_ADV_* below).
                    case AUDIO10_CS_REQ_GET_MIN:
                        TU_LOG2("    Get Volume min of entity: %u\r\n", entityID); {
                            uint8_t min[2];
                            if (entityID == UAC1_ENTITY_SPK_FEATURE_UNIT) {
                                min[0] = 0x00; min[1] = 0xb7; // -73 dB
                            }else {
                                min[0] = 0xc0; min[1] = 0xe8; // -23.25 dB
                            }
                            return tud_audio_buffer_and_schedule_control_xfer(rhport, p_request, &min, sizeof(min));
                        }

                    case AUDIO10_CS_REQ_GET_MAX:
                        TU_LOG2("    Get Volume max of entity: %u\r\n", entityID); {
                            uint8_t max[2];
                            if (entityID == UAC1_ENTITY_SPK_FEATURE_UNIT) {
                                max[0] = 0x00; max[1] = 0xff; // -1 dB
                            }else {
                                max[0] = 0x00; max[1] = 0x18; // +24 dB
                            }
                            return tud_audio_buffer_and_schedule_control_xfer(rhport, p_request, &max, sizeof(max));
                        }

                    case AUDIO10_CS_REQ_GET_RES:
                        TU_LOG2("    Get Volume res of entity: %u\r\n", entityID); {
                            uint8_t res[2];
                            if (entityID == UAC1_ENTITY_SPK_FEATURE_UNIT) {
                                res[0] = 0x00; res[1] = 0x01; // 1 dB
                            }else {
                                res[0] = 0xc0; res[1] = 0x00; // 0.75 dB
                            }
                            return tud_audio_buffer_and_schedule_control_xfer(rhport, p_request, &res, sizeof(res));
                        }
                    // Unknown/Unsupported control
                    default:
                        TU_BREAKPOINT();
                        return false;
                }
                break;

            // Unknown/Unsupported control
            default:
                TU_BREAKPOINT();
                return false;
        }
    }

    return false;
}

// Invoked when audio class specific get request received for an entity
bool get_audio(uint8_t rhport, tusb_control_request_t const *p_request) {
    (void) rhport;

    return audio10_get_req_entity(rhport, p_request);
}

// Invoked when audio class specific set request received for an entity
bool set_audio(uint8_t rhport, tusb_control_request_t const *p_request, uint8_t *buf) {
    (void) rhport;

    return audio10_set_req_entity(p_request, buf);
}

}
