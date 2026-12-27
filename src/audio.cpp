#include "dual.h"
//
// Created by awalol on 2026/3/5.
//

/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 */

#include "audio.h"
#include "bt.h"
#include "resample.h"
#include "tusb.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include "opus.h"
#include "utils.h"
#include "pico/multicore.h"
#include "pico/flash.h"
#include "pico/sem.h"
#include "pico/util/queue.h"
#include "elastic.h"
#include "pico/time.h"

#define INPUT_CHANNELS    4
#define OUTPUT_CHANNELS   2
#define SAMPLE_SIZE       64
#define SPEAKER_OPUS_SIZE 200
#define REPORT_ID_DOUBLE  0x39
#define REPORT_SIZE_DOUBLE 547
#define REPORT_ID_HAPTICS_ONLY 0x32
#define REPORT_SIZE_HAPTICS_ONLY 142
constexpr uint8_t buffer_length = 48;
#define MIC_CHANNELS      1
#define MIC_FRAMES        480
#define MIC_OPUS_SIZE     71   // bytes per opus-encoded mic frame from the DualSense

using std::clamp;
using std::max;

static WDL_Resampler resampler;
extern uint8_t reportSeqCounter;
static uint8_t packetCounter;
static bool plug_headset = false;
static bool mic_active = false; // host has opened the mic IN interface (alt != 0)
alignas(8) static uint32_t audio_core1_stack[7000];
static semaphore_t codec_work;
static std::atomic<bool> reset_pending{false};

bool __not_in_flash_func(audio_reset_pending)() {
    return reset_pending.load();
}

// Only core 0 -> core 1 queues need a wakeup. Publish the frame first so
// a wake arriving between the last empty check and the wait is retained.
bool __not_in_flash_func(codec_enqueue)(queue_t *queue, const void *frame) {
    if (reset_pending) return false;
    if (queue_is_full(queue)) queue_try_remove(queue, nullptr);
    if (!queue_try_add(queue, frame)) return false;
    sem_release(&codec_work);
    return true;
}

queue_t audio_fifo; // raw pcm data
queue_t mic_fifo;
queue_t mic_decode_fifo;
queue_t audio_spk_fifo; // opus data
queue_t haptics_fifo;

struct audio_raw_element {
    float data[512 * 2];
};

struct mic_element {
    uint8_t data[MIC_OPUS_SIZE];
};

struct mic_decode_element {
    int16_t data[MIC_FRAMES * MIC_CHANNELS];
    uint16_t len;
};

struct audio_spk_element {
    uint8_t data[SPEAKER_OPUS_SIZE];
};

struct haptics_element {
    uint8_t data[64];
};

void set_headset(bool state) {
    plug_headset = state;
}

// Called from tud_audio_set_itf_cb when the host opens/closes the mic IN
// interface. Gates controller-mic streaming so it only runs while recording.
void set_mic_active(bool active) {
    mic_active = active;
    update_mic_status();
}

void update_mic_status() {
    uint8_t pkt[142]{};
    pkt[0] = 0x32;
    pkt[1] = reportSeqCounter << 4;
    reportSeqCounter = (reportSeqCounter + 1) & 0x0F;
    pkt[2] = 0x91;
    pkt[3] = 1;
    pkt[4] = (mic_active) ? 0b00000011 : 0b00000010;
    bt_write(pkt, sizeof(pkt));
}

