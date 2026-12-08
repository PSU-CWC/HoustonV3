#include "Dashboard.h"
#include "COBS.h"

/*
 * Not thread safe: call every Dashboard_* function from the same task.
 */

enum {
    kLiveDataBufSize = 100,
    kTxBufSize = 4096,
    // +1 for the leading 0x00 delimiter, +2 for COBS overhead and trailing 0x00
    kTxCOBSize = kTxBufSize + (kTxBufSize / 254) + 3,
    kRxBufSize = 256,
    kRxReadChunk = 64,
    kRxBudgetPerUpdate = 512,
    kRxTimeoutMs = 250,
};

typedef struct {
    char key[DASHBOARD_MAX_KEY_LEN + 1];
    uint8_t keyLen;
    uint8_t type;
    uint8_t strLen;
    union {
        float f;
        int32_t i;
        uint32_t u;
    } v;
    char str[DASHBOARD_MAX_STR_LEN + 1];
} TelemetryEntry_t;

static uint8_t txBuffer[kTxBufSize];
static uint8_t txBufferCOBS[kTxCOBSize];
static uint8_t rxBuffer[kRxBufSize];
static LiveDataPacket_t liveDataBuffer[kLiveDataBufSize];
static void *liveDataPtr[kLiveDataBufSize];
static TelemetryEntry_t telemetryTable[DASHBOARD_MAX_TELEMETRY];

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------

static uint32_t nowMs(const Dashboard_t *dashboard) {
    return dashboard->millis ? dashboard->millis() : 0;
}

static void craftHeader(DashboardPacketHeader_t *h, uint8_t packetType, uint8_t contentType,
                        uint16_t keyLen, uint16_t valueSize, uint32_t timestamp) {
    h->packetType = packetType;
    h->packetContentType = contentType;
    h->payloadKeySize = keyLen;
    h->payloadValueSize = valueSize;
    h->timestamp = timestamp;
    h->checksum = crc16((const char *) h, sizeof(DashboardPacketHeader_t) - sizeof(h->checksum), 0);
}

void craftDashboardHeaderPacket(DashboardPacketHeader_t *packetHeader, uint8_t packetType, uint8_t contentType,
                                uint16_t keyLen, uint16_t valueSize) {
    craftHeader(packetHeader, packetType, contentType, keyLen, valueSize, 0);
}

// COBS encode txBuffer[0..len) and send it as [0x00][COBS bytes][0x00].
// The leading zero lets the host resynchronise right away after noise or a log line.
static Dashboard_Status_t sendFrame(Dashboard_t *dashboard, uint32_t len) {
    uint32_t encodeSize = kTxCOBSize - 1;
    txBufferCOBS[0] = 0x00;
    if (cobs_encode(txBuffer, len, &txBufferCOBS[1], &encodeSize) != COBS_ENCODING_OK) {
        return DASHBOARD_ERR_COBS_FAILED;
    }
    uint32_t total = encodeSize + 1;
    if (dashboard->txFree != NULL && dashboard->txFree() < total) {
        dashboard->framesDropped++;
        return DASHBOARD_ERR_TX_BUSY;
    }
    if (!dashboard->sendData((const char *) txBufferCOBS, total)) {
        dashboard->framesDropped++;
        return DASHBOARD_ERR_SEND_FAIL;
    }
    dashboard->framesSent++;
    return DASHBOARD_OK;
}

// Build header | key | value | tail in txBuffer and send it.
static Dashboard_Status_t sendPacket(Dashboard_t *dashboard, uint8_t packetType, uint8_t contentType,
                                     const void *key, uint16_t keySize, const void *value, uint16_t valueSize) {
    uint32_t total = sizeof(DashboardPacketHeader_t) + keySize + valueSize + sizeof(DashboardPacketTail_t);
    if (total > kTxBufSize) {
        return DASHBOARD_ERR_NO_SPACE;
    }
    DashboardPacketHeader_t header;
    craftHeader(&header, packetType, contentType, keySize, valueSize, nowMs(dashboard));

    uint32_t w = 0;
    memcpy(&txBuffer[w], &header, sizeof(header));
    w += sizeof(header);
    if (keySize) memcpy(&txBuffer[w], key, keySize);
    w += keySize;
    if (valueSize) memcpy(&txBuffer[w], value, valueSize);
    w += valueSize;

    DashboardPacketTail_t tail;
    tail.payloadChecksum = crc32((const char *) &txBuffer[sizeof(header)], keySize + valueSize, 0);
    memcpy(&txBuffer[w], &tail, sizeof(tail));
    w += sizeof(tail);
    return sendFrame(dashboard, w);
}

