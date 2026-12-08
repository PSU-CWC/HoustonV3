#pragma once

#include "../pch.h"
#include "Component.h"
#include "../Dispatcher.h"
#include "../producer/DataProducer.h"
#include "../telemetry/TelemetryStore.h"

class ControlPanel : public Component {
private:
    std::vector<Component *> *pVector;
    TelemetryStore *store;
    bool isEnable = false;
    DataProducer *dataProducer = nullptr;
    std::vector<std::string> availablePorts;
    int selectedPortIndex = 0;
    double lastPortScan = -10.0;
    std::string statusMessage;
    bool statusIsError = false;

    // link rate measurement
    double lastStatsTime = 0.0;
    uint64_t lastBytes = 0, lastPackets = 0, lastRows = 0, lastErrors = 0;
    double bytesPerSec = 0.0, packetsPerSec = 0.0, rowsPerSec = 0.0;
    bool errorsRising = false;

    void attach();
    void detach(const std::string &reason, bool isError);
    void renderStats();

public:
    ControlPanel(const char *name, Dispatcher *dispatcher, std::vector<Component *> *pVector, TelemetryStore *store)
            : Component(name, dispatcher), pVector(pVector), store(store) {
    }

    ~ControlPanel() override;

    void start() override;

    // Send queued packets and notice a lost connection. Safe to call outside an ImGui frame.
    void pump();

    void render() override;

    void stop() override;
};
