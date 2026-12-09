#pragma once

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <map>
#include <mutex>
#include <string>
#include <vector>
#include <chrono>

#include "../Util.h"
#include "../../esp32/Dashboard.h"

// One decoded telemetry value.
struct TelemetrySample {
    std::string key;
    uint8_t type = TYPE_FLOAT;
    double value = 0.0;     // numeric types
    std::string text;       // TYPE_STRING
};

// Fixed size ring buffer of (time, value) points, oldest first.
class HistoryBuffer {
public:
    explicit HistoryBuffer(size_t capacity = 30000) : xs(capacity), ys(capacity), cap(capacity) {}

    void add(double x, double y) {
        xs[head] = x;
        ys[head] = y;
        head = (head + 1) % cap;
        if (count < cap) count++;
    }

    void clear() {
        head = 0;
        count = 0;
    }

    size_t size() const { return count; }

    // i = 0 is the oldest point
    double x(size_t i) const { return xs[(head + cap - count + i) % cap]; }

    double y(size_t i) const { return ys[(head + cap - count + i) % cap]; }

    // First index with x >= t (times are close to monotonic, so binary search is fine)
    size_t lowerBound(double t) const {
        size_t lo = 0, hi = count;
        while (lo < hi) {
            size_t mid = (lo + hi) / 2;
            if (x(mid) < t) lo = mid + 1; else hi = mid;
        }
        return lo;
    }

private:
    std::vector<double> xs, ys;
    size_t cap;
    size_t head = 0;
    size_t count = 0;
};

struct TelemetryChannel {
    uint8_t type = TYPE_FLOAT;
    bool numeric = true;
    double value = 0.0;
    std::string text;
    uint64_t count = 0;
    double lastTime = 0.0;
    HistoryBuffer history;
};

// What the UI shows for one channel.
struct TelemetryView {
    std::string key;
    std::string display;
    double value = 0.0;
    bool numeric = true;
    double rateHz = 0.0;
};

/*
 * Holds every telemetry value. Written by the serial thread for every packet,
 * read by the UI thread. All public methods are thread safe.
 *
 * CSV logging happens here, on the serial thread, one row per telemetry cycle,
 * so the file gets every sample no matter how fast the UI is drawing.
 *   - v3 firmware: one ID_Telemetry_Batch packet = one row.
 *   - v2 firmware: values arrive one per packet; a row is written when the
 *     firmware starts its next loop (see ingest()).
 */
class TelemetryStore {
public:
    // Clear everything when a new device is attached.
    void reset() {
        std::lock_guard<std::mutex> lock(mutex);
        channels.clear();
        order.clear();
        pendingRow.clear();
        haveDeviceOffset = false;
        totalRows = 0;
    }

    // Called by the serial thread.
    void ingest(const std::vector<TelemetrySample> &samples, uint32_t deviceMs, bool completeRow) {
        std::lock_guard<std::mutex> lock(mutex);
        double t = sampleTime(deviceMs);
        for (const auto &s: samples) {
            // v2 firmware sends its keys in the same order every loop. A new row starts at
            // the first key ever seen (the loop's first value, since the ESP32 resets when
            // the port opens), or when any key repeats. Using the first key means one lost
            // packet only spoils one row instead of shifting every row after it.
            if (!completeRow && !pendingRow.empty() &&
                (pendingRow.count(s.key) || (!order.empty() && s.key == order.front()))) {
                commitRow();
            }
            if (pendingRow.empty()) {
                pendingHostMs = epochMs();
                pendingDeviceMs = deviceMs;
                pendingTime = t;
            }
            auto it = channels.find(s.key);
            if (it == channels.end()) {
                it = channels.emplace(s.key, TelemetryChannel()).first;
                order.push_back(s.key);
            }
            TelemetryChannel &ch = it->second;
            ch.type = s.type;
            ch.numeric = (s.type != TYPE_STRING);
            ch.value = s.value;
            ch.text = ch.numeric ? formatDisplay(s.type, s.value) : s.text;
            ch.count++;
            ch.lastTime = t;
            if (ch.numeric) {
                ch.history.add(t, s.value);
            }
            pendingRow[s.key] = s;
        }
        if (completeRow) {
            commitRow();
        }
    }

    // ---- CSV ----

    bool startRecording(const std::string &path, std::string &error) {
        std::lock_guard<std::mutex> lock(mutex);
        if (csv.is_open()) csv.close();
        csv.open(path, std::ios::out | std::ios::trunc);
        if (!csv.is_open()) {
            error = "Could not open " + path;
            return false;
        }
        csvPath = path;
        csvColumns.clear();
        csvHeaderWritten = false;
        csvRows = 0;
        csvMissingKeys = 0;
        lastFlush = Util::now();
        if (!order.empty()) {
            writeCsvHeader();
        }
        return true;
    }

    // ---- Sweep markers (written by the UI thread, added to every CSV row) ----

