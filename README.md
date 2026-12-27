# DualBridge Pico

Use a **DualShock 4 (DS4)**, **DualSense (DS5)** or **DualSense Edge** wirelessly on your PC. A Raspberry Pi Pico 2 W connects to the controller over Bluetooth. Your PC sees a wired USB gamepad with touchpad, gyro and rumble.

DualBridge Pico is my personal take on [snipem/DS4Dongle](https://github.com/snipem/DS4Dongle) and [awalol/DS5Dongle](https://github.com/awalol/DS5Dongle). I combined them so I could switch controllers without reflashing, removed the web interface and kept just one setting, the USB polling rate.

I bring in fixes and improvements from both projects when they apply to the features I kept. All credit for that work goes to the original authors and contributors. If you find DualBridge useful, please support both original projects.

## Setup

1. Hold **BOOTSEL** while connecting the Pico to your PC with a USB data cable.
2. Release **BOOTSEL** when the USB drive appears. Copy the `DualBridgePico-*.uf2` file from the GitHub release to that drive.
3. With the controller off, hold the buttons below until the lightbar flashes rapidly.
4. To pair another controller, tap **BOOTSEL** once and repeat step 3. Scanning starts five seconds after disconnect.

| Controller | Pairing buttons | USB ID |
| --- | --- | --- |
| DualShock 4 (v1 or v2) | **Share + PS** | `054C:09CC` |
| DualSense | **Create + PS** | `054C:0CE6` |
| DualSense Edge | **Create + PS** | `054C:0DF2` |

### Multi-slot pairing

On [DualSense](https://www.playstation.com/en-us/support/hardware/pair-dualsense-controller-bluetooth/) and [DualSense Edge](https://www.playstation.com/en-us/support/hardware/pair-edge-controller/) controllers with multi-slot support, you can choose which slot stores the Pico pairing. Use **△** for slot 1, **○** for slot 2, **×** for slot 3 or **□** for slot 4.

- **Pair to a slot** during step 3 by holding the slot button, then holding **PS** with it for over five seconds until the lights blink.
- **Switch back to the Pico** by holding the same slot button and **PS** for about three seconds. Release both when the lights blink.

## BOOTSEL controls

| Action | Result |
| --- | --- |
| Tap once | Disconnect. Press **PS** on the other paired controller to switch. |
| Double-tap | Switch to the next polling rate. USB reconnects briefly. |
| Hold for 1 second while connected | Show the current rate. |
| Triple-tap | Restart in USB drive mode. |
| Hold for 8 seconds while disconnected | **Forget all pairings.** |

## USB polling rate

All controllers share the rate saved on the Pico. The lightbar shows a steady rate color for six seconds on connection and four seconds when you check or change the rate. It then returns to dim white or the color set by your game.

| 🟢 Green | 🔵 Blue | 🔴 Red |
| --- | --- | --- |
| 250 Hz | **500 Hz (default)** | 1000 Hz |

## Audio and haptics

- **DualSense** supports adaptive triggers, the built-in speaker and microphone. Keep USB audio enabled for HD haptics.
- **DualShock 4** enables USB audio when you plug in a headset. Microphone support is experimental.

[Build from source](BUILD.md) · [MIT license](LICENSE) · [MPL 2.0](https://mozilla.org/MPL/2.0/) for `audio.cpp` and `ds4_audio.cpp`
