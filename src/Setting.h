#pragma once

// App-wide settings shared between panels. Only touched from the UI thread.
namespace Setting {
    // How often the Telemetry table and the Mimic readouts refresh, in Hz.
    // Data is still received, plotted and written to the CSV at the full rate.
    inline float displayRateHz = 10.0f;

    // Extra text scale chosen by the user, multiplied with the automatic scale
    // that follows the window size.
    inline float uiScaleUser = 1.0f;

    // Automatic scale computed every frame from the window size (read only for panels).
    inline float uiScaleAuto = 1.0f;

    // Set to true to rebuild the default docking layout on the next frame.
    inline bool resetLayout = false;

    // Serial baud rate used when attaching.
    inline int baudRate = 115200;
}