// Double-packet audio report: two haptics frames and two Opus speaker frames in
// one 0x39 report. `haptics` holds 2 * SAMPLE_SIZE bytes, `speaker`
// 2 * SPEAKER_OPUS_SIZE bytes (the two frames are contiguous).
static void __not_in_flash_func(audio_send_double)(const uint8_t *haptics, const uint8_t *speaker) {
    const bool mic_enabled = mic_active;

    uint8_t pkt[REPORT_SIZE_DOUBLE]{};
    pkt[0] = REPORT_ID_DOUBLE;
    pkt[1] = reportSeqCounter << 4;
    reportSeqCounter = (reportSeqCounter + 1) & 0x0F;
    pkt[2] = 0x91;
    // Two frames per packet, four buffer-length fields.
    pkt[3] = 6;
    pkt[4] = mic_enabled ? 0b01111111 : 0b01111110; // bit0: 手柄麦克风
    pkt[5] = buffer_length;
    pkt[6] = buffer_length;
    pkt[7] = buffer_length;
    pkt[8] = buffer_length; // AudioBufferLength
    pkt[9] = packetCounter += 2;

    // Haptics Audio Data（双帧）：块头 bit6 置 1 表示这一块带两帧数据，
    // 长度字节仍然是一帧的大小。
    pkt[10] = 0xD2;
    pkt[11] = SAMPLE_SIZE;
    memcpy(pkt + 12, haptics, 2 * SAMPLE_SIZE);

    pkt[140] = (plug_headset ? 0x16 : 0x13) | 0xC0;
    pkt[141] = SPEAKER_OPUS_SIZE;
    memcpy(pkt + 142, speaker, 2 * SPEAKER_OPUS_SIZE);
    bt_write(pkt, sizeof(pkt));
}

static void __not_in_flash_func(audio_send_haptics_only)(const uint8_t *haptics) {
    const bool mic_enabled = mic_active;

    uint8_t pkt[REPORT_SIZE_HAPTICS_ONLY]{};
    pkt[0] = REPORT_ID_HAPTICS_ONLY;
    pkt[1] = reportSeqCounter << 4;
    reportSeqCounter = (reportSeqCounter + 1) & 0x0F;
    pkt[2] = 0x91;
    pkt[3] = 4;
    // bit 5 - buf_len adjust
    // guess: bit 3 - mic vol?
    pkt[4] = mic_enabled ? 0b01100111 : 0b01100110; // bit0: 手柄麦克风
    pkt[5] = buffer_length; // AudioBufferLength
    pkt[6] = buffer_length; // AudioBufferLength
    pkt[7] = packetCounter;
    packetCounter += 2;
    pkt[8] = 0xD2;
    pkt[9] = SAMPLE_SIZE;
    memcpy(pkt + 10, haptics, 2 * SAMPLE_SIZE);
    bt_write(pkt, sizeof(pkt));
}

// Silence gates. A game holds its audio stream open the whole time it runs, and
// while the host plays into it the controller would get an audio report every
// ~21 ms whether or not there is anything in it. Each one takes the radio link
// away from the controller's input reports.
//  - Nothing on any channel for AUDIO_HANGOVER_US: no reports at all.
//  - Nothing on the speaker channels for SPEAKER_HANGOVER_US: the 142-byte
//    haptics-only report instead of the 547-byte one carrying Opus silence.
//    The hangover is longer so pauses in a sound don't switch the report type
//    back and forth.
// Both end with the first sample that isn't silent (audio_loop).
#define AUDIO_HANGOVER_US 300000
#define SPEAKER_HANGOVER_US 2000000
#define SILENCE_LEVEL 2
static uint64_t audio_active_until_us = 0;
static uint64_t speaker_active_until_us = 0;
static bool mic_clock_running = false;
static uint audio_buf_pos = 0;
static int haptic_buf_pos = 0;

void audio_disconnect() {
    // Core 0 owns the partially filled USB blocks. Core 1 clears the queues
    // after publishing any codec result that was in flight at disconnect.
    reset_pending = true;
    mic_clock_running = false;
    audio_buf_pos = haptic_buf_pos = 0;
    audio_active_until_us = speaker_active_until_us = 0;
    resampler.Reset();
    mic_elastic_reset();
    ds4::reset_audio_buffers();
    sem_release(&codec_work);
}

static inline bool speaker_wanted() {
    return time_us_64() <= speaker_active_until_us;
}

