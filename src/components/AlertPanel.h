#pragma once

#include "../pch.h"
#include "Component.h"

class AlertPanel : public Component {
private:
    struct Alert {
        std::string time;
        std::string text;
    };
    std::vector<Alert> alerts;
    bool autoScroll = true;
    bool backlog = false;

public:
    AlertPanel(const char *name, Dispatcher *dispatcher) : Component(name, dispatcher) {};

    ~AlertPanel() override;

    void start() override;

    void render() override;

    void stop() override;
};
