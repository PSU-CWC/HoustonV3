#pragma once
/*
 * Houston Dashboard protocol, version 3.
 *
 * This file is shared by the ESP32 firmware and the Houston desktop app.
 * Drop Dashboard.c, Dashboard.h, COBS.c and COBS.h into the firmware's main/ folder
 * in place of the old copies. The old API is unchanged, so existing code such as
 * WEC-2025-2026 main.c compiles without edits.
 *
 * Wire format (identical to protocol v2, so old and new firmware and hosts interoperate):
 *   device -> host : [0x00] COBS( header | key | value | tail ) 0x00
 *   host -> device : header | key | value | tail          (raw, not COBS encoded)
 *   header.checksum      = crc16 of the header bytes before the checksum field
 *   tail.payloadChecksum = crc32 of key bytes followed by value bytes
 *
 * What changed from v2:
 *   - Telemetry is batched. Dashboard_Telemetry_* calls store the latest value per key,
 *     and Dashboard_Update() sends all of them in one ID_Telemetry_Batch packet.
 *     That is about 40% fewer bytes on the wire and one CSV row per batch on the host.
 *     Call Dashboard_Set_Legacy_Telemetry(&d, true) to send one ID_Telemetry packet
 *     per value instead, for HoustonV2 hosts.
 *   - header.timestamp carries the device time in ms when a millis callback is set.
 *   - The receive parser resynchronises byte by byte after noise or a dropped byte.
 *     The v2 parser could stay misaligned forever after one bad byte.
 *   - Sending never blocks the control loop when a TX free-space callback is set:
 *     a frame that does not fit in the UART TX buffer is dropped and counted.
 *   - After a Modify packet the device replies with the live data list, so the host
 *     shows the value that was actually applied (after any clamping by the firmware).
 */

#include <stdint.h>
#include <string.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

#define DASHBOARD_PROTOCOL_VERSION 3

typedef enum {
    DASHBOARD_OK = 0,
    DASHBOARD_ERR_INVALID_ARG,
    DASHBOARD_ERR_SEND_FAIL,
    DASHBOARD_ERR_NO_SPACE,
    DASHBOARD_ERR_COBS_FAILED,
    DASHBOARD_ERR_TX_BUSY,      // frame dropped because the TX buffer was full
} Dashboard_Status_t;

typedef enum {
    Dashboard_Packet_WAITING = 0,
    Dashboard_Packet_HEADER_RECEIVED,
    Dashboard_Packet_RECEIVING_PAYLOAD,
    Dashboard_Packet_TAIL_RECEIVED,
} Dashboard_Packet_Status_t;

// Write `size` bytes. Return true on success.
typedef bool (*fpSendData)(const char *, uint32_t);

// Read up to `size` bytes into buf. Return the number of bytes read.
typedef uint32_t (*fpReadData)(char *buf, uint32_t size);

// Store the number of buffered RX bytes in *size. Return true on success.
typedef bool (*fpHasData)(uint32_t *size);

// Optional: return the free space in the TX buffer, in bytes.
typedef uint32_t (*fpTxFree)(void);

// Optional: return milliseconds since boot.
typedef uint32_t (*fpMillis)(void);

typedef enum {
    ID_Telemetry = 0x30,          // one key/value (v2)
    ID_Alert = 0x31,
    ID_Modify = 0x32,             // host -> device
    ID_Request_LiveData = 0x33,   // host -> device
    ID_Response_LiveData = 0x34,
    ID_Telemetry_Batch = 0x35,    // many key/values in one packet (v3)
} PacketID_t;

typedef enum {
    TYPE_UINT32 = 0x00,
    TYPE_INT32 = 0x01,
    TYPE_FLOAT = 0x02,
    TYPE_BOOL = 0x03,
    TYPE_STRING = 0x04
} ValueType_t;

#pragma pack(push, 1)

typedef struct {
    uint8_t packetType;
    uint8_t packetContentType;
    uint16_t payloadKeySize;
    uint16_t payloadValueSize;
    uint32_t timestamp;
    uint16_t checksum;
} DashboardPacketHeader_t;

typedef struct {
    uint8_t packetID;
    char label[16];
    uint8_t valueType;
    union {
        float floatValue;
        bool boolValue;
        int32_t int32Value;
        uint32_t uint32Value;
    };
} LiveDataPacket_t;

