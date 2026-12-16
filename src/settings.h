#pragma once
#include <cstdint>

constexpr uint8_t rate_count = 3;
constexpr uint8_t default_rate = 1; // 500 Hz
uint8_t load_rate();
bool save_rate(uint8_t mode);
