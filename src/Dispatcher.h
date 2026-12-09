#pragma once

#include <atomic>
#include <cstring>
#include <mutex>
#include <unordered_map>
#include <vector>

#include "../esp32/Dashboard.h"
#include "../esp32/COBS.h"
#include "consumer/DataConsumer.h"

// Link statistics, written by the serial thread and read by the UI.
struct LinkStats {
    std::atomic<uint64_t> bytesRx{0};
    std::atomic<uint64_t> bytesTx{0};
    std::atomic<uint64_t> packetsOk{0};
    std::atomic<uint64_t> cobsErrors{0};
    std::atomic<uint64_t> headerErrors{0};
    std::atomic<uint64_t> payloadErrors{0};
    std::atomic<uint64_t> unknownPackets{0};
    std::atomic<uint64_t> oversizeFrames{0};

    uint64_t errors() const {
        return cobsErrors + headerErrors + payloadErrors + oversizeFrames;
    }

    void reset() {
        bytesRx = bytesTx = packetsOk = cobsErrors = headerErrors = 0;
        payloadErrors = unknownPackets = oversizeFrames = 0;
    }
};

class Dispatcher {
private:
    std::unordered_map<uint8_t, DataConsumer *> handlerMap;
    std::vector<std::vector<uint8_t>> txData;
    std::mutex txMutex;

public:
    LinkStats stats;

    // Register all handlers before attaching: the map is read from the serial thread.
    void registerHandler(uint8_t id, DataConsumer *handler) {
        handlerMap[id] = handler;
    }

    // Called on the serial thread with one frame, including its trailing 0x00.
    void dispatchData(std::vector<uint8_t> data) {
        uint32_t decodeSize = 0;
        if (data.size() < 2 || cobs_decode(data.data(), (uint32_t) data.size(), &decodeSize) != COBS_DECODING_OK) {
            stats.cobsErrors++;   // usually an ESP_LOG line or boot message mixed into the stream
            return;
        }
        data.resize(decodeSize);
        if (decodeSize < sizeof(DashboardPacketHeader_t) + sizeof(DashboardPacketTail_t)) {
            stats.headerErrors++;
            return;
        }

        DashboardPacketHeader_t header;
        std::memcpy(&header, data.data(), sizeof(DashboardPacketHeader_t));
        if (crc16((const char *) data.data(), sizeof(DashboardPacketHeader_t) - sizeof(header.checksum), 0) !=
            header.checksum) {
            stats.headerErrors++;
            return;
        }
        uint32_t payloadSize = (uint32_t) header.payloadKeySize + header.payloadValueSize;
        if (decodeSize != sizeof(DashboardPacketHeader_t) + payloadSize + sizeof(DashboardPacketTail_t)) {
            stats.headerErrors++;
            return;
        }
        DashboardPacketTail_t tail;
        std::memcpy(&tail, data.data() + sizeof(DashboardPacketHeader_t) + payloadSize, sizeof(DashboardPacketTail_t));
        if (crc32((const char *) data.data() + sizeof(DashboardPacketHeader_t), payloadSize, 0) !=
            tail.payloadChecksum) {
            stats.payloadErrors++;
            return;
        }

        DataConsumer *handler = getHandler(header.packetType);
        if (handler == nullptr) {
            stats.unknownPackets++;
            return;
        }
        stats.packetsOk++;
        handler->consume(std::move(data));
    }

    // Queue a raw packet (header | key | value | tail) for the device.
    // Host -> device packets are not COBS encoded: that is what v2 and v3 firmware expect.
    void sendData(std::vector<uint8_t> data) {
        std::lock_guard<std::mutex> lock(txMutex);
        txData.push_back(std::move(data));
    }

    std::vector<std::vector<uint8_t>> takeTxData() {
        std::lock_guard<std::mutex> lock(txMutex);
        std::vector<std::vector<uint8_t>> out;
        out.swap(txData);
        return out;
    }

    void clearTxData() {
        std::lock_guard<std::mutex> lock(txMutex);
        txData.clear();
    }

    DataConsumer *getHandler(uint8_t key) {
        auto it = handlerMap.find(key);
        if (it != handlerMap.end()) {
            return it->second;
        }
        return nullptr;
    }
};
