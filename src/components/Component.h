#pragma once

#include "../pch.h"
#include "../Dispatcher.h"

class Component {
private:
    const char *name;
public:
    Dispatcher *dispatcher;

    Component(const char *name, Dispatcher *dispatcher) : name(name), dispatcher(dispatcher) {
    }

    virtual ~Component() = default;

    virtual void start() {};

    virtual void render() {};

    // Called every main-loop iteration, also while the window is minimised.
    // Must not call ImGui.
    virtual void tick() {};

    virtual void stop() {};


};