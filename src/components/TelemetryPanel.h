#pragma once

#include "../pch.h"
#include "Component.h"
#include "../telemetry/TelemetryStore.h"

class ImuPanel;
class LiveDataPanel;

class TelemetryPanel : public Component {
private:
    TelemetryStore *store;

    // table, refreshed at Setting::displayRateHz
    std::vector<TelemetryView> view;
    std::map<std::string, uint64_t> prevCounts;
    double prevSnapshotTime = 0.0;
    double lastRefresh = -1.0;

    // csv
    char csvFileBuffer[512] = "telemetry_data.csv";
    std::string csvError;

    // plots
    float history = 10.0f;
    bool paused = false;
    bool autoFitY = true;
    double pausedAt = 0.0;
    std::map<std::string, bool> showMap;
    std::map<std::string, HistoryBuffer> imuHistory;  // IMU channels for the plot (the IMU files keep every sample)

    void renderTable();
    void renderRecording();
    void graphData();
    void stopRecording();  // closes the CSV, then the IMU files and the merged CSV

public:
    LiveDataPanel *liveData = nullptr;  // its values go into the CSV as "Live <label>" columns
    ImuPanel *imu = nullptr;  // starts and stops its IMU files with this panel's CSV

    TelemetryPanel(const char *name, Dispatcher *dispatcher, TelemetryStore *store)
            : Component(name, dispatcher), store(store) {
    }

    ~TelemetryPanel() override;
    void start() override;
    void render() override;
    void stop() override;
};
