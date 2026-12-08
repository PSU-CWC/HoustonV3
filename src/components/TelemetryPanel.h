#pragma once

#include "../pch.h"
#include "Component.h"
#include "../telemetry/TelemetryStore.h"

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

    void renderTable();
    void renderRecording();
    void graphData();

public:
    TelemetryPanel(const char *name, Dispatcher *dispatcher, TelemetryStore *store)
            : Component(name, dispatcher), store(store) {
    }

    ~TelemetryPanel() override;
    void start() override;
    void render() override;
    void stop() override;
};
