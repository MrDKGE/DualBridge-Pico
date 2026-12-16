# DualBridge Pico

Use a **DualShock 4 (DS4)** or **DualSense (DS5)** wirelessly on your PC. A Raspberry Pi Pico 2 W connects to the controller over Bluetooth. Your PC sees a wired USB gamepad with touchpad, gyro and rumble.

I combined [snipem/DS4Dongle](https://github.com/snipem/DS4Dongle) and [awalol/DS5Dongle](https://github.com/awalol/DS5Dongle) to switch controllers without reflashing. I removed the web interface and kept just one setting, the USB polling rate.

## Setup

1. Hold **BOOTSEL** while connecting the Pico to your PC with a USB data cable.
2. Release **BOOTSEL** when the USB drive appears. Copy the `DualBridgePico-*.uf2` file from the GitHub release to that drive.
3. With the controller off, hold the buttons below until the lightbar flashes rapidly.
4. To pair another controller, tap **BOOTSEL** once and repeat step 3. Scanning starts five seconds after disconnect.

| Controller | Pairing buttons | USB ID |
| --- | --- | --- |
| DualShock 4 (v1 or v2) | **Share + PS** | `054C:09CC` |
| DualSense | **Create + PS** | `054C:0CE6` |

## BOOTSEL controls

| Action | Result |
| --- | --- |
| Tap once | Disconnect. Press **PS** on the other paired controller to switch. |
| Double-tap | Switch to the next polling rate. USB reconnects briefly. |
| Hold for 1 second while connected | Show the current rate. |
| Triple-tap | Restart in USB drive mode. |
| Hold for 8 seconds while disconnected | **Forget all pairings.** |

## USB polling rate

Both controllers share the rate saved on the Pico. The lightbar shows the rate for five seconds on connection and whenever you check or change it.

| 🟢 Green | 🔵 Blue | 🔴 Red |
| --- | --- | --- |
| 250 Hz | **500 Hz (default)** | 1000 Hz |

## Audio and haptics

- **DualSense** supports adaptive triggers, the built-in speaker and microphone. Keep USB audio enabled for HD haptics.
- **DualShock 4** enables USB audio when you plug in a headset. Microphone support is experimental.

[Build from source](BUILD.md) · [MIT license](LICENSE) · [MPL 2.0](https://mozilla.org/MPL/2.0/) for `audio.cpp` and `ds4_audio.cpp`