static Dashboard_Status_t sendLiveData(Dashboard_t *dashboard) {
    for (uint32_t i = 0; i < dashboard->liveDataCount; i++) {
        LiveDataPacket_t *p = &liveDataBuffer[i];
        p->uint32Value = 0;
        switch (p->valueType) {
            case TYPE_FLOAT:
                p->floatValue = *((float *) liveDataPtr[i]);
                break;
            case TYPE_BOOL:
                p->boolValue = *((bool *) liveDataPtr[i]);
                break;
            case TYPE_INT32:
                p->int32Value = *((int32_t *) liveDataPtr[i]);
                break;
            case TYPE_UINT32:
                p->uint32Value = *((uint32_t *) liveDataPtr[i]);
                break;
            default:
                break;
        }
    }
    return sendPacket(dashboard, ID_Response_LiveData, TYPE_UINT32, NULL, 0,
                      liveDataBuffer, (uint16_t) (dashboard->liveDataCount * sizeof(LiveDataPacket_t)));
}

// ---------------------------------------------------------------------------
// Receive
// ---------------------------------------------------------------------------

static Dashboard_Status_t processPacket(Dashboard_t *dashboard) {
    const DashboardPacketHeader_t *header = &dashboard->currentPacketHeader;
    const uint8_t *payload = rxBuffer + sizeof(DashboardPacketHeader_t);
    uint32_t payloadSize = header->payloadKeySize + header->payloadValueSize;

    if (header->packetType == ID_Request_LiveData) {
        return sendLiveData(dashboard);
    }

    if (header->packetType == ID_Modify) {
        if (payloadSize < sizeof(LiveDataPacket_t)) {
            return Dashboard_Alert(dashboard, "Modify packet too small");
        }
        LiveDataPacket_t packet;
        memcpy(&packet, payload, sizeof(packet));

        for (uint32_t i = 0; i < dashboard->liveDataCount; i++) {
            if (liveDataBuffer[i].packetID != packet.packetID) {
                continue;
            }
            if (liveDataBuffer[i].valueType != packet.valueType) {
                return Dashboard_Alert(dashboard, "Live Data Type Mismatch");
            }
            switch (packet.valueType) {
                case TYPE_FLOAT:
                    *((float *) liveDataPtr[i]) = packet.floatValue;
                    break;
                case TYPE_BOOL:
                    *((bool *) liveDataPtr[i]) = packet.boolValue;
                    break;
                case TYPE_INT32:
                    *((int32_t *) liveDataPtr[i]) = packet.int32Value;
                    break;
                case TYPE_UINT32:
                    *((uint32_t *) liveDataPtr[i]) = packet.uint32Value;
                    break;
                default:
                    break;
            }
            // Echo the list back so the host shows what was applied.
            return sendLiveData(dashboard);
        }
        return Dashboard_Alert(dashboard, "Live Data ID not found");
    }
    return DASHBOARD_OK;
}

static void rxReset(Dashboard_t *dashboard) {
    dashboard->rxIndex = 0;
    dashboard->rxExpected = 0;
    dashboard->packetStatus = Dashboard_Packet_WAITING;
}

static bool headerValid(const DashboardPacketHeader_t *h) {
    if (h->packetType != ID_Modify && h->packetType != ID_Request_LiveData) {
        return false;
    }
    if (crc16((const char *) h, sizeof(DashboardPacketHeader_t) - sizeof(h->checksum), 0) != h->checksum) {
        return false;
    }
    uint32_t total = sizeof(DashboardPacketHeader_t) + h->payloadKeySize + h->payloadValueSize +
                     sizeof(DashboardPacketTail_t);
    return total <= kRxBufSize;
}

