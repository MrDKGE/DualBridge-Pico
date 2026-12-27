#pragma once
#include <atomic>
#include <cstdint>
#include "tusb.h"

enum class Model : uint8_t { probing, ds4, ds5 };
// Core 0 selects the USB identity and core 1 reads it to dispatch the codec.
inline std::atomic<Model> model{Model::probing};
inline bool is4() { return model == Model::ds4; }

void probe_task();
void release_inputs();
inline bool is_dse = false;

namespace ds4 {
inline bool audio_exposed = false;
bool audio_headset_plugged();
void jack_task();
void audio_init();
void audio_loop();
void reset_audio_buffers();
void clear_codec_queues();
void codec_init();
bool codec_step();
void set_mic_active(bool);
void set_headset(bool);
void audio_mic_bt_data(const uint8_t*, uint16_t);
void usb_audio_reset_volume_sync();
void begin();
void output(const uint8_t*, uint16_t);
bool ds4_output(const uint8_t*, uint16_t);
void ds4_enable_mic(bool);
uint8_t ds4_get_output_hdr2();
void bt_get_controller_mac(uint8_t*);
void bt_get_local_mac(uint8_t*);
uint16_t feature(uint8_t, uint8_t*, uint16_t);
const uint8_t* configuration(uint8_t);
const uint8_t* hid(uint8_t);
bool get_audio(uint8_t, tusb_control_request_t const*);
bool set_audio(uint8_t, tusb_control_request_t const*, uint8_t*);
}
