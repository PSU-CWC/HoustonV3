#pragma once

#include <atomic>
#include <string>
#include "../Dispatcher.h"

class DataProducer {

public:
    const char *name;
    std::atomic<bool> status{false};

    explicit DataProducer(const char *str) : name(str) {
    }

    virtual ~DataProducer() = default;

    virtual void init() = 0;

    virtual bool start() = 0;

    // Called every UI frame while attached.
    virtual void produce(Dispatcher *dispatcher) = 0;

    virtual void send_data(Dispatcher *dispatcher) = 0;

    virtual void stop() = 0;

    // Human readable reason for the last failure, empty if none.
    virtual std::string lastError() { return {}; }
};