static Dashboard_Status_t feedByte(Dashboard_t *dashboard, uint8_t byte) {
    rxBuffer[dashboard->rxIndex++] = byte;

    if (dashboard->packetStatus == Dashboard_Packet_WAITING) {
        if (dashboard->rxIndex < sizeof(DashboardPacketHeader_t)) {
            return DASHBOARD_OK;
        }
        memcpy(&dashboard->currentPacketHeader, rxBuffer, sizeof(DashboardPacketHeader_t));
        if (headerValid(&dashboard->currentPacketHeader)) {
            dashboard->rxExpected = sizeof(DashboardPacketHeader_t) +
                                    dashboard->currentPacketHeader.payloadKeySize +
                                    dashboard->currentPacketHeader.payloadValueSize +
                                    sizeof(DashboardPacketTail_t);
            dashboard->packetStatus = Dashboard_Packet_HEADER_RECEIVED;
        } else {
            // Slide the window by one byte and keep looking for a valid header.
            memmove(rxBuffer, rxBuffer + 1, sizeof(DashboardPacketHeader_t) - 1);
            dashboard->rxIndex = sizeof(DashboardPacketHeader_t) - 1;
        }
        return DASHBOARD_OK;
    }

    if (dashboard->rxIndex < dashboard->rxExpected) {
        return DASHBOARD_OK;
    }

    const DashboardPacketHeader_t *h = &dashboard->currentPacketHeader;
    uint32_t payloadSize = h->payloadKeySize + h->payloadValueSize;
    DashboardPacketTail_t tail;
    memcpy(&tail, rxBuffer + sizeof(DashboardPacketHeader_t) + payloadSize, sizeof(tail));
    uint32_t checksum = crc32((const char *) rxBuffer + sizeof(DashboardPacketHeader_t), payloadSize, 0);

    Dashboard_Status_t status = DASHBOARD_OK;
    if (checksum == tail.payloadChecksum) {
        dashboard->rxPackets++;
        status = processPacket(dashboard);
    } else {
        dashboard->rxErrors++;
        status = Dashboard_Alert(dashboard, "Payload checksum mismatch");
    }
    rxReset(dashboard);
    return status;
}

// ---------------------------------------------------------------------------
// Public API
// ---------------------------------------------------------------------------

Dashboard_Status_t Dashboard_Init(Dashboard_t *dashboard,
                                  fpSendData sendData,
                                  fpReadData readData,
                                  fpHasData hasData) {
    if (dashboard == NULL || sendData == NULL || readData == NULL || hasData == NULL) {
        return DASHBOARD_ERR_INVALID_ARG;
    }
    memset(dashboard, 0, sizeof(*dashboard));
    dashboard->sendData = sendData;
    dashboard->readData = readData;
    dashboard->hasData = hasData;
    dashboard->packetStatus = Dashboard_Packet_WAITING;
    memset(telemetryTable, 0, sizeof(telemetryTable));
    return DASHBOARD_OK;
}

void Dashboard_Set_Tx_Free_Callback(Dashboard_t *dashboard, fpTxFree txFree) {
    if (dashboard) dashboard->txFree = txFree;
}

void Dashboard_Set_Millis_Callback(Dashboard_t *dashboard, fpMillis millis) {
    if (dashboard) dashboard->millis = millis;
}

void Dashboard_Set_Telemetry_Rate(Dashboard_t *dashboard, uint32_t hz) {
    if (dashboard) dashboard->telemetryPeriodMs = hz ? (1000 / hz) : 0;
}

void Dashboard_Set_Legacy_Telemetry(Dashboard_t *dashboard, bool legacy) {
    if (dashboard) dashboard->legacyTelemetry = legacy;
}

Dashboard_Status_t Dashboard_Register_LiveData(Dashboard_t *dashboard, const char *label, void *data, ValueType_t type) {
    if (dashboard == NULL || label == NULL || data == NULL || dashboard->liveDataCount >= kLiveDataBufSize ||
        type == TYPE_STRING) {
        return DASHBOARD_ERR_INVALID_ARG;
    }
    LiveDataPacket_t *p = &liveDataBuffer[dashboard->liveDataCount];
    memset(p, 0, sizeof(*p));
    p->packetID = (uint8_t) dashboard->liveDataCount;
    strncpy(p->label, label, sizeof(p->label) - 1);
    p->label[sizeof(p->label) - 1] = '\0';
    p->valueType = type;
    liveDataPtr[dashboard->liveDataCount] = data;
    dashboard->liveDataCount++;
    return DASHBOARD_OK;
}

static TelemetryEntry_t *findOrAddEntry(Dashboard_t *dashboard, const char *key, uint8_t type) {
    size_t len = strlen(key);
    if (len > DASHBOARD_MAX_KEY_LEN) len = DASHBOARD_MAX_KEY_LEN;
    for (uint16_t i = 0; i < dashboard->telemetryCount; i++) {
        TelemetryEntry_t *e = &telemetryTable[i];
        if (e->keyLen == len && memcmp(e->key, key, len) == 0) {
            e->type = type;
            return e;
        }
    }
    if (dashboard->telemetryCount >= DASHBOARD_MAX_TELEMETRY) {
        return NULL;
    }
    TelemetryEntry_t *e = &telemetryTable[dashboard->telemetryCount++];
    memcpy(e->key, key, len);
    e->key[len] = '\0';
    e->keyLen = (uint8_t) len;
    e->type = type;
    return e;
}

