# Houston dashboard library for the ESP32 (protocol v3)

`Dashboard.c`, `Dashboard.h`, `COBS.c` and `COBS.h` are a drop-in replacement for the
files of the same name in `WEC-2025-2026/main/`. The Houston desktop app compiles these
same files, so the firmware and the app always agree on the packet format.

## Compatibility

| Firmware library            | HoustonV2 app | HoustonV3 app |
|-----------------------------|---------------|---------------|
| v2 (WEC 2025-2026 as is)    | yes           | yes           |
| v3 (this folder), default   | no*           | yes           |
| v3 + `Dashboard_Set_Legacy_Telemetry(&d, true)` | yes | yes |

\* HoustonV2 crashes on the new batched telemetry packet (it has no handler for 0x35).

## Install

1. Copy the four files over the ones in `WEC-2025-2026/main/`.
2. Nothing else is required: the old API (`Dashboard_Init`, `Dashboard_Telemetry_*`,
   `Dashboard_Register_LiveData`, `Dashboard_Update`, `Dashboard_Alert`) is unchanged.
   Telemetry calls now store the latest value per key and `Dashboard_Update()` sends them
   all in one packet.

## Recommended changes to main.c

These stop serial output from slowing the control loop and give the app accurate
timestamps:

```c
#include "esp_timer.h"

#define UART_PORT  UART_NUM_0
#define BAUD_RATE  921600          // pick the same rate in Houston's Control Panel
#define TX_BUF     4096

uint32_t uart_tx_free(void) {
    size_t free_bytes = 0;
    uart_get_tx_buffer_free_size(UART_PORT, &free_bytes);
    return (uint32_t) free_bytes;
}

uint32_t millis(void) {
    return (uint32_t) (esp_timer_get_time() / 1000);
}

// in app_main():
uart_config_t uart_config = { .baud_rate = BAUD_RATE, /* ...rest unchanged... */ };
ESP_ERROR_CHECK(uart_driver_install(UART_PORT, 1024, TX_BUF, 0, NULL, 0));
ESP_ERROR_CHECK(uart_param_config(UART_PORT, &uart_config));
esp_log_level_set("*", ESP_LOG_NONE);   // log text on UART0 corrupts dashboard frames

Dashboard_Init(&dashboard, send_data, read_uart, get_uart_data_size);
Dashboard_Set_Tx_Free_Callback(&dashboard, uart_tx_free);  // drop a frame instead of blocking
Dashboard_Set_Millis_Callback(&dashboard, millis);         // device timestamps in the CSV
// Dashboard_Set_Telemetry_Rate(&dashboard, 100);          // optional cap, in Hz (0 = every loop)
```

Why these matter:

* **Baud rate.** At 115200 baud the link carries about 11.5 kB/s. The 2025-2026
  firmware sends 14 telemetry values every 5 ms (~95 kB/s with v2 packets), so
  `uart_write_bytes()` blocks and the control loop actually runs at ~25 Hz. With v3
  batching a cycle is ~300 bytes, so 921600 baud fits ~300 cycles/s.
  The CP2102/CH340 USB bridges on ESP32 dev boards handle 921600.
* **TX free callback.** Without it, a full TX buffer blocks the loop; with it the frame is
  dropped (counted in `dashboard.framesDropped`) and the loop keeps its timing.
* **Logs.** `ESP_LOGx` output goes to the same UART. Houston discards the damaged frame,
  but every log line costs one frame.

## What changed from v2

* `ID_Telemetry_Batch` (0x35): all telemetry values in one packet, one CSV row per packet.
* `header.timestamp` holds device milliseconds when a millis callback is set.
* The receive parser slides byte by byte until it finds a valid header. The v2 parser read
  fixed 12-byte chunks, so one lost or extra byte left it misaligned until reboot
  (live variable changes and refreshes silently stopped working).
* Each frame starts with a 0x00 delimiter, so the app resyncs right after noise.
* After a Modify packet the device sends back the live data list, so the app shows the
  value that was actually applied (after any clamping in the firmware).
* New: `Dashboard_Telemetry_Bool`, `Dashboard_Telemetry_Flush`,
  `Dashboard_Set_Telemetry_Rate`, `Dashboard_Set_Legacy_Telemetry`, link counters in
  `Dashboard_t` (`framesSent`, `framesDropped`, `rxPackets`, `rxErrors`).

Host -> device packets are still sent raw (not COBS), exactly as v2 firmware expects.
