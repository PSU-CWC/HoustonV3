#pragma once

#include "../pch.h"
#include "Component.h"

class LiveDataPanel : public Component {
public:
    struct LiveVar {
        LiveDataPacket_t meta{};
        // value being edited in the UI
        float f = 0.0f;
        int32_t i = 0;
        bool b = false;
        // last value reported by the device
        float deviceF = 0.0f;
        int32_t deviceI = 0;
        bool deviceB = false;

        bool useSlider = false;
        float minF = 0.0f, maxF = 1.0f;
        int32_t minI = 0, maxI = 100;
        bool dirty = false;       // edited but not sent yet
        bool active = false;      // widget is being dragged/typed in
        double lastSend = 0.0;

        bool isNumeric() const { return meta.valueType != TYPE_BOOL && meta.valueType != TYPE_STRING; }
        double value() const {
            if (meta.valueType == TYPE_FLOAT) return f;
            if (meta.valueType == TYPE_BOOL) return b ? 1.0 : 0.0;
            return i;
        }
    };

    const std::map<uint8_t, LiveVar> &variables() const { return vars; }

    // Find a variable by its label. Returns nullptr when the device has not reported it.
    const LiveVar *find(const std::string &label) const;

    // Set a variable and send it to the device (used by the Sweep panel).
    // Integers are rounded; UINT32 is clamped at 0. Returns false if the label is unknown.
    bool setValue(const std::string &label, double value);

private:

    std::map<uint8_t, LiveVar> vars;
    bool sliderSendWhileDragging = true;

    // The ESP32 usually resets when the port opens, so the first request is often lost.
    bool awaitingList = false;
    int requestAttempts = 0;
    double lastRequest = 0.0;

    void requestList();
    void sendModifyPacket(const LiveVar &v);
    void applyDevicePacket(const LiveDataPacket_t &packet);
    void renderVar(LiveVar &v);

public:
    LiveDataPanel(const char *name, Dispatcher *dispatcher) : Component(name, dispatcher) {};

    ~LiveDataPanel() override;

    void start() override;

    void render() override;

    void stop() override;
};
