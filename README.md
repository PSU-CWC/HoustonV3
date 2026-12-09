# Houston V3 (WIP)
Updated version of Houston that aims to (eventually) add functionality to graph only subsets of live data based on user selection and implement some check to detect when producer-consumer pipeline queue is filling up faster than it is being processed.
![img.png](src/resource/img.png)

## How to Use
### Building the Code
Houston builds on Windows, macOS and Linux with CMake 3.16 or newer. The first configure
downloads its libraries (Dear ImGui, ImPlot, GLFW, asio) at fixed, checksummed versions, so it
needs internet access once.

**Windows**
* Install [Visual Studio 2022](https://visualstudio.microsoft.com/) (Community is fine) with the
  *Desktop development with C++* workload. It includes CMake.
* In the *Developer PowerShell for VS 2022* (or any terminal with CMake on the PATH):
  ```
  cmake -B build
  cmake --build build --config Release
  ```
  The program is `build\Release\HoustonV3.exe`.
* Or open the folder in Visual Studio (*File > Open > Folder*), choose `HoustonV3.exe` as the
  startup item and press F5.
* Or, without Visual Studio, with [WinLibs MinGW-w64](https://winlibs.com/) (UCRT) and CMake on the PATH:
  ```
  cmake -B build-mingw -G Ninja -DCMAKE_BUILD_TYPE=Release
  cmake --build build-mingw
  ```
  The program is `build-mingw\HoustonV3.exe`.
* Either way the runtime is linked statically, so the `.exe` runs by itself on any 64-bit
  Windows 10/11 PC: send just that one file. It needs a graphics driver with OpenGL 3.0+.

**macOS**
* Install the command line tools (`xcode-select --install`) and CMake (`brew install cmake`).
  ```
  cmake -B build -DCMAKE_BUILD_TYPE=Release
  cmake --build build -j 8
  ```
  The program is `build/HoustonV3`.

**Linux**
* `sudo apt-get install build-essential cmake libgl1-mesa-dev libx11-dev libxrandr-dev libxinerama-dev libxcursor-dev libxi-dev`,
  then the same commands as macOS.

### Find the ESP32 Port
Windows
* Connect the ESP32 to your computer via USB.
* Right-click the Start button and select Device Manager.
* Expand the Ports (COM & LPT) section.
* Look for "Silicon Labs CP210x" or "USB-SERIAL CH340".
* Your port will look like: COM3.

macOS
* Open the Terminal.
* Run the command: ls /dev/cu.*
* Look for a device containing usbserial or slab.
* Your port will look like: /dev/cu.usbserial-1410.

Linux
* Open the Terminal.
* Run the command: dmesg | grep tty
* Look for "attached to ttyUSB" at the bottom of the output.
* Your port will look like: /dev/ttyUSB0 or /dev/ttyUSB1.

### Run the code
Run the executable (`build/HoustonV3`, or `build\Release\HoustonV3.exe` on Windows).
In the Control Panel pick the port and the baud rate the firmware uses (115200 for the
WEC 2025-2026 firmware), then click Attach Device.

## Panels
The panels open in a default layout. Drag tabs to rearrange them, and use
**View > Reset Layout** (or the button in the Control Panel) to get the default back.
Text scales with the window size; Ctrl/Cmd + and - (or the Text size slider) adjust it further.

* **Control Panel**: port, baud rate, attach/detach, link statistics (throughput, link load, bad frames).
* **Telemetry**: latest value and update rate of every channel. The *Display rate* slider sets how
  often the table and the Mimic refresh. *Start Saving File* writes a CSV with **every** sample
  (one row per telemetry cycle, written on the serial thread), whatever the display rate.
* **Digital Plots**: tick channels to plot them; pause, auto-fit and history length controls.
* **Live Data**: change firmware variables. Booleans are checkboxes; numbers can be typed
  (Enter or Apply) or switched to a slider with the *Type/Slider* button (*Range* sets the
  slider limits; Ctrl+click a slider to type into it).
* **Sweep** (tab next to Live Data): steps live variables through ranges, e.g. *Current* 0–2 A
  at every *Servo Position* 0–100. Add variables with start / end / step; the first one is the
  outer loop and the arrows reorder them. *Hold time per point* is the time between changes, and
  each variable's *Settle* time is added whenever that variable changes (e.g. to let the servo
  move). Both can be changed while the sweep runs. *Snake order* runs inner variables back and
  forth instead of jumping back to their start; *Restore values after* puts everything back when
  the sweep ends or is stopped; *Record new CSV* writes a file with `sweep_point` and setpoint
  columns (any running recording also gets a `sweep_point` column). Pause, Next point and Stop
  work during the run, and the sweep keeps going while the window is minimised.
* **Turbine Mimic**: the rotor spins with RPM, the battery fills with power (with an energy
  counter) and wind streaks and a gauge follow wind speed. Channels are auto-detected
  (`RPM`, `Load Power`, `Wind Speed`) and can be changed under *Mimic settings*.
* **Alerts**: messages sent with `Dashboard_Alert()`.

## Tests
End-to-end tests (macOS/Linux) run the ESP32 library against Houston's serial stack over a
pseudo-terminal, covering telemetry, CSV logging, live variables and sweeps:
```
cmake -B build -DHOUSTON_TESTS=ON
cmake --build build --target houston_tests
./build/houston_tests
```

## Firmware
Houston works with the existing WEC 2025-2026 firmware unchanged. The `esp32/` folder holds
the v3 version of the firmware's dashboard library (batched telemetry, device timestamps,
receive resync, non-blocking send). See [esp32/README.md](esp32/README.md).

## Protocol
Every packet is `header | key | value | tail` (see `esp32/Dashboard.h`):

* header (12 bytes, packed): packet type, content type, key size, value size, timestamp, CRC-16 of the header
* tail: CRC-32 of key + value
* device -> host frames are COBS encoded and end with 0x00; host -> device packets are raw.

| ID   | Direction      | Meaning |
|------|----------------|---------|
| 0x30 | device -> host | one telemetry key/value (v2) |
| 0x31 | device -> host | alert string |
| 0x32 | host -> device | modify a live variable (LiveDataPacket_t in the key field) |
| 0x33 | host -> device | request the live variable list |
| 0x34 | device -> host | live variable list (array of LiveDataPacket_t) |
| 0x35 | device -> host | telemetry batch (v3): repeated `type, keyLen, key, value` |