void __not_in_flash_func(audio_bt_task)() {
    if (time_us_64() > audio_active_until_us) {
        while (queue_try_remove(&haptics_fifo, NULL)) {
        }
        while (queue_try_remove(&audio_spk_fifo, NULL)) {
        }
        return;
    }
    const bool speaker_enabled = speaker_wanted();
    if (!speaker_enabled) {
        while (queue_try_remove(&audio_spk_fifo, NULL)) {
        }
    }
    constexpr uint8_t frames = 2;
    if (queue_get_level(&haptics_fifo) < frames) {
        return;
    }
    if (speaker_enabled && queue_get_level(&audio_spk_fifo) < frames) {
        return;
    }

    // 一次取出整包的数据，帧之间连续存放，发送函数直接按指针读取
    static uint8_t haptics_pb[2 * SAMPLE_SIZE];
    for (uint8_t i = 0; i < frames; i++) {
        if (!queue_try_remove(&haptics_fifo, haptics_pb + i * SAMPLE_SIZE)) {
            printf("[Audio] Warning: Haptics queue remove failed\n");
            return;
        }
    }
    static uint8_t speaker_pb[2 * SPEAKER_OPUS_SIZE];
    if (speaker_enabled) {
        for (uint8_t i = 0; i < frames; i++) {
            if (!queue_try_remove(&audio_spk_fifo, speaker_pb + i * SPEAKER_OPUS_SIZE)) {
                printf("[Audio] Warning: Speaker queue remove failed\n");
                return;
            }
        }
    }
    if (speaker_enabled) audio_send_double(haptics_pb, speaker_pb);
    else audio_send_haptics_only(haptics_pb);
}