typedef struct {
    uint32_t payloadChecksum;
} DashboardPacketTail_t;

/*
 * ID_Telemetry_Batch payload (header.payloadKeySize = 0, everything is in the value):
 *   repeated:
 *     uint8_t type        (ValueType_t)
 *     uint8_t keyLen
 *     char    key[keyLen]
 *     numeric types: 4 bytes little endian (bool is sent as uint32 0 or 1)
 *     TYPE_STRING  : uint8_t len, char str[len]
 */
typedef struct {
    uint8_t type;
    uint8_t keyLen;
} TelemetryBatchEntryHeader_t;

#pragma pack(pop)

enum {
    DASHBOARD_MAX_TELEMETRY = 48,        // distinct telemetry keys
    DASHBOARD_MAX_KEY_LEN = 31,
    DASHBOARD_MAX_STR_LEN = 31,
};

typedef struct Dashboard {
    uint16_t liveDataCount;
    fpSendData sendData;
    fpReadData readData;
    fpHasData hasData;
    fpTxFree txFree;          // optional, NULL = always try to send (may block)
    fpMillis millis;          // optional, NULL = timestamp 0 and no rate limit
    Dashboard_Packet_Status_t packetStatus;
    DashboardPacketHeader_t currentPacketHeader;

    // receive state
    uint32_t rxIndex;
    uint32_t rxExpected;
    uint32_t rxLastByteMs;

    // telemetry state
    bool legacyTelemetry;
    uint16_t telemetryCount;
    bool telemetryDirty;
    uint32_t telemetryPeriodMs;   // 0 = send every Dashboard_Update()
    uint32_t lastTelemetryMs;

    // statistics
    uint32_t framesSent;
    uint32_t framesDropped;
    uint32_t rxPackets;
    uint32_t rxErrors;
} Dashboard_t;

uint32_t crc32(const char *s, uint32_t n, uint32_t crc);
uint16_t crc16(const char *s, uint32_t n, uint16_t crc);

void craftDashboardHeaderPacket(DashboardPacketHeader_t *packetHeader, uint8_t packetType, uint8_t contentType,
                                uint16_t keyLen, uint16_t valueSize);

Dashboard_Status_t Dashboard_Init(Dashboard_t *dashboard, fpSendData sendData,
                                  fpReadData readData, fpHasData hasData);

// Optional setup (call after Dashboard_Init)
void Dashboard_Set_Tx_Free_Callback(Dashboard_t *dashboard, fpTxFree txFree);
void Dashboard_Set_Millis_Callback(Dashboard_t *dashboard, fpMillis millis);
// Limit batched telemetry to `hz` packets per second. 0 = as fast as Dashboard_Update() runs (default).
void Dashboard_Set_Telemetry_Rate(Dashboard_t *dashboard, uint32_t hz);
// true = send each Dashboard_Telemetry_* call immediately as an ID_Telemetry packet (v2 behaviour).
void Dashboard_Set_Legacy_Telemetry(Dashboard_t *dashboard, bool legacy);

Dashboard_Status_t Dashboard_Alert(Dashboard_t *dashboard, const char *str);

Dashboard_Status_t Dashboard_Telemetry_Float(Dashboard_t *dashboard, const char *key, float value);

Dashboard_Status_t Dashboard_Telemetry_Int32(Dashboard_t *dashboard, const char *key, int32_t value);

Dashboard_Status_t Dashboard_Telemetry_Uint32(Dashboard_t *dashboard, const char *key, uint32_t value);

Dashboard_Status_t Dashboard_Telemetry_Bool(Dashboard_t *dashboard, const char *key, bool value);

Dashboard_Status_t Dashboard_Telemetry_Str(Dashboard_t *dashboard, const char *key, const char *value);

// Send the pending telemetry batch now, ignoring the rate limit.
Dashboard_Status_t Dashboard_Telemetry_Flush(Dashboard_t *dashboard);

Dashboard_Status_t Dashboard_Register_LiveData(Dashboard_t *dashboard, const char *label, void *data, ValueType_t type);

// Call once per loop: handles received packets and sends the telemetry batch.
Dashboard_Status_t Dashboard_Update(Dashboard_t *dashboard);

#ifdef __cplusplus
}
#endif