    // Names of the swept variables. Becomes CSV columns when the header is written
    // (call before startRecording to include them).
    void setSweepColumns(const std::vector<std::string> &names) {
        std::lock_guard<std::mutex> lock(mutex);
        sweepNames = names;
        sweepValues.assign(names.size(), NAN);
        sweepPoint = -1;
    }

    void setSweepPoint(int64_t point, const std::vector<double> &values) {
        std::lock_guard<std::mutex> lock(mutex);
        sweepPoint = point;
        sweepValues = values;
    }

    void clearSweepPoint() {
        std::lock_guard<std::mutex> lock(mutex);
        sweepPoint = -1;
        std::fill(sweepValues.begin(), sweepValues.end(), NAN);
    }

    // Live Data values the ESP holds (e.g. the wind speed typed in), written as "Live <label>" columns.
    // Set by the UI thread every frame; the columns are fixed when the header is written.
    void setLiveValues(const std::map<std::string, double> &values) {
        std::lock_guard<std::mutex> lock(mutex);
        liveValues = values;
    }

    void stopRecording() {
        std::lock_guard<std::mutex> lock(mutex);
        if (csv.is_open()) {
            csv.flush();
            csv.close();
        }
    }

    bool isRecording() {
        std::lock_guard<std::mutex> lock(mutex);
        return csv.is_open();
    }

    uint64_t recordedRows() {
        std::lock_guard<std::mutex> lock(mutex);
        return csvRows;
    }

    // Number of keys that appeared after recording started (not in the CSV header).
    size_t recordingMissingKeys() {
        std::lock_guard<std::mutex> lock(mutex);
        return csvMissingKeys;
    }

    std::string recordingPath() {
        std::lock_guard<std::mutex> lock(mutex);
        return csvPath;
    }

    // ---- Reading for the UI ----

    uint64_t rowCount() {
        std::lock_guard<std::mutex> lock(mutex);
        return totalRows;
    }

    std::vector<std::string> keys() {
        std::lock_guard<std::mutex> lock(mutex);
        return order;
    }

    std::vector<std::string> numericKeys() {
        std::lock_guard<std::mutex> lock(mutex);
        std::vector<std::string> out;
        for (auto &k: order) {
            if (channels[k].numeric) out.push_back(k);
        }
        return out;
    }

    bool latest(const std::string &key, double &value) {
        std::lock_guard<std::mutex> lock(mutex);
        auto it = channels.find(key);
        if (it == channels.end() || !it->second.numeric) return false;
        value = it->second.value;
        return true;
    }

    // Like latest(), also returns how many seconds ago the value arrived.
    bool latest(const std::string &key, double &value, double &ageSeconds) {
        std::lock_guard<std::mutex> lock(mutex);
        auto it = channels.find(key);
        if (it == channels.end() || !it->second.numeric) return false;
        value = it->second.value;
        ageSeconds = Util::now() - it->second.lastTime;
        return true;
    }

    // Snapshot of all channels, with per-channel update rate since the last call
    // that passed the same `prevCounts` map.
    std::vector<TelemetryView> snapshot(std::map<std::string, uint64_t> &prevCounts, double &prevTime) {
        std::lock_guard<std::mutex> lock(mutex);
        double now = Util::now();
        double dt = now - prevTime;
        std::vector<TelemetryView> out;
        out.reserve(order.size());
        for (auto &k: order) {
            const TelemetryChannel &ch = channels[k];
            TelemetryView v;
            v.key = k;
            v.display = ch.text;
            v.value = ch.value;
            v.numeric = ch.numeric;
            auto pc = prevCounts.find(k);
            if (pc != prevCounts.end() && dt > 0.0) {
                v.rateHz = (double) (ch.count - pc->second) / dt;
            }
            prevCounts[k] = ch.count;
            out.push_back(std::move(v));
        }
        prevTime = now;
        return out;
    }

    // Seconds on the same time base the plot history uses.
    double now() {
        std::lock_guard<std::mutex> lock(mutex);
        return Util::now();
    }

    // Run f(channels) with the lock held (used for plotting without copying).
    template<typename F>
    void withChannels(F &&f) {
        std::lock_guard<std::mutex> lock(mutex);
        f(channels);
    }

private:
    std::mutex mutex;
    std::map<std::string, TelemetryChannel> channels;
    std::vector<std::string> order;     // first-seen order, used for table and CSV columns
    uint64_t totalRows = 0;

    // row assembly
    std::map<std::string, TelemetrySample> pendingRow;
    int64_t pendingHostMs = 0;
    uint32_t pendingDeviceMs = 0;
    double pendingTime = 0.0;

    // device clock -> host clock
    bool haveDeviceOffset = false;
    double deviceOffset = 0.0;

