#pragma once

// Called from the main loop. Samples BOOTSEL every 100 ms and services
// pairing, rate display, rate selection and bootloader entry.
void button_check();
