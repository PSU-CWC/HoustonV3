#pragma once

#include <cstring>
#include <string>
#include "DataConsumer.h"
#include "../telemetry/TelemetryStore.h"
#include "../../esp32/Dashboard.h"

// Handles both ID_Telemetry (v2, one value per packet) and ID_Telemetry_Batch (v3).
// Values go straight into the TelemetryStore, which also writes the CSV.
class TelemetryConsumer : public DataConsumer {
public:
    explicit TelemetryConsumer(TelemetryStore *store) : store(store) {}

    void consume(std::vector<uint8_t> data) override {
        if (data.size() < sizeof(DashboardPacketHeader_t) + sizeof(DashboardPacketTail_t)) {
            return;
        }
        DashboardPacketHeader_t header;
        std::memcpy(&header, data.data(), sizeof(DashboardPacketHeader_t));
        const uint8_t *payload = data.data() + sizeof(DashboardPacketHeader_t);
        size_t payloadSize = (size_t) header.payloadKeySize + header.payloadValueSize;
        if (sizeof(DashboardPacketHeader_t) + payloadSize + sizeof(DashboardPacketTail_t) > data.size()) {
            return;
        }

        if (header.packetType == ID_Telemetry) {
            TelemetrySample s;
            s.key.assign((const char *) payload, header.payloadKeySize);
            if (!decodeValue(header.packetContentType, payload + header.payloadKeySize,
                             header.payloadValueSize, s)) {
                return;
            }
            store->ingest({s}, header.timestamp, false);
        } else if (header.packetType == ID_Telemetry_Batch) {
            std::vector<TelemetrySample> samples;
            size_t i = header.payloadKeySize;
            while (i + 2 <= payloadSize) {
                uint8_t type = payload[i];
                uint8_t keyLen = payload[i + 1];
                i += 2;
                if (i + keyLen > payloadSize) break;
                TelemetrySample s;
                s.key.assign((const char *) payload + i, keyLen);
                i += keyLen;
                size_t valueLen;
                if (type == TYPE_STRING) {
                    if (i + 1 > payloadSize) break;
                    valueLen = payload[i];
                    i += 1;
                } else {
                    valueLen = 4;
                }
                if (i + valueLen > payloadSize) break;
                if (decodeValue(type, payload + i, valueLen, s)) {
                    samples.push_back(std::move(s));
                }
                i += valueLen;
            }
            if (!samples.empty()) {
                store->ingest(samples, header.timestamp, true);
            }
        }
    }

private:
    TelemetryStore *store;

    static bool decodeValue(uint8_t type, const uint8_t *p, size_t len, TelemetrySample &s) {
        s.type = type;
        switch (type) {
            case TYPE_UINT32: {
                if (len != 4) return false;
                uint32_t v;
                std::memcpy(&v, p, 4);
                s.value = v;
                return true;
            }
            case TYPE_INT32: {
                if (len != 4) return false;
                int32_t v;
                std::memcpy(&v, p, 4);
                s.value = v;
                return true;
            }
            case TYPE_FLOAT: {
                if (len != 4) return false;
                float v;
                std::memcpy(&v, p, 4);
                s.value = v;
                return true;
            }
            case TYPE_BOOL: {
                if (len == 0 || len > 4) return false;
                uint32_t v = 0;
                std::memcpy(&v, p, len);
                s.value = v ? 1.0 : 0.0;
                return true;
            }
            default:
                s.type = TYPE_STRING;
                s.text.assign((const char *) p, len);
                return true;
        }
    }
};