void __not_in_flash_func(audio_loop)() {
    if (reset_pending) return;
    const bool mic_enabled = mic_active;

    // Mic: one 1 ms slice per millisecond of the dongle clock, which the
    // controller's mic follows. Refilling the IN FIFO whenever it has room
    // instead makes TinyUSB's flow control read the full FIFO as a fast device
    // clock and send 49 frames per USB frame, 2% more than the mic delivers,
    // so about 20 ms of silence would go in every second. A slice is still
    // sent while the elastic buffer refills (silence then), which keeps the
    // stream alive for hosts such as macOS CoreAudio.
    static uint64_t mic_t0_us = 0;
    static uint64_t mic_slices = 0;
    if (mic_enabled) {
        static mic_decode_element decoded{};
        while (queue_try_remove(&mic_decode_fifo, &decoded)) {
            mic_elastic_write(decoded.data, decoded.len / sizeof(int16_t));
        }
        tu_fifo_t* tx_fifo = tud_audio_get_ep_in_ff();
        const uint64_t now = time_us_64();
        if (!mic_clock_running && tx_fifo) {
            // Start at TinyUSB's flow-control threshold so it sends nominal packets.
            int16_t silence[96] = {0};
            while (tu_fifo_count(tx_fifo) + 192 <= tud_audio_get_ep_in_fifo_threshold()) {
                tud_audio_write(silence, sizeof(silence));
            }
            mic_clock_running = true;
            mic_t0_us = now;
            mic_slices = 0;
        }
        while (tx_fifo && mic_slices < (now - mic_t0_us) / 1000) {
            if (tu_fifo_remaining(tx_fifo) < 192) {
                // The host stopped reading: start over once it reads again.
                mic_clock_running = false;
                break;
            }
            mic_slices++;
            int16_t mono[48];
            int16_t usb_tx_buf[96]; // 48 stereo frames (192 bytes)
            if (mic_elastic_read(mono, 48)) {
                for (int i = 0; i < 48; i++) {
                    usb_tx_buf[i * 2] = mono[i];     // Duplicate mono to Left
                    usb_tx_buf[i * 2 + 1] = mono[i]; // Duplicate mono to Right
                }
            } else {
                memset(usb_tx_buf, 0, sizeof(usb_tx_buf));
            }
            tud_audio_write(usb_tx_buf, sizeof(usb_tx_buf));
        }
    } else {
        mic_clock_running = false;
    }

    audio_bt_task();

    // 1. 读取 USB 音频数据
    if (!tud_audio_available()) return;

    int16_t raw[192];
    uint32_t bytes_read = tud_audio_read(raw, sizeof(raw)); // 每次读入 384 bytes
    int frames = bytes_read / (INPUT_CHANNELS * sizeof(int16_t));
    if (frames == 0) {
        return;
    }
    for (int i = 0; i < frames; i++) {
        const int16_t *s = raw + i * INPUT_CHANNELS;
        const bool spk = s[0] > SILENCE_LEVEL || s[0] < -SILENCE_LEVEL || s[1] > SILENCE_LEVEL || s[1] < -SILENCE_LEVEL;
        const bool hap = s[2] > SILENCE_LEVEL || s[2] < -SILENCE_LEVEL || s[3] > SILENCE_LEVEL || s[3] < -SILENCE_LEVEL;
        if (spk || hap) {
            const uint64_t now = time_us_64();
            audio_active_until_us = now + AUDIO_HANGOVER_US;
            if (spk) {
                speaker_active_until_us = now + SPEAKER_HANGOVER_US;
                break;
            }
        }
    }
    const bool speaker_enabled = speaker_wanted();

    static audio_raw_element audio_buf{};
    WDL_ResampleSample *in_buf;
    int nframes = resampler.ResamplePrepare(frames, OUTPUT_CHANNELS, &in_buf);

    if (!speaker_enabled) {
        audio_buf_pos = 0;
        while (queue_try_remove(&audio_fifo, NULL)) {
        }
    }
    for (int i = 0; i < nframes; i++) {
        if (speaker_enabled) {
            audio_buf.data[audio_buf_pos++] = raw[i * INPUT_CHANNELS] / 32768.0f;
            audio_buf.data[audio_buf_pos++] = raw[i * INPUT_CHANNELS + 1] / 32768.0f;
            if (audio_buf_pos == 512 * 2) {
                if (!codec_enqueue(&audio_fifo, &audio_buf)) {
                    printf("[Audio] Warning: audio_fifo add failed\n");
                }
                audio_buf_pos = 0;
            }
        }

        in_buf[i * 2] = raw[i * INPUT_CHANNELS + 2]  / 32768.0f;
        in_buf[i * 2 + 1] = raw[i * INPUT_CHANNELS + 3]  / 32768.0f;
    }

    // 3. 48kHz -> 3kHz 重采样
    static WDL_ResampleSample out_buf[SAMPLE_SIZE]; // 64 floats = 32帧 × 2ch
    const int out_frames = resampler.ResampleOut(out_buf, nframes, nframes / 4, OUTPUT_CHANNELS);

    static int8_t haptic_buf[SAMPLE_SIZE];

    // 4. 转换为int8并缓冲，满64字节即组包发送
    for (int i = 0; i < out_frames; i++) {
        // Preserve weak effects on both sides of zero.
        const int val_l = std::lround(out_buf[i * 2] * 127.0f);
        const int val_r = std::lround(out_buf[i * 2 + 1] * 127.0f);
        haptic_buf[haptic_buf_pos++] = static_cast<int8_t>(clamp(val_l, -128, 127));
        haptic_buf[haptic_buf_pos++] = static_cast<int8_t>(clamp(val_r, -128, 127));

        if (haptic_buf_pos != SAMPLE_SIZE) {
            continue;
        }
        static haptics_element element{};
        memcpy(element.data, haptic_buf,SAMPLE_SIZE);
        if (queue_is_full(&haptics_fifo)) {
            queue_try_remove(&haptics_fifo, NULL);
        }
        if (!queue_try_add(&haptics_fifo, &element)) {
            printf("[Audio] Warning: haptics_fifo add failed\n");
        }
        haptic_buf_pos = 0;
    }
}

