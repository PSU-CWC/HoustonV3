#pragma once

#include <cstring>
#include "TypedConsumer.h"
#include "../../esp32/Dashboard.h"

class LiveDataConsumer : public TypedConsumer<std::vector<LiveDataPacket_t>> {
public:
    LiveDataConsumer() : TypedConsumer(64) {}

protected:
    std::vector<LiveDataPacket_t> decode(std::vector<uint8_t> &data) override {
        std::vector<LiveDataPacket_t> packets;
        if (data.size() < sizeof(DashboardPacketHeader_t) + sizeof(DashboardPacketTail_t)) {
            return packets;
        }
        DashboardPacketHeader_t header;
        std::memcpy(&header, data.data(), sizeof(DashboardPacketHeader_t));
        if (header.packetType != ID_Response_LiveData) {
            return packets;
        }

        size_t payloadStart = sizeof(DashboardPacketHeader_t) + header.payloadKeySize;
        size_t packetCount = header.payloadValueSize / sizeof(LiveDataPacket_t);
        size_t payloadEnd = data.size() - sizeof(DashboardPacketTail_t);
        for (size_t i = 0; i < packetCount; i++) {
            size_t offset = payloadStart + i * sizeof(LiveDataPacket_t);
            if (offset + sizeof(LiveDataPacket_t) > payloadEnd) break;
            LiveDataPacket_t packet;
            std::memcpy(&packet, data.data() + offset, sizeof(LiveDataPacket_t));
            packet.label[sizeof(packet.label) - 1] = '\0';
            packets.push_back(packet);
        }
        return packets;
    }
};