static Dashboard_Status_t telemetryNumeric(Dashboard_t *dashboard, const char *key, uint8_t type, uint32_t raw) {
    if (key == NULL || dashboard == NULL) {
        return DASHBOARD_ERR_INVALID_ARG;
    }
    if (dashboard->legacyTelemetry) {
        // v2 hosts do not know TYPE_BOOL, send it as an int32
        uint8_t wireType = (type == TYPE_BOOL) ? TYPE_INT32 : type;
        return sendPacket(dashboard, ID_Telemetry, wireType, key, (uint16_t) strlen(key), &raw, sizeof(raw));
    }
    TelemetryEntry_t *e = findOrAddEntry(dashboard, key, type);
    if (e == NULL) {
        return DASHBOARD_ERR_NO_SPACE;
    }
    e->v.u = raw;
    dashboard->telemetryDirty = true;
    return DASHBOARD_OK;
}

Dashboard_Status_t Dashboard_Telemetry_Float(Dashboard_t *dashboard, const char *key, float value) {
    uint32_t raw;
    memcpy(&raw, &value, sizeof(raw));
    return telemetryNumeric(dashboard, key, TYPE_FLOAT, raw);
}

Dashboard_Status_t Dashboard_Telemetry_Int32(Dashboard_t *dashboard, const char *key, int32_t value) {
    uint32_t raw;
    memcpy(&raw, &value, sizeof(raw));
    return telemetryNumeric(dashboard, key, TYPE_INT32, raw);
}

Dashboard_Status_t Dashboard_Telemetry_Uint32(Dashboard_t *dashboard, const char *key, uint32_t value) {
    return telemetryNumeric(dashboard, key, TYPE_UINT32, value);
}

Dashboard_Status_t Dashboard_Telemetry_Bool(Dashboard_t *dashboard, const char *key, bool value) {
    return telemetryNumeric(dashboard, key, TYPE_BOOL, value ? 1u : 0u);
}

Dashboard_Status_t Dashboard_Telemetry_Str(Dashboard_t *dashboard, const char *key, const char *value) {
    if (key == NULL || value == NULL || dashboard == NULL) {
        return DASHBOARD_ERR_INVALID_ARG;
    }
    if (dashboard->legacyTelemetry) {
        return sendPacket(dashboard, ID_Telemetry, TYPE_STRING, key, (uint16_t) strlen(key),
                          value, (uint16_t) strlen(value));
    }
    TelemetryEntry_t *e = findOrAddEntry(dashboard, key, TYPE_STRING);
    if (e == NULL) {
        return DASHBOARD_ERR_NO_SPACE;
    }
    size_t len = strlen(value);
    if (len > DASHBOARD_MAX_STR_LEN) len = DASHBOARD_MAX_STR_LEN;
    memcpy(e->str, value, len);
    e->str[len] = '\0';
    e->strLen = (uint8_t) len;
    dashboard->telemetryDirty = true;
    return DASHBOARD_OK;
}

Dashboard_Status_t Dashboard_Telemetry_Flush(Dashboard_t *dashboard) {
    if (dashboard == NULL) {
        return DASHBOARD_ERR_INVALID_ARG;
    }
    if (dashboard->telemetryCount == 0) {
        return DASHBOARD_OK;
    }

    uint32_t w = sizeof(DashboardPacketHeader_t);
    const uint32_t limit = kTxBufSize - sizeof(DashboardPacketTail_t);
    for (uint16_t i = 0; i < dashboard->telemetryCount; i++) {
        const TelemetryEntry_t *e = &telemetryTable[i];
        uint32_t valueLen = (e->type == TYPE_STRING) ? (1u + e->strLen) : 4u;
        uint32_t need = sizeof(TelemetryBatchEntryHeader_t) + e->keyLen + valueLen;
        if (w + need > limit) {
            break;
        }
        txBuffer[w++] = e->type;
        txBuffer[w++] = e->keyLen;
        memcpy(&txBuffer[w], e->key, e->keyLen);
        w += e->keyLen;
        if (e->type == TYPE_STRING) {
            txBuffer[w++] = e->strLen;
            memcpy(&txBuffer[w], e->str, e->strLen);
            w += e->strLen;
        } else {
            memcpy(&txBuffer[w], &e->v.u, 4);
            w += 4;
        }
    }

    uint16_t valueSize = (uint16_t) (w - sizeof(DashboardPacketHeader_t));
    DashboardPacketHeader_t header;
    craftHeader(&header, ID_Telemetry_Batch, TYPE_UINT32, 0, valueSize, nowMs(dashboard));
    memcpy(txBuffer, &header, sizeof(header));

    DashboardPacketTail_t tail;
    tail.payloadChecksum = crc32((const char *) &txBuffer[sizeof(header)], valueSize, 0);
    memcpy(&txBuffer[w], &tail, sizeof(tail));
    w += sizeof(tail);

    Dashboard_Status_t status = sendFrame(dashboard, w);
    if (status == DASHBOARD_OK) {
        dashboard->telemetryDirty = false;
    }
    return status;
}

