#include "polling.h"
/*
 * The MIT License (MIT)
 *
 * Copyright (c) 2023 HiFiPhile
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in
 * all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
 * THE SOFTWARE.
 *
 */

#include "bsp/board_api.h"
#include "tusb.h"
#include "usb.h"
#include "dual.h"
namespace ds4 {
// Match the vanilla DS4 jack policy. Latch only between USB enumerations.
void jack_task() {
    static uint32_t changed;
    if (!tud_mounted() || tud_suspended() || audio_headset_plugged() == audio_exposed) {
        changed = 0;
        return;
    }
    const auto now = to_ms_since_boot(get_absolute_time());
    if (!changed) changed = now;
    if (now - changed < 300) return;
    changed = 0;
    audio_exposed = audio_headset_plugged();
    usb_audio_reset_volume_sync();
    usb_reconnect();
}

enum {
    ITF_NUM_AUDIO_CONTROL = 0,
    ITF_NUM_AUDIO_STREAMING_OUT,
    ITF_NUM_AUDIO_STREAMING_IN,
    ITF_NUM_HID,
    ITF_NUM_TOTAL,

    CONFIG_DESC_LEN_TOTAL = 225,
    CONFIG_DESC_HDR_LEN = 9,
    CONFIG_DESC_LEN_AUDIO = 9 + 71 + 52 + 52,
    CONFIG_DESC_LEN_HID = 32,
    AUDIO_ITF_COUNT = 3
};

uint8_t descriptor_configuration[] = {
    // --- CONFIGURATION DESCRIPTOR ---
    0x09, // bLength
    0x02, // bDescriptorType (CONFIGURATION)
    U16_TO_U8S_LE(CONFIG_DESC_LEN_TOTAL), // wTotalLength
    ITF_NUM_TOTAL, // bNumInterfaces
    0x01, // bConfigurationValue: 1
    0x00, // iConfiguration: 0
    0xC0, // bmAttributes: SELF-POWERED, NO REMOTE-WAKEUP
    0xFA, // bMaxPower: 500mA (250 * 2mA)

    // --- INTERFACE DESCRIPTOR (0.0): Audio Control ---
    0x09, // bLength
    0x04, // bDescriptorType (INTERFACE)
    0x00, // bInterfaceNumber: 0
    0x00, // bAlternateSetting: 0
    0x00, // bNumEndpoints: 0
    0x01, // bInterfaceClass: Audio (0x01)
    0x01, // bInterfaceSubClass: Audio Control (0x01)
    0x00, // bInterfaceProtocol: 0x00
    0x00, // iInterface: 0

    // Class-specific AC Interface Header Descriptor
    0x0A, // bLength: 10
    0x24, // bDescriptorType: CS_INTERFACE (0x24)
    0x01, // bDescriptorSubtype: Header (0x01)
    0x00, 0x01, // bcdADC: 1.00
    0x47, 0x00, // wTotalLength: 71 (0x0047)
    0x02, // bInCollection: 2 streaming interfaces
    0x01, // baInterfaceNr(1): Interface 1
    0x02, // baInterfaceNr(2): Interface 2

    // Input Terminal Descriptor (Terminal ID 1: USB Streaming → Output to Speaker)
    0x0C, // bLength: 12
    0x24, // bDescriptorType: CS_INTERFACE
    0x02, // bDescriptorSubtype: Input Terminal
    0x01, // bTerminalID: 1
    0x01, 0x01, // wTerminalType: USB Streaming (0x0101)
    0x06, // bAssocTerminal: 6 (paired with USB OUT terminal)
    0x02, // bNrChannels: 2
    0x03, 0x00, // wChannelConfig: L/R Front (0x0003)
    0x00, // iChannelNames: 0
    0x00, // iTerminal: 0

    // Feature Unit Descriptor (Unit ID 2 ← from Terminal 1)
    0x0A, // bLength: 10
    0x24, // bDescriptorType: CS_INTERFACE
    0x06, // bDescriptorSubtype: Feature Unit
    0x02, // bUnitID: 2
    0x01, // bSourceID: 1
    0x01, // bControlSize: 1 byte per control
    0x03, // bmaControls[0]: Master – Mute, Volume
    0x00, 0x00, 0x00, // bmaControls[1..2] + iFeature

    // Output Terminal Descriptor (Terminal ID 3: Speaker ← from Unit 2)
    0x09, // bLength: 9
    0x24, // bDescriptorType: CS_INTERFACE
    0x03, // bDescriptorSubtype: Output Terminal
    0x03, // bTerminalID: 3
    0x02, 0x04, // wTerminalType: Headset (0x0402), matches the real DS4 v2
    0x04, // bAssocTerminal: 4 (paired with mic input)
    0x02, // bSourceID: 2 (Feature Unit)
    0x00, // iTerminal: 0

    // Input Terminal Descriptor (Terminal ID 4: Headset Mic)
    0x0C, // bLength: 12
    0x24, // bDescriptorType: CS_INTERFACE
    0x02, // bDescriptorSubtype: Input Terminal
    0x04, // bTerminalID: 4
    0x02, 0x04, // wTerminalType: Headset (0x0402)
    0x03, // bAssocTerminal: 3 (paired with speaker)
    0x01, // bNrChannels: 1 (mono; matches the real DS4 v2 mic)
    0x00, 0x00, // wChannelConfig: none (master channel only)
    0x00, // iChannelNames: 0
    0x00, // iTerminal: 0

    // Feature Unit Descriptor (Unit ID 5 ← from Terminal 4)
    0x09, // bLength: 9
    0x24, // bDescriptorType: CS_INTERFACE
    0x06, // bDescriptorSubtype: Feature Unit
    0x05, // bUnitID: 5
    0x04, // bSourceID: 4
    0x01, // bControlSize: 1
    0x03, // bmaControls[0]: Master – Mute, Volume
    0x00, // bmaControls[1]: Ch1 – no controls
    0x00, // iFeature: 0

    // Output Terminal Descriptor (Terminal ID 6: USB Streaming ← from Unit 5)
    0x09, // bLength: 9
    0x24, // bDescriptorType: CS_INTERFACE
    0x03, // bDescriptorSubtype: Output Terminal
    0x06, // bTerminalID: 6
    0x01, 0x01, // wTerminalType: USB Streaming (0x0101)
    0x01, // bAssocTerminal: 1
    0x05, // bSourceID: 5
    0x00, // iTerminal: 0

    // --- INTERFACE DESCRIPTOR (1.0): Audio Streaming (OUT - Alternate 0) ---
    0x09, // bLength
    0x04, // bDescriptorType (INTERFACE)
    0x01, // bInterfaceNumber: 1
    0x00, // bAlternateSetting: 0
    0x00, // bNumEndpoints: 0
    0x01, // bInterfaceClass: Audio
    0x02, // bInterfaceSubClass: Audio Streaming
    0x00, // bInterfaceProtocol
    0x00, // iInterface

    // --- INTERFACE DESCRIPTOR (1.1): Audio Streaming (OUT - Alternate 1) ---
    0x09, // bLength
    0x04, // bDescriptorType (INTERFACE)
    0x01, // bInterfaceNumber: 1
    0x01, // bAlternateSetting: 1
    0x01, // bNumEndpoints: 1
    0x01, // bInterfaceClass: Audio
    0x02, // bInterfaceSubClass: Audio Streaming
    0x00, // bInterfaceProtocol
    0x00, // iInterface

    // AS General Descriptor (for Interface 1.1)
    0x07, // bLength: 7
    0x24, // bDescriptorType: CS_INTERFACE
    0x01, // bDescriptorSubtype: AS_GENERAL
    0x01, // bTerminalLink: connected to Terminal ID 1
    0x01, // bDelay: 1 frame
    0x01, 0x00, // wFormatTag: PCM (0x0001)

    // Format Type Descriptor (2-channel, 16-bit, 32kHz - the DS4's native rate)
    0x0B, // bLength: 11
    0x24, // bDescriptorType: CS_INTERFACE
    0x02, // bDescriptorSubtype: FORMAT_TYPE
    0x01, // bFormatType: TYPE_I
    0x02, // bNrChannels: 2
    0x02, // bSubframeSize: 2 bytes/sample
    0x10, // bBitResolution: 16 bits
    0x01, // bSamFreqType: 1 discrete frequency
    0x00, 0x7D, 0x00, // tSamFreq: 32000 Hz (0x007D00)

    // Endpoint Descriptor (Audio OUT: EP1)
    0x09, // bLength
    0x05, // bDescriptorType (ENDPOINT)
    0x01, // bEndpointAddress: OUT EP1
    0x09, // bmAttributes: Isochronous, Adaptive
    0x84, 0x00, // wMaxPacketSize: 132 bytes ((32+1) samples * 2 ch * 2 bytes)
    0x01, // bInterval: 1
    0x00, // bRefresh
    0x00, // bSynchAddress

    // Class-specific Audio Streaming Endpoint Descriptor (EP1)
    0x07, // bLength
    0x25, // bDescriptorType: CS_ENDPOINT
    0x01, // bDescriptorSubtype: GENERAL
    0x00, // Attributes: No pitch/sampling freq control
    0x00, // Lock Delay Units: Undefined
    0x00, 0x00, // Lock Delay: 0

    // --- INTERFACE DESCRIPTOR (2.0): Audio Streaming IN (Alternate 0) ---
    0x09, // bLength
    0x04, // bDescriptorType (INTERFACE)
    0x02, // bInterfaceNumber: 2
    0x00, // bAlternateSetting: 0
    0x00, // bNumEndpoints: 0
    0x01, // bInterfaceClass: Audio
    0x02, // bInterfaceSubClass: Audio Streaming
    0x00, // bInterfaceProtocol
    0x00, // iInterface

    // --- INTERFACE DESCRIPTOR (2.1): Audio Streaming IN (Alternate 1) ---
    0x09, // bLength
    0x04, // bDescriptorType (INTERFACE)
    0x02, // bInterfaceNumber: 2
    0x01, // bAlternateSetting: 1
    0x01, // bNumEndpoints: 1
    0x01, // bInterfaceClass: Audio
    0x02, // bInterfaceSubClass: Audio Streaming
    0x00, // bInterfaceProtocol
    0x00, // iInterface

    // AS General Descriptor (for Interface 2.1)
    0x07, // bLength: 7
    0x24, // bDescriptorType: CS_INTERFACE
    0x01, // bDescriptorSubtype: AS_GENERAL
    0x06, // bTerminalLink: connected to Terminal ID 6
    0x01, // bDelay: 1 frame
    0x01, 0x00, // wFormatTag: PCM (0x0001)

    // Format Type Descriptor (1-channel, 16-bit, 16kHz - the real DS4 v2's mic format)
    0x0B, // bLength: 11
    0x24, // bDescriptorType: CS_INTERFACE
    0x02, // bDescriptorSubtype: FORMAT_TYPE
    0x01, // bFormatType: TYPE_I
    0x01, // bNrChannels: 1
    0x02, // bSubframeSize: 2
    0x10, // bBitResolution: 16
    0x01, // bSamFreqType: 1
    0x80, 0x3E, 0x00, // tSamFreq: 16000 Hz

    // Endpoint Descriptor (Audio IN: EP2)
    0x09, // bLength
    0x05, // bDescriptorType (ENDPOINT)
    0x82, // bEndpointAddress: IN EP2
    0x05, // bmAttributes: Isochronous, Asynchronous
    // 1 ms packets are fine here: the EP is reloaded from the class driver's
    // completion ISR (tud_audio_tx_done_isr in audio.cpp), so a frame's data
    // is always staged before the next arm. Feeding from the main loop
    // instead misses alternate frames and halves the delivered rate.
    0x22, 0x00, // wMaxPacketSize: 34 bytes ((16+1) samples * 1 ch * 2 bytes)
    0x01, // bInterval: 1
    0x00, // bRefresh
    0x00, // bSynchAddress

    // Class-specific Audio Streaming Endpoint Descriptor (EP2)
    0x07, // bLength
    0x25, // bDescriptorType: CS_ENDPOINT
    0x01, // bDescriptorSubtype: GENERAL
    0x00, // Attributes: No controls
    0x00, // Lock Delay Units
    0x00, 0x00, // Lock Delay

    // --- INTERFACE DESCRIPTOR (3.0): HID (DS4 Gamepad + Touchpad) ---
    0x09, // bLength
    0x04, // bDescriptorType (INTERFACE)
    0x03, // bInterfaceNumber: 3
    0x00, // bAlternateSetting: 0
    0x02, // bNumEndpoints: 2 (IN + OUT)
    0x03, // bInterfaceClass: HID
    0x00, // bInterfaceSubClass: None
    0x00, // bInterfaceProtocol: None
    0x00, // iInterface

    // HID Descriptor
    0x09, // bLength: 9
    0x21, // bDescriptorType (HID)
    0x11, 0x01, // bcdHID: 1.11
    0x00, // bCountryCode: Not localized
    0x01, // bNumDescriptors: 1 report descriptor
    0x22, // bDescriptorType: Report
    0xFB, 0x01, // wDescriptorLength: 507 (the real DS4 v2's report descriptor)

    // Endpoint Descriptor (HID IN: EP4)
    0x07, // bLength
    0x05, // bDescriptorType (ENDPOINT)
    0x84, // bEndpointAddress: IN EP4
    0x03, // bmAttributes: Interrupt
    0x40, 0x00, // wMaxPacketSize: 64
    0x01, // bInterval: 1 (polling every 4ms -> 1ms)

    // Endpoint Descriptor (HID OUT: EP3)
    0x07, // bLength
    0x05, // bDescriptorType (ENDPOINT)
    0x03, // bEndpointAddress: OUT EP3
    0x03, // bmAttributes: Interrupt
    0x40, 0x00, // wMaxPacketSize: 64
    0x01, // bInterval: 1 (polling every 4ms -> 1ms)

};

TU_VERIFY_STATIC(CONFIG_DESC_LEN_TOTAL == CONFIG_DESC_HDR_LEN + CONFIG_DESC_LEN_AUDIO + CONFIG_DESC_LEN_HID,
                 "audio/HID block lengths do not add up to the base configuration descriptor");

// Scratch for the audio-less variant of the configuration descriptor, built on
// demand from descriptor_configuration above.
static uint8_t descriptor_configuration_no_audio[CONFIG_DESC_LEN_TOTAL - CONFIG_DESC_LEN_AUDIO];

// Invoked when received GET CONFIGURATION DESCRIPTOR
// Application return pointer to descriptor
// Descriptor contents must exist long enough for transfer to complete
uint8_t const *configuration(uint8_t index) {
    (void) index; // for multiple configurations
    const auto bInterval = rate_interval_ms();
    constexpr auto offset = CONFIG_DESC_LEN_TOTAL;
    descriptor_configuration[offset - 1] = bInterval;
    descriptor_configuration[offset - 8] = bInterval;

    constexpr uint16_t total = CONFIG_DESC_LEN_TOTAL;
    if (audio_exposed) return descriptor_configuration;

    // Jack empty: serve the same descriptor
    // with the audio function cut out, so the host enumerates a plain gamepad
    // with no audio device at all.
    // Cheap guard on the hand-maintained byte offsets above: the byte right
    // after the audio block must be the HID interface descriptor. If an edit to
    // descriptor_configuration ever moves that, serve the full descriptor
    // rather than a malformed one.
    if (descriptor_configuration[CONFIG_DESC_HDR_LEN + CONFIG_DESC_LEN_AUDIO + 1] != TUSB_DESC_INTERFACE) {
        printf("[USB] audio block length mismatch -- keeping the audio function\n");
        return descriptor_configuration;
    }

    uint8_t *out = descriptor_configuration_no_audio;
    const uint16_t tail = (uint16_t) (total - CONFIG_DESC_HDR_LEN - CONFIG_DESC_LEN_AUDIO);
    memcpy(out, descriptor_configuration, CONFIG_DESC_HDR_LEN);
    memcpy(out + CONFIG_DESC_HDR_LEN,
           descriptor_configuration + CONFIG_DESC_HDR_LEN + CONFIG_DESC_LEN_AUDIO, tail);
    const uint16_t no_audio_total = (uint16_t) (CONFIG_DESC_HDR_LEN + tail);
    out[2] = (uint8_t) (no_audio_total & 0xFF); // wTotalLength lo
    out[3] = (uint8_t) (no_audio_total >> 8);   // wTotalLength hi
    out[4] -= AUDIO_ITF_COUNT;                  // bNumInterfaces
    // Interface numbers must stay a gapless 0..n-1 run, so pull everything that
    // followed the audio function down by three. Interface and IAD descriptors
    // both carry the number at offset 2 (bInterfaceNumber / bFirstInterface).
    for (uint16_t i = CONFIG_DESC_HDR_LEN; i + 2 < no_audio_total && out[i]; i += out[i]) {
        if (out[i + 1] == TUSB_DESC_INTERFACE || out[i + 1] == TUSB_DESC_INTERFACE_ASSOCIATION) {
            out[i + 2] -= AUDIO_ITF_COUNT;
        }
    }
    return out;
}

//--------------------------------------------------------------------+
// HID Report Descriptor
//--------------------------------------------------------------------+

// DualShock 4 (CUH-ZCT2) USB HID report descriptor, byte-identical to a real
// v2 controller (PID 054C:09CC). Sourced from a USB capture of the hardware;
// several DS4 variants exist with slightly different descriptors, so don't
// swap this for another dump without re-checking against a real v2.
uint8_t const desc_hid_report_ds4[] = {
    0x05, 0x01,             // Usage Page (Generic Desktop)
    0x09, 0x05,             // Usage (Game Pad)
    0xA1, 0x01,             // Collection (Application)
      0x85, 0x01,             // Report ID (1)
      0x09, 0x30,             // Usage (X)
      0x09, 0x31,             // Usage (Y)
      0x09, 0x32,             // Usage (Z)
      0x09, 0x35,             // Usage (Rz)
      0x15, 0x00,             // Logical Minimum (0)
      0x26, 0xFF, 0x00,       // Logical Maximum (255)
      0x75, 0x08,             // Report Size (8)
      0x95, 0x04,             // Report Count (4)
      0x81, 0x02,             // Input (Data,Var)
      0x09, 0x39,             // Usage (Hat switch)
      0x15, 0x00,             // Logical Minimum (0)
      0x25, 0x07,             // Logical Maximum (7)
      0x35, 0x00,             // Physical Minimum (0)
      0x46, 0x3B, 0x01,       // Physical Maximum (315)
      0x65, 0x14,             // Unit (0x14)
      0x75, 0x04,             // Report Size (4)
      0x95, 0x01,             // Report Count (1)
      0x81, 0x42,             // Input (Data,Var,Null)
      0x65, 0x00,             // Unit (0x0)
      0x05, 0x09,             // Usage Page (Button)
      0x19, 0x01,             // Usage Minimum (1)
      0x29, 0x0E,             // Usage Maximum (14)
      0x15, 0x00,             // Logical Minimum (0)
      0x25, 0x01,             // Logical Maximum (1)
      0x75, 0x01,             // Report Size (1)
      0x95, 0x0E,             // Report Count (14)
      0x81, 0x02,             // Input (Data,Var)
      0x06, 0x00, 0xFF,       // Usage Page (0xFF00)
      0x09, 0x20,             // Usage (0x20)
      0x75, 0x06,             // Report Size (6)
      0x95, 0x01,             // Report Count (1)
      0x15, 0x00,             // Logical Minimum (0)
      0x25, 0x7F,             // Logical Maximum (127)
      0x81, 0x02,             // Input (Data,Var)
      0x05, 0x01,             // Usage Page (Generic Desktop)
      0x09, 0x33,             // Usage (Rx)
      0x09, 0x34,             // Usage (Ry)
      0x15, 0x00,             // Logical Minimum (0)
      0x26, 0xFF, 0x00,       // Logical Maximum (255)
      0x75, 0x08,             // Report Size (8)
      0x95, 0x02,             // Report Count (2)
      0x81, 0x02,             // Input (Data,Var)
      0x06, 0x00, 0xFF,       // Usage Page (0xFF00)
      0x09, 0x21,             // Usage (0x21)
      0x95, 0x36,             // Report Count (54)
      0x81, 0x02,             // Input (Data,Var)
      0x85, 0x05,             // Report ID (5)
      0x09, 0x22,             // Usage (0x22)
      0x95, 0x1F,             // Report Count (31)
      0x91, 0x02,             // Output (Data,Var)
      0x85, 0x04,             // Report ID (4)
      0x09, 0x23,             // Usage (0x23)
      0x95, 0x24,             // Report Count (36)
      0xB1, 0x02,             // Feature (Data,Var)
      0x85, 0x02,             // Report ID (2)
      0x09, 0x24,             // Usage (0x24)
      0x95, 0x24,             // Report Count (36)
      0xB1, 0x02,             // Feature (Data,Var)
      0x85, 0x08,             // Report ID (8)
      0x09, 0x25,             // Usage (0x25)
      0x95, 0x03,             // Report Count (3)
      0xB1, 0x02,             // Feature (Data,Var)
      0x85, 0x10,             // Report ID (16)
      0x09, 0x26,             // Usage (0x26)
      0x95, 0x04,             // Report Count (4)
      0xB1, 0x02,             // Feature (Data,Var)
      0x85, 0x11,             // Report ID (17)
      0x09, 0x27,             // Usage (0x27)
      0x95, 0x02,             // Report Count (2)
      0xB1, 0x02,             // Feature (Data,Var)
      0x85, 0x12,             // Report ID (18)
      0x06, 0x02, 0xFF,       // Usage Page (0xFF02)
      0x09, 0x21,             // Usage (0x21)
      0x95, 0x0F,             // Report Count (15)
      0xB1, 0x02,             // Feature (Data,Var)
      0x85, 0x13,             // Report ID (19)
      0x09, 0x22,             // Usage (0x22)
      0x95, 0x16,             // Report Count (22)
      0xB1, 0x02,             // Feature (Data,Var)
      0x85, 0x14,             // Report ID (20)
      0x06, 0x05, 0xFF,       // Usage Page (0xFF05)
      0x09, 0x20,             // Usage (0x20)
      0x95, 0x10,             // Report Count (16)
      0xB1, 0x02,             // Feature (Data,Var)
      0x85, 0x15,             // Report ID (21)
      0x09, 0x21,             // Usage (0x21)
      0x95, 0x2C,             // Report Count (44)
      0xB1, 0x02,             // Feature (Data,Var)
      0x06, 0x80, 0xFF,       // Usage Page (0xFF80)
      0x85, 0x80,             // Report ID (128)
      0x09, 0x20,             // Usage (0x20)
      0x95, 0x06,             // Report Count (6)
      0xB1, 0x02,             // Feature (Data,Var)
      0x85, 0x81,             // Report ID (129)
      0x09, 0x21,             // Usage (0x21)
      0x95, 0x06,             // Report Count (6)
      0xB1, 0x02,             // Feature (Data,Var)
      0x85, 0x82,             // Report ID (130)
      0x09, 0x22,             // Usage (0x22)
      0x95, 0x05,             // Report Count (5)
      0xB1, 0x02,             // Feature (Data,Var)
      0x85, 0x83,             // Report ID (131)
      0x09, 0x23,             // Usage (0x23)
      0x95, 0x01,             // Report Count (1)
      0xB1, 0x02,             // Feature (Data,Var)
      0x85, 0x84,             // Report ID (132)
      0x09, 0x24,             // Usage (0x24)
      0x95, 0x04,             // Report Count (4)
      0xB1, 0x02,             // Feature (Data,Var)
      0x85, 0x85,             // Report ID (133)
      0x09, 0x25,             // Usage (0x25)
      0x95, 0x06,             // Report Count (6)
      0xB1, 0x02,             // Feature (Data,Var)
      0x85, 0x86,             // Report ID (134)
      0x09, 0x26,             // Usage (0x26)
      0x95, 0x06,             // Report Count (6)
      0xB1, 0x02,             // Feature (Data,Var)
      0x85, 0x87,             // Report ID (135)
      0x09, 0x27,             // Usage (0x27)
      0x95, 0x23,             // Report Count (35)
      0xB1, 0x02,             // Feature (Data,Var)
      0x85, 0x88,             // Report ID (136)
      0x09, 0x28,             // Usage (0x28)
      0x95, 0x22,             // Report Count (34)
      0xB1, 0x02,             // Feature (Data,Var)
      0x85, 0x89,             // Report ID (137)
      0x09, 0x29,             // Usage (0x29)
      0x95, 0x02,             // Report Count (2)
      0xB1, 0x02,             // Feature (Data,Var)
      0x85, 0x90,             // Report ID (144)
      0x09, 0x30,             // Usage (0x30)
      0x95, 0x05,             // Report Count (5)
      0xB1, 0x02,             // Feature (Data,Var)
      0x85, 0x91,             // Report ID (145)
      0x09, 0x31,             // Usage (0x31)
      0x95, 0x03,             // Report Count (3)
      0xB1, 0x02,             // Feature (Data,Var)
      0x85, 0x92,             // Report ID (146)
      0x09, 0x32,             // Usage (0x32)
      0x95, 0x03,             // Report Count (3)
      0xB1, 0x02,             // Feature (Data,Var)
      0x85, 0x93,             // Report ID (147)
      0x09, 0x33,             // Usage (0x33)
      0x95, 0x0C,             // Report Count (12)
      0xB1, 0x02,             // Feature (Data,Var)
      0x85, 0xA0,             // Report ID (160)
      0x09, 0x40,             // Usage (0x40)
      0x95, 0x06,             // Report Count (6)
      0xB1, 0x02,             // Feature (Data,Var)
      0x85, 0xA1,             // Report ID (161)
      0x09, 0x41,             // Usage (0x41)
      0x95, 0x01,             // Report Count (1)
      0xB1, 0x02,             // Feature (Data,Var)
      0x85, 0xA2,             // Report ID (162)
      0x09, 0x42,             // Usage (0x42)
      0x95, 0x01,             // Report Count (1)
      0xB1, 0x02,             // Feature (Data,Var)
      0x85, 0xA3,             // Report ID (163)
      0x09, 0x43,             // Usage (0x43)
      0x95, 0x30,             // Report Count (48)
      0xB1, 0x02,             // Feature (Data,Var)
      0x85, 0xA4,             // Report ID (164)
      0x09, 0x44,             // Usage (0x44)
      0x95, 0x0D,             // Report Count (13)
      0xB1, 0x02,             // Feature (Data,Var)
      0x85, 0xA5,             // Report ID (165)
      0x09, 0x45,             // Usage (0x45)
      0x95, 0x15,             // Report Count (21)
      0xB1, 0x02,             // Feature (Data,Var)
      0x85, 0xA6,             // Report ID (166)
      0x09, 0x46,             // Usage (0x46)
      0x95, 0x15,             // Report Count (21)
      0xB1, 0x02,             // Feature (Data,Var)
      0x85, 0xF0,             // Report ID (240)
      0x09, 0x47,             // Usage (0x47)
      0x95, 0x3F,             // Report Count (63)
      0xB1, 0x02,             // Feature (Data,Var)
      0x85, 0xF1,             // Report ID (241)
      0x09, 0x48,             // Usage (0x48)
      0x95, 0x3F,             // Report Count (63)
      0xB1, 0x02,             // Feature (Data,Var)
      0x85, 0xF2,             // Report ID (242)
      0x09, 0x49,             // Usage (0x49)
      0x95, 0x0F,             // Report Count (15)
      0xB1, 0x02,             // Feature (Data,Var)
      0x85, 0xA7,             // Report ID (167)
      0x09, 0x4A,             // Usage (0x4A)
      0x95, 0x01,             // Report Count (1)
      0xB1, 0x02,             // Feature (Data,Var)
      0x85, 0xA8,             // Report ID (168)
      0x09, 0x4B,             // Usage (0x4B)
      0x95, 0x01,             // Report Count (1)
      0xB1, 0x02,             // Feature (Data,Var)
      0x85, 0xA9,             // Report ID (169)
      0x09, 0x4C,             // Usage (0x4C)
      0x95, 0x08,             // Report Count (8)
      0xB1, 0x02,             // Feature (Data,Var)
      0x85, 0xAA,             // Report ID (170)
      0x09, 0x4E,             // Usage (0x4E)
      0x95, 0x01,             // Report Count (1)
      0xB1, 0x02,             // Feature (Data,Var)
      0x85, 0xAB,             // Report ID (171)
      0x09, 0x4F,             // Usage (0x4F)
      0x95, 0x39,             // Report Count (57)
      0xB1, 0x02,             // Feature (Data,Var)
      0x85, 0xAC,             // Report ID (172)
      0x09, 0x50,             // Usage (0x50)
      0x95, 0x39,             // Report Count (57)
      0xB1, 0x02,             // Feature (Data,Var)
      0x85, 0xAD,             // Report ID (173)
      0x09, 0x51,             // Usage (0x51)
      0x95, 0x0B,             // Report Count (11)
      0xB1, 0x02,             // Feature (Data,Var)
      0x85, 0xAE,             // Report ID (174)
      0x09, 0x52,             // Usage (0x52)
      0x95, 0x01,             // Report Count (1)
      0xB1, 0x02,             // Feature (Data,Var)
      0x85, 0xAF,             // Report ID (175)
      0x09, 0x53,             // Usage (0x53)
      0x95, 0x02,             // Report Count (2)
      0xB1, 0x02,             // Feature (Data,Var)
      0x85, 0xB0,             // Report ID (176)
      0x09, 0x54,             // Usage (0x54)
      0x95, 0x3F,             // Report Count (63)
      0xB1, 0x02,             // Feature (Data,Var)
      0x85, 0xB1,             // Report ID (177)
      0x09, 0x55,             // Usage (0x55)
      0x95, 0x02,             // Report Count (2)
      0xB1, 0x02,             // Feature (Data,Var)
      0x85, 0xB2,             // Report ID (178)
      0x09, 0x56,             // Usage (0x56)
      0x95, 0x02,             // Report Count (2)
      0xB1, 0x02,             // Feature (Data,Var)
      0x85, 0xE0,             // Report ID (224)
      0x09, 0x57,             // Usage (0x57)
      0x95, 0x02,             // Report Count (2)
      0xB1, 0x02,             // Feature (Data,Var)
      0x85, 0xB3,             // Report ID (179)
      0x09, 0x55,             // Usage (0x55)
      0x95, 0x3F,             // Report Count (63)
      0xB1, 0x02,             // Feature (Data,Var)
      0x85, 0xB4,             // Report ID (180)
      0x09, 0x55,             // Usage (0x55)
      0x95, 0x3F,             // Report Count (63)
      0xB1, 0x02,             // Feature (Data,Var)
    0xC0,                   // End Collection
};
static_assert(sizeof(desc_hid_report_ds4) == 507);

// Invoked when received GET HID REPORT DESCRIPTOR
// Application return pointer to descriptor
// Descriptor contents must exist long enough for transfer to complete
uint8_t const *hid(uint8_t itf) {
    return itf == 0 ? desc_hid_report_ds4 : nullptr;
}

} // namespace ds4