void audio_init() {
    resampler.SetMode(true, 0, false);
    // 在有线连接的 DS5，其内部的 hd 震动也是工作在 3000Hz 的音频
    // 怎么发现的呢？打开频率发生器，发现在 0-3000 以及 3000-6000
    // 以及往后相同范围的区域，声音都是先升后降
    // 因此推断，DS5内部也是 3000Hz 的工作频率，并且没有低通滤波
    // 但是SetStateData有一个开关？还没进行测试
    // ------
    // resampler.SetMode(true, 2, false);
    // resampler.SetFilterParms(0.85f, 0.707f);
    // ------
    resampler.SetRates(48000, 3000);
    resampler.SetFeedMode(true);
    resampler.Prealloc(2, 48, 4);
    queue_init(&haptics_fifo, sizeof(haptics_element), 2);
    // Eight microphone frames absorb about 80 ms of startup jitter.
    queue_init(&mic_fifo, sizeof(mic_element), 8);
    queue_init(&mic_decode_fifo, sizeof(mic_decode_element), 8);
    queue_init(&audio_fifo, sizeof(audio_raw_element), 2);
    queue_init(&audio_spk_fifo, sizeof(audio_spk_element), 2);
    sem_init(&codec_work, 0, 1);
    multicore_launch_core1_with_stack(core1_entry, audio_core1_stack, sizeof(audio_core1_stack));
}

static OpusEncoder *encoder;
static OpusDecoder *decoder; // mic decoder
static WDL_Resampler resampler_audio;

// Speaker path: USB OUT PCM (core0 audio_fifo) -> resample -> opus encode ->
// opus_buf for the haptics/speaker BT report. Non-blocking so core1 can also
// service the mic path. Kept in RAM to remove XIP miss latency from the loop.
static void __not_in_flash_func(speaker_proc)() {
    static audio_raw_element audio_element{};
    if (!queue_try_remove(&audio_fifo, &audio_element)) {
        return;
    }
    // 将 512 frames 重采样成 480 frames 以解决噪音问题。感谢 @Junhoo
    WDL_ResampleSample *in_buf;
    int nframes = resampler_audio.ResamplePrepare(512, 2, &in_buf);
    for (int i = 0; i < nframes * 2; i++) {
        in_buf[i] = audio_element.data[i];
    }
    static WDL_ResampleSample out_buf[480 * 2];
    resampler_audio.ResampleOut(out_buf, nframes, 480, 2);

    static uint8_t out[SPEAKER_OPUS_SIZE];
    const int encoded_len = opus_encode_float(encoder, out_buf, 480, out, sizeof(out));
    if (encoded_len <= 0) {
#if ENABLE_VERBOSE
        printf("[Audio] OpusEncoder encode failed: %d\n", encoded_len);
#endif
        return;
    }

    static audio_spk_element spk_ele{};
    memcpy(spk_ele.data, out, encoded_len);
    if (encoded_len < (int) sizeof(spk_ele.data)) {
        memset(spk_ele.data + encoded_len, 0, sizeof(spk_ele.data) - encoded_len);
    }
    if (queue_is_full(&audio_spk_fifo)) {
        queue_try_remove(&audio_spk_fifo, NULL);
    }
    if (!queue_try_add(&audio_spk_fifo, &spk_ele)) {
        printf("[Audio] Warning: audio_spk_fifo add failed\n");
    }
}

// Mic path: opus packets from the controller (core0 mic_fifo) -> opus decode ->
// PCM into mic_decode_fifo for audio_loop to push to the USB IN endpoint.
static void __not_in_flash_func(mic_proc)() {
    static mic_element mic_packet{};
    if (!queue_try_remove(&mic_fifo, &mic_packet)) {
        return;
    }
    if (!mic_active) {
        return;
    }
    static mic_decode_element decode_element{};
    auto decoded_samples = opus_decode(decoder, mic_packet.data, MIC_OPUS_SIZE, decode_element.data, MIC_FRAMES, false);
    if (decoded_samples <= 0) {
        // Gated behind ENABLE_VERBOSE: printf pulls the newlib formatting chain
        // (flash) onto core1's path. Release builds compile it out so core1's
        // audio loop stays fully RAM-resident (no XIP fetches on this core).
#if ENABLE_VERBOSE
        printf("[Audio] OpusDecoder decode failed: %d\n", decoded_samples);
#endif
        return;
    }
    decode_element.len = decoded_samples * MIC_CHANNELS * sizeof(int16_t);
    if (queue_is_full(&mic_decode_fifo)) {
        queue_try_remove(&mic_decode_fifo, NULL);
    }
    queue_try_add(&mic_decode_fifo, &decode_element);
}

