#pragma once
#include <cstdint>

struct SetStateData;

// Both USB identities use the same full-speed interrupt intervals.
void rate_init();
uint8_t rate_interval_ms();
void rate_cycle();
void rate_reset();
void rate_show();
void rate_tick(); // called every 100 ms
void rate_filter(SetStateData &state);
void rate_filter_ds4(uint8_t *payload);
