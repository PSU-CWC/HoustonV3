#pragma once

#include <cstdint>
#include <vector>

class DataConsumer {
public:
    // Called on the serial thread with one COBS-decoded, checksum-verified packet
    // (header | key | value | tail).
    virtual void consume(std::vector<uint8_t> data) = 0;

    virtual ~DataConsumer() = default;
};