// A single permit covers a whole burst. Recheck the controller on each
// pass and service both directions before taking another frame of either.
static void __no_inline_not_in_flash_func(drain_codec_queues)() {
    while (true) {
        if (reset_pending) {
            for (auto *queue : {&audio_fifo, &mic_fifo, &audio_spk_fifo, &mic_decode_fifo, &haptics_fifo}) {
                while (queue_try_remove(queue, nullptr)) {}
            }
            ds4::clear_codec_queues();
            resampler_audio.Reset();
            if (encoder) opus_encoder_ctl(encoder, OPUS_RESET_STATE);
            if (decoder) opus_decoder_ctl(decoder, OPUS_RESET_STATE);
            reset_pending = false;
            return;
        }
        const auto active = model.load();
        if (active == Model::ds4) {
            if (!ds4::codec_step()) return;
        } else if (active == Model::ds5) {
            const bool speaker = !queue_is_empty(&audio_fifo);
            const bool mic = !queue_is_empty(&mic_fifo);
            if (!speaker && !mic) return;
            if (speaker) speaker_proc();
            if (mic) mic_proc();
        } else {
            return;
        }
    }
}

void __not_in_flash_func(core1_entry)() {
    // Register core1 as a flash-safe victim so core0's flash_safe_execute() really
    // parks this core while flash is accessed, instead of letting it fault on XIP.
    // Used by save_rate() (flash erase/program) and the BOOTSEL poll (which briefly
    // floats QSPI CSn) - the latter makes polling BOOTSEL safe while audio streams on
    // core1. Requires PICO_FLASH_ASSUME_CORE1_SAFE=0.
    flash_safe_execute_core_init();

    // Allow Core 0 to fully initialize Bluetooth and USB stacks before Core 1 starts processing
    // otherwise the dongle could shut down at initialization
    sleep_ms(300);

    int error = 0;
    encoder = opus_encoder_create(48000, 2,OPUS_APPLICATION_RESTRICTED_CELT, &error);
    if (error != 0) {
        printf("[Audio] OpusEncoder create failed\n");
        return;
    }
    opus_encoder_ctl(encoder,OPUS_SET_EXPERT_FRAME_DURATION(OPUS_FRAMESIZE_10_MS));
    opus_encoder_ctl(encoder,OPUS_SET_BITRATE(200 * 8 * 100));
    opus_encoder_ctl(encoder,OPUS_SET_VBR(false));
    opus_encoder_ctl(encoder,OPUS_SET_COMPLEXITY(0)); // max 4
    resampler_audio.SetMode(false, 0, true, 12, 15);
    resampler_audio.SetRates(51200, 48000);
    resampler_audio.SetFeedMode(true);
    resampler_audio.Prealloc(2, 512, 480);
    decoder = opus_decoder_create(48000, MIC_CHANNELS, &error);
    if (error != 0) {
        printf("[Audio] OpusDecoder create failed\n");
    }

    ds4::codec_init();
    while (true) {
        sem_acquire_blocking(&codec_work);
        drain_codec_queues();
    }
}

// data points at the opus mic payload, len is the bytes available there.
// In RAM (consistent with the BT-receive path) and validates len so a short
// or malformed report can't over-read past the packet buffer.
void __not_in_flash_func(mic_add_queue)(uint8_t *data, uint16_t len) {
    if (!mic_active) return;
    if (len < MIC_OPUS_SIZE) return;
    static mic_element mic_packet{};
    memcpy(mic_packet.data, data, MIC_OPUS_SIZE);
    codec_enqueue(&mic_fifo, &mic_packet);
}
