#pragma once

#include "../pch.h"
#include "Component.h"
#include "../telemetry/TelemetryStore.h"

// Animated picture of the turbine: the rotor spins with RPM, the battery charges
// with power and the wind streaks move with wind speed.
class MimicPanel : public Component {
private:
    TelemetryStore *store;

    // Channel names. Empty = auto-detect from the telemetry keys.
    std::string rpmKey, powerKey, windKey;
    bool rpmAuto = true, powerAuto = true, windAuto = true;

    // scales
    float maxPower = 50.0f;       // W for a full battery
    float maxWind = 15.0f;        // m/s for a full wind gauge
    float animSpeed = 0.1f;       // fraction of real rotor speed to animate (real speed aliases)

    // values shown (refreshed at Setting::displayRateHz)
    double shownRpm = 0.0, shownPower = 0.0, shownWind = 0.0;
    bool haveRpm = false, havePower = false, haveWind = false;
    double lastRefresh = -1.0;

    // animation state
    double smoothRpm = 0.0, smoothPower = 0.0, smoothWind = 0.0;
    double rotorAngle = 0.0;
    double windPhase = 0.0;
    double flowPhase = 0.0;
    double chargePhase = 0.0;
    double energyWh = 0.0;

    void autoDetect(const std::vector<std::string> &keys);
    void channelCombo(const char *label, std::string &key, bool &isAuto, const std::vector<std::string> &keys);
    void drawScene(ImDrawList *dl, ImVec2 p0, ImVec2 size, float dt);

public:
    MimicPanel(const char *name, Dispatcher *dispatcher, TelemetryStore *store)
            : Component(name, dispatcher), store(store) {}

    void start() override;

    void render() override;

    void stop() override;
};