Dashboard_Status_t Dashboard_Alert(Dashboard_t *dashboard, const char *str) {
    if (str == NULL || dashboard == NULL) {
        return DASHBOARD_ERR_INVALID_ARG;
    }
    size_t len = strlen(str);
    if (len > 1024) len = 1024;
    return sendPacket(dashboard, ID_Alert, TYPE_STRING, NULL, 0, str, (uint16_t) len);
}

Dashboard_Status_t Dashboard_Update(Dashboard_t *dashboard) {
    if (dashboard == NULL) {
        return DASHBOARD_ERR_INVALID_ARG;
    }
    Dashboard_Status_t result = DASHBOARD_OK;

    // 1. Receive. Read only what is buffered, so this never waits on the UART.
    uint32_t budget = kRxBudgetPerUpdate;
    char chunk[kRxReadChunk];
    while (budget > 0) {
        uint32_t available = 0;
        if (!dashboard->hasData(&available) || available == 0) {
            break;
        }
        uint32_t n = available;
        if (n > sizeof(chunk)) n = sizeof(chunk);
        if (n > budget) n = budget;
        uint32_t got = dashboard->readData(chunk, n);
        if (got == 0 || got > n) {
            break;
        }
        dashboard->rxLastByteMs = nowMs(dashboard);
        for (uint32_t i = 0; i < got; i++) {
            Dashboard_Status_t s = feedByte(dashboard, (uint8_t) chunk[i]);
            if (s != DASHBOARD_OK) result = s;
        }
        budget -= got;
    }

    // Drop a half received packet if the rest never arrives.
    if (dashboard->packetStatus != Dashboard_Packet_WAITING && dashboard->millis != NULL &&
        (nowMs(dashboard) - dashboard->rxLastByteMs) > kRxTimeoutMs) {
        dashboard->rxErrors++;
        rxReset(dashboard);
    }

    // 2. Send the telemetry batch.
    if (!dashboard->legacyTelemetry && dashboard->telemetryDirty) {
        bool due = true;
        uint32_t now = nowMs(dashboard);
        if (dashboard->telemetryPeriodMs != 0 && dashboard->millis != NULL) {
            due = (now - dashboard->lastTelemetryMs) >= dashboard->telemetryPeriodMs;
        }
        if (due) {
            Dashboard_Status_t s = Dashboard_Telemetry_Flush(dashboard);
            if (s == DASHBOARD_OK) {
                dashboard->lastTelemetryMs = now;
            } else if (s != DASHBOARD_ERR_TX_BUSY) {
                result = s;
            }
        }
    }
    return result;
}

// ---------------------------------------------------------------------------
// Checksums
// ---------------------------------------------------------------------------

uint32_t crc32(const char *s, uint32_t n, uint32_t crc) {
    const uint8_t *p = (const uint8_t *) s;
    for (uint32_t i = 0; i < n; i++) {
        uint8_t ch = p[i];
        for (uint32_t j = 0; j < 8; j++) {
            uint32_t b = (ch ^ crc) & 1;
            crc >>= 1;
            if (b) crc = crc ^ 0xEDB88320;
            ch >>= 1;
        }
    }
    return crc;
}

uint16_t crc16(const char *s, uint32_t n, uint16_t crc) {
    const uint8_t *p = (const uint8_t *) s;
    for (uint32_t i = 0; i < n; i++) {
        crc ^= p[i];
        for (uint32_t j = 0; j < 8; j++) {
            if (crc & 1) {
                crc = (crc >> 1) ^ 0xA001;
            } else {
                crc >>= 1;
            }
        }
    }
    return crc;
}
