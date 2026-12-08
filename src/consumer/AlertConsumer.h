#pragma once

#include <cstring>
#include <string>
#include "TypedConsumer.h"
#include "../../esp32/Dashboard.h"

class AlertConsumer : public TypedConsumer<std::string> {
protected:
    std::string decode(std::vector<uint8_t> &data) override {
        if (data.size() < sizeof(DashboardPacketHeader_t)) {
            return "ERROR: Incomplete Alert";
        }
        DashboardPacketHeader_t header;
        std::memcpy(&header, data.data(), sizeof(DashboardPacketHeader_t));

        size_t start = sizeof(DashboardPacketHeader_t) + header.payloadKeySize;
        size_t end = start + header.payloadValueSize;
        if (data.size() < end) {
            return "ERROR: Incomplete Alert";
        }
        return {data.begin() + start, data.begin() + end};
    }
};
