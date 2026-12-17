# Build DualBridge Pico

## Windows x64 quick start

1. [Download and extract the source ZIP](https://github.com/MrDKGE/DualBridge-Pico/archive/refs/heads/main.zip) or use your existing clone.
2. Double-click **`build.cmd`** or run `.\build.cmd` from PowerShell in the project folder.
3. After the emulator tests pass, [flash](README.md#setup) `build/DualBridgePico.uf2`.

The first build needs internet access to download tools and dependencies into the project folder. Rebuilds reuse them. The script requires no installation or permanent PATH changes.

To move a prepared ZIP build, copy the project folder including hidden files. You can omit `build/`.

Opus may print `fatal: No names found, cannot describe anything` when looking for a version tag. A successful build ends with `Ready`.

## Manual build

For an existing toolchain, use PowerShell from the repository root with Git, Python 3, Arm GNU Toolchain 14.2.Rel1 (`arm-none-eabi`), CMake 3.31.3 and Ninja 1.12.1 on your PATH. Make [pioasm and picotool 2.3.1](https://github.com/raspberrypi/pico-sdk-tools/releases) available to CMake.

### First build

Use a local Pico SDK checkout with the TinyUSB revision required for audio.

```powershell
git submodule update --init --depth 1

git clone --branch 2.3.1 --depth 1 https://github.com/raspberrypi/pico-sdk.git pico-sdk
git -C pico-sdk submodule update --init --depth 1 lib/tinyusb lib/btstack lib/cyw43-driver lib/lwip
git -C pico-sdk/lib/tinyusb fetch --depth 1 origin 98741b55959564746998d0453c32d87064629d7c
git -C pico-sdk/lib/tinyusb checkout --detach FETCH_HEAD

$env:PICO_SDK_PATH = "$PWD/pico-sdk"
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
```

Use `build/DualBridgePico.uf2` in [setup](README.md#setup). To rebuild, run `cmake --build build`.

### Optional emulator checks

```powershell
python -m venv .venv
.\.venv\Scripts\python.exe -m pip install -r tests/requirements.txt
.\.venv\Scripts\python.exe tests/smoke.py
```

## Manual release

In GitHub, open **Actions → Release firmware → Run workflow**. Select the branch and enter a new version such as `1.0.0`. After the checks pass, the workflow tags the selected commit as `v1.0.0` and publishes `DualBridgePico-v1.0.0.uf2`. Pushes and tags never trigger a build.

## Source revisions

- [DS4Dongle · 9dea312](https://github.com/snipem/DS4Dongle/tree/9dea312f76f097385d2deade97437249b178a1f4)
- [DS5Dongle · f5f454f](https://github.com/awalol/DS5Dongle/tree/f5f454fd3fb4c84734ac4346557f245c0a78658b)
- [WDL · afc0f78](https://github.com/justinfrankel/WDL/tree/afc0f78dca4a1743a948839ac75f4d7059d739c3)
- [Opus · 2d862ea](https://github.com/xiph/opus/tree/2d862ea14b233e5a3f3afaf74d96050691af3cd5)
