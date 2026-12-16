#pragma once
#include <cstdint>

extern bool usb_reconfiguring;
void usb_reconnect();
void usb_suspend_task();
extern uint8_t mute[2];
extern float volume[2];