    // csv
    std::ofstream csv;
    std::string csvPath;
    std::vector<std::string> csvColumns;
    std::vector<std::string> csvSweepNames;
    bool csvHeaderWritten = false;
    uint64_t csvRows = 0;

    // sweep markers
    int64_t sweepPoint = -1;
    std::vector<std::string> sweepNames;
    std::vector<double> sweepValues;
    std::map<std::string, double> liveValues;
    std::vector<std::string> csvLiveNames;
    size_t csvMissingKeys = 0;
    double lastFlush = 0.0;

    static int64_t epochMs() {
        using namespace std::chrono;
        return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
    }

    // Use the device timestamp when the firmware sends one: samples keep their real
    // spacing even when USB delivers them in bursts.
    double sampleTime(uint32_t deviceMs) {
        double host = Util::now();
        if (deviceMs == 0) return host;
        double dev = deviceMs / 1000.0;
        if (!haveDeviceOffset || std::fabs(dev + deviceOffset - host) > 0.5) {
            deviceOffset = host - dev;   // first packet, device reset, or drift
            haveDeviceOffset = true;
        }
        return dev + deviceOffset;
    }

    static std::string formatDisplay(uint8_t type, double v) {
        char buf[64];
        switch (type) {
            case TYPE_FLOAT:
                std::snprintf(buf, sizeof(buf), "%.3f", v);
                break;
            case TYPE_BOOL:
                return v != 0.0 ? "true" : "false";
            default:
                std::snprintf(buf, sizeof(buf), "%.0f", v);
                break;
        }
        return buf;
    }

    static std::string formatCsv(const TelemetrySample &s) {
        if (s.type == TYPE_STRING) {
            std::string out = "\"";
            for (char c: s.text) {
                if (c == '"') out += '"';
                out += c;
            }
            return out + "\"";
        }
        char buf[64];
        if (s.type == TYPE_FLOAT) {
            std::snprintf(buf, sizeof(buf), "%.7g", s.value);
        } else {
            std::snprintf(buf, sizeof(buf), "%.0f", s.value);
        }
        return buf;
    }

    void writeCsvHeader() {
        csvColumns = order;
        csv << "host_time_ms,elapsed_s,device_time_ms";
        for (auto &k: csvColumns) {
            std::string escaped = k;
            if (escaped.find(',') != std::string::npos) escaped = "\"" + escaped + "\"";
            csv << "," << escaped;
        }
        csvSweepNames = sweepNames;
        csv << ",sweep_point";
        for (auto &k: csvSweepNames) {
            csv << ",\"sweep " << k << "\"";
        }
        csvLiveNames.clear();
        for (auto &kv: liveValues) {
            csvLiveNames.push_back(kv.first);
            std::string name = "Live " + kv.first;
            csv << "," << (name.find(',') != std::string::npos ? "\"" + name + "\"" : name);
        }
        csv << "\n";
        csvHeaderWritten = true;
    }

    void commitRow() {
        if (pendingRow.empty()) return;
        totalRows++;
        if (csv.is_open()) {
            if (!csvHeaderWritten) {
                writeCsvHeader();
            }
            char head[96];
            std::snprintf(head, sizeof(head), "%lld,%.4f,", (long long) pendingHostMs, pendingTime);
            csv << head;
            if (pendingDeviceMs != 0) csv << pendingDeviceMs;
            for (auto &k: csvColumns) {
                csv << ",";
                auto it = pendingRow.find(k);
                if (it != pendingRow.end()) {
                    csv << formatCsv(it->second);
                } else {
                    // not in this cycle: repeat the last known value
                    auto ch = channels.find(k);
                    if (ch != channels.end()) {
                        TelemetrySample s;
                        s.type = ch->second.type;
                        s.value = ch->second.value;
                        s.text = ch->second.text;
                        csv << formatCsv(s);
                    }
                }
            }
            csv << ",";
            if (sweepPoint >= 0) csv << sweepPoint;
            bool sameSweep = csvSweepNames == sweepNames;
            for (size_t i = 0; i < csvSweepNames.size(); i++) {
                csv << ",";
                if (sameSweep && sweepPoint >= 0 && i < sweepValues.size() && !std::isnan(sweepValues[i])) {
                    char v[32];
                    std::snprintf(v, sizeof(v), "%.7g", sweepValues[i]);
                    csv << v;
                }
            }
            for (auto &k: csvLiveNames) {
                csv << ",";
                auto it = liveValues.find(k);
                if (it != liveValues.end()) {
                    char v[32];
                    std::snprintf(v, sizeof(v), "%.7g", it->second);
                    csv << v;
                }
            }
            csv << "\n";
            csvRows++;
            csvMissingKeys = order.size() > csvColumns.size() ? order.size() - csvColumns.size() : 0;
            double now = Util::now();
            if (now - lastFlush > 1.0) {   // keep the file usable if the app crashes
                csv.flush();
                lastFlush = now;
            }
        }
        pendingRow.clear();
    }
};
