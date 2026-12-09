#pragma once

#include "../pch.h"
#include "Component.h"
#include "LiveDataPanel.h"
#include "../telemetry/TelemetryStore.h"

/*
 * Steps live variables through ranges, e.g. Current 0-2 A at every Servo Position 0-100.
 *
 * The first variable in the list is the outer loop, the last one changes fastest.
 * Every point is held for `dwell` seconds. When a variable changes, its own `settle`
 * time is added (the largest one if several change), e.g. to let the servo move
 * before the next current step. Both times can be changed while the sweep runs.
 *
 * Timing runs in tick(), so the sweep keeps going while the window is minimised.
 */
class SweepPanel : public Component {
public:
    struct Axis {
        std::string label;     // live variable name
        float start = 0.0f;
        float end = 1.0f;
        float step = 0.1f;
        float settle = 0.0f;   // extra seconds after this variable changes
    };

    enum class State { Idle, Running, Paused };

    SweepPanel(const char *name, Dispatcher *dispatcher, LiveDataPanel *liveData, TelemetryStore *store)
            : Component(name, dispatcher), live(liveData), store(store) {}

    void start() override;
    void stop() override;
    void tick() override;
    void render() override;

    // ---- Programmatic control (also used by the UI) ----
    void addAxis(const Axis &axis) { axes.push_back(axis); }
    std::vector<Axis> &getAxes() { return axes; }
    void setDwell(float seconds) { dwell = std::max(kMinDwell, seconds); }
    void setSnake(bool on) { snake = on; }
    void setRestoreWhenDone(bool on) { restoreWhenDone = on; }
    // Start a new CSV for each sweep. `name` without a folder goes to the Desktop.
    void setAutoRecord(bool on, const std::string &name = "sweep") {
        autoRecord = on;
        std::snprintf(recordName, sizeof(recordName), "%s", name.c_str());
    }

    // Returns false and sets the message when the sweep cannot start.
    bool startSweep();
    void pauseSweep();
    void resumeSweep();
    void stopSweep(const std::string &reason = "Sweep stopped.");
    void skipPoint();

    State state() const { return runState; }
    size_t currentPoint() const { return current; }
    size_t pointCount() const { return points.size(); }
    const std::string &statusMessage() const { return message; }

    // Values of one axis, start to end, end always included.
    static std::vector<double> axisValues(const Axis &axis, bool integer);

    static constexpr float kMinDwell = 0.05f;
    static constexpr size_t kMaxPoints = 100000;

private:
    LiveDataPanel *live;
    TelemetryStore *store;
    bool connected = false;

    std::vector<Axis> axes;
    float dwell = 2.0f;
    bool snake = true;
    bool restoreWhenDone = true;
    bool autoRecord = false;
    char recordName[256] = "sweep";

    State runState = State::Idle;
    std::vector<std::vector<double>> points;   // [point][axis]
    std::vector<std::string> runLabels;        // axis labels frozen at start
    std::vector<double> originals;
    size_t current = 0;
    double nextChange = 0.0;
    double pausedRemaining = 0.0;
    bool recordingStartedHere = false;
    std::string message;
    bool messageIsError = false;

    // UI caches
    double etaCacheTime = -1.0;
    double etaSeconds = 0.0;
    std::string previewKey;
    double previewTotal = 0.0;

    bool buildPoints(std::string &error);
    void applyPoint(size_t index);
    double waitAfter(size_t index) const;
    double remainingSeconds(double now) const;
    void finish(const std::string &reason, bool isError);
    std::string validate() const;
    void renderAxes(bool running);
    void renderRun();
};
