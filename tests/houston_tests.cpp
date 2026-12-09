// End-to-end tests: the ESP32 Dashboard library runs on one side of a pseudo-terminal,
// Houston's real serial stack (SerialProducer, Dispatcher, consumers, TelemetryStore,
// LiveDataPanel, SweepPanel) on the other. macOS and Linux only.
//
//   cmake -B build -DHOUSTON_TESTS=ON && cmake --build build --target houston_tests
//   ./build/houston_tests

#include <fcntl.h>
#include <stdlib.h>
#include <termios.h>
#include <unistd.h>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <thread>

#include "pch.h"
#include "components/RunMerge.h"
#include "producer/SerialProducer.h"
#include "consumer/TelemetryConsumer.h"
#include "consumer/AlertConsumer.h"
#include "consumer/LiveDataConsumer.h"
#include "components/LiveDataPanel.h"
#include "components/SweepPanel.h"

// ---------------------------------------------------------------------------
// Fake firmware UART on the pty master
// ---------------------------------------------------------------------------
static int masterFd = -1;
static std::string rxq;

static void pull() {
    char b[512];
    ssize_t r;
    while ((r = read(masterFd, b, sizeof b)) > 0) rxq.append(b, (size_t) r);
}

extern "C" {
static bool fw_send(const char *d, uint32_t n) { return write(masterFd, d, n) == (ssize_t) n; }
static uint32_t fw_read(char *b, uint32_t n) {
    pull();
    uint32_t m = std::min<uint32_t>(n, (uint32_t) rxq.size());
    memcpy(b, rxq.data(), m);
    rxq.erase(0, m);
    return m;
}
static bool fw_has(uint32_t *n) {
    pull();
    *n = (uint32_t) rxq.size();
    return true;
}
static uint32_t fw_millis() {
    static auto t0 = std::chrono::steady_clock::now();
    return 1 + (uint32_t) std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - t0).count();
}
}

static int failures = 0;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); failures++; } \
                      else printf("ok   %s\n", #c); } while (0)

static void sleepMs(int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }

// One headless ImGui frame so panels can drain their queues in render().
static void imguiFrame(const std::vector<Component *> &panels) {
    ImGui::GetIO().DeltaTime = 1.0f / 60.0f;
    ImGui::NewFrame();
    for (auto *p: panels) p->render();
    ImGui::EndFrame();
}

static std::vector<std::string> splitCsv(const std::string &line) {
    std::vector<std::string> out;
    std::string cell;
    bool quoted = false;
    for (char c: line) {
        if (c == '"') quoted = !quoted;
        else if (c == ',' && !quoted) { out.push_back(cell); cell.clear(); }
        else cell += c;
    }
    out.push_back(cell);
    return out;
}

// ---------------------------------------------------------------------------

static void testAxisValues() {
    printf("\n== SweepPanel::axisValues\n");
    SweepPanel::Axis a;
    a.start = 0; a.end = 2; a.step = 0.5f;
    CHECK(SweepPanel::axisValues(a, false).size() == 5);
    a.step = 0.3f;
    auto v = SweepPanel::axisValues(a, false);
    CHECK(v.size() == 8 && std::fabs(v.back() - 2.0) < 1e-6);   // 0 .. 1.8, then 2.0
    a.start = 0; a.end = 100; a.step = 10;
    CHECK(SweepPanel::axisValues(a, true).size() == 11);
    a.start = 100; a.end = 0;
    v = SweepPanel::axisValues(a, true);
    CHECK(v.front() == 100 && v.back() == 0);
    a.step = 0;
    CHECK(SweepPanel::axisValues(a, false).empty());
}

// Telemetry CSV with "Live <label>" columns, merged onto an IMU timeline like ImuPanel::stopRecording does
static void testLiveColumnsAndMerge(const std::filesystem::path &dir) {
    std::string csv = (dir / "run.csv").string(), imu = (dir / "run_imu1.csv").string();
    TelemetryStore store;
    std::string err;
    store.setLiveValues({{"Wind Speed", 9}});
    store.ingest({{"RPM", TYPE_FLOAT, 1500.0, ""}}, 0, true);
    CHECK(store.startRecording(csv, err));
    store.ingest({{"RPM", TYPE_FLOAT, 1600.0, ""}}, 0, true);
    store.stopRecording();
    std::ifstream in(csv);
    std::string head, row;
    std::getline(in, head);
    std::getline(in, row);
    CHECK(head.find(",Live Wind Speed") != std::string::npos);
    CHECK(row.size() > 2 && row.substr(row.size() - 2) == ",9");

    RunTable t;
    CHECK(readRunTable(csv, "", t) && t.time.size() == 1);
    double ms = t.time[0];
    std::ofstream(imu) << "UnixMs,AsX(°/s)\n" << std::fixed << ms - 5 << ",1\n" << ms + 5 << ",2\n";
    RunTable a;
    CHECK(readRunTable(imu, "imu1_", a));
    std::string merged = (dir / "run_merged.csv").string();
    CHECK(writeMerged({a, t}, merged));
    std::ifstream m(merged);
    std::string h, r1, r2;
    std::getline(m, h); std::getline(m, r1); std::getline(m, r2);
    CHECK(h.find("imu1_AsX(°/s)") != std::string::npos && h.find("Live Wind Speed") != std::string::npos);
    CHECK(r1.substr(r1.size() - 1) == ",");                // before the first telemetry row: empty
    CHECK(r2.find(",1600,") != std::string::npos && r2.substr(r2.size() - 2) == ",9");
}

int main() {
    namespace fs = std::filesystem;
    fs::path tmp = fs::temp_directory_path() / "houston_tests";
    fs::create_directories(tmp);

    testAxisValues();
    testLiveColumnsAndMerge(tmp);

    masterFd = posix_openpt(O_RDWR | O_NOCTTY);
    if (masterFd < 0 || grantpt(masterFd) || unlockpt(masterFd)) {
        perror("pty");
        return 1;
    }
    struct termios t;
    tcgetattr(masterFd, &t);
    cfmakeraw(&t);
    tcsetattr(masterFd, TCSANOW, &t);
    fcntl(masterFd, F_SETFL, O_NONBLOCK);

    ImGui::CreateContext();
    ImGuiIO &io = ImGui::GetIO();
    io.DisplaySize = ImVec2(1280, 720);
    io.IniFilename = nullptr;
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;   // headless: no renderer

    TelemetryStore store;
    Dispatcher dispatcher;
    auto *tc = new TelemetryConsumer(&store);
    auto *lc = new LiveDataConsumer();
    dispatcher.registerHandler(ID_Alert, new AlertConsumer());
    dispatcher.registerHandler(ID_Telemetry, tc);
    dispatcher.registerHandler(ID_Telemetry_Batch, tc);
    dispatcher.registerHandler(ID_Response_LiveData, lc);

    SerialProducer serial(&dispatcher);
    serial.setPort(ptsname(masterFd));
    serial.setBaudRate(115200);

    printf("\n== Serial link and telemetry\n");
    CHECK(serial.start());

    Dashboard_t d;
    Dashboard_Init(&d, fw_send, fw_read, fw_has);
    Dashboard_Set_Millis_Callback(&d, fw_millis);
    float setCurrent = 0.5f;
    int32_t servo = 30;
    bool powerMode = false;
    Dashboard_Register_LiveData(&d, "Current", &setCurrent, TYPE_FLOAT);
    Dashboard_Register_LiveData(&d, "Servo Position", &servo, TYPE_INT32);
    Dashboard_Register_LiveData(&d, "Power Mode", &powerMode, TYPE_BOOL);

    const char *log = "I (312) Main: Hardware Initialized Successfully\r\n";
    write(masterFd, log, strlen(log));   // log text mixed into the stream

    auto firmwareLoop = [&](int i) {
        Dashboard_Telemetry_Float(&d, "Load Power", 10.0f + (float) i);
        Dashboard_Telemetry_Int32(&d, "RPM", 1000 + i);
        Dashboard_Telemetry_Float(&d, "Set Current", setCurrent);
        Dashboard_Telemetry_Int32(&d, "Servo Position", servo);
        Dashboard_Update(&d);
    };
    for (int i = 0; i < 100; i++) {
        firmwareLoop(i);
        sleepMs(2);
    }
    sleepMs(200);
    double v = 0;
    CHECK(store.latest("RPM", v) && v == 1099);
    CHECK(store.latest("Load Power", v) && std::fabs(v - 109.0) < 1e-4);
    CHECK(store.rowCount() == 100);
    CHECK(dispatcher.stats.headerErrors == 0 && dispatcher.stats.payloadErrors == 0);

    // ---- Live data list ----
    printf("\n== Live data\n");
    LiveDataPanel live("Live Data", &dispatcher);
    SweepPanel sweep("Sweep", &dispatcher, &live, &store);
    std::vector<Component *> panels = {&live, &sweep};
    live.start();
    sweep.start();

    auto step = [&](int i) {        // one main-loop iteration plus one firmware loop
        sweep.tick();
        imguiFrame(panels);
        serial.send_data(&dispatcher);
        firmwareLoop(i);
    };
    for (int i = 0; i < 300 && live.variables().size() < 3; i++) {
        step(i);
        sleepMs(5);
    }
    CHECK(live.variables().size() == 3);
    CHECK(live.find("Current") && std::fabs(live.find("Current")->value() - 0.5) < 1e-6);
    CHECK(live.find("Servo Position") && live.find("Servo Position")->value() == 30);

    CHECK(live.setValue("Current", 1.25));
    for (int i = 0; i < 40; i++) { step(i); sleepMs(5); }
    CHECK(std::fabs(setCurrent - 1.25f) < 1e-6);
    CHECK(live.setValue("Current", 0.5));
    for (int i = 0; i < 40; i++) { step(i); sleepMs(5); }

    // ---- Sweep: Servo 0..100 step 50 (outer) x Current 0..2 step 1 (inner) ----
    printf("\n== Sweep\n");
    SweepPanel::Axis servoAxis{"Servo Position", 0, 100, 50, 0.15f};
    SweepPanel::Axis currentAxis{"Current", 0, 2, 1, 0};
    sweep.addAxis(servoAxis);
    sweep.addAxis(currentAxis);
    sweep.setDwell(0.1f);
    sweep.setSnake(true);
    sweep.setRestoreWhenDone(true);
    sweep.setAutoRecord(true, (tmp / "sweeptest").string());

    std::vector<std::pair<int, float>> seen;   // device values each time they change
    std::vector<double> changeTimes;
    auto record = [&]() {
        if (seen.empty() || seen.back().first != servo || seen.back().second != setCurrent) {
            seen.emplace_back(servo, setCurrent);
            changeTimes.push_back(Util::now());
        }
    };

    double t0 = Util::now();
    CHECK(sweep.startSweep());
    CHECK(sweep.pointCount() == 9);
    std::string csvPath = store.recordingPath();
    for (int i = 0; i < 2000 && sweep.state() != SweepPanel::State::Idle; i++) {
        step(i);
        record();
        sleepMs(2);
    }
    double elapsed = Util::now() - t0;
    for (int i = 0; i < 40; i++) { step(i); record(); sleepMs(5); }   // let the restore arrive

    std::vector<std::pair<int, float>> expected = {
            {0, 0}, {0, 1}, {0, 2}, {50, 2}, {50, 1}, {50, 0}, {100, 0}, {100, 1}, {100, 2}, {30, 0.5f}};
    printf("     device saw:");
    for (auto &p: seen) printf(" (%d, %.1f)", p.first, p.second);
    printf("\n");
    // the very first entry is the pre-sweep state (30, 0.5); servo and current may
    // also land in separate loops, so compare the settled points only
    std::vector<std::pair<int, float>> settled;
    for (auto &p: expected) {
        for (auto &s: seen) {
            if (s == p) { settled.push_back(p); break; }
        }
    }
    CHECK(settled.size() == expected.size());
    CHECK(seen.back() == std::make_pair(30, 0.5f));   // restored afterwards
    // 9 points x 0.1 s hold + 3 servo changes x 0.15 s settle = 1.35 s
    printf("     sweep took %.2f s (expected about 1.35 s)\n", elapsed);
    CHECK(elapsed > 1.25 && elapsed < 1.7);
    CHECK(sweep.statusMessage().find("complete") != std::string::npos);

    // ---- CSV written during the sweep ----
    printf("\n== Sweep CSV\n");
    CHECK(!store.isRecording());   // the sweep closed its own file
    std::ifstream f(csvPath);
    std::string line;
    std::getline(f, line);
    printf("     %s\n     header: %s\n", csvPath.c_str(), line.c_str());
    auto header = splitCsv(line);
    auto col = [&](const std::string &name) {
        for (size_t i = 0; i < header.size(); i++) if (header[i] == name) return (int) i;
        return -1;
    };
    int cPoint = col("sweep_point"), cServo = col("sweep Servo Position"), cCur = col("sweep Current");
    int cDevServo = col("Servo Position");
    CHECK(cPoint >= 0 && cServo >= 0 && cCur >= 0 && cDevServo >= 0);
    size_t rows = 0, consistent = 0, maxPoint = 0;
    while (std::getline(f, line)) {
        auto cells = splitCsv(line);
        if ((int) cells.size() <= std::max({cPoint, cServo, cCur})) continue;
        if (cells[cPoint].empty()) continue;
        rows++;
        maxPoint = std::max(maxPoint, (size_t) atoi(cells[cPoint].c_str()));
        // device-reported servo matches the setpoint except right after a change
        if (atof(cells[cServo].c_str()) == atof(cells[cDevServo].c_str())) consistent++;
    }
    printf("     %zu sweep rows, %zu match the setpoint, last point %zu\n", rows, consistent, maxPoint);
    CHECK(rows > 50);
    CHECK(maxPoint == 8);
    CHECK(consistent > rows * 8 / 10);

    // ---- Pause / resume / stop / detach ----
    printf("\n== Pause, stop, detach\n");
    sweep.setAutoRecord(false);
    CHECK(sweep.startSweep());
    for (int i = 0; i < 5; i++) { step(i); sleepMs(5); }
    sweep.pauseSweep();
    size_t pointAtPause = sweep.currentPoint();
    for (int i = 0; i < 100; i++) { step(i); sleepMs(5); }   // 0.5 s: would pass several points
    CHECK(sweep.currentPoint() == pointAtPause);
    sweep.resumeSweep();
    sweep.skipPoint();
    step(0);
    CHECK(sweep.currentPoint() == pointAtPause + 1);
    sweep.stopSweep();
    CHECK(sweep.state() == SweepPanel::State::Idle);
    CHECK(sweep.startSweep());
    sweep.stop();   // what ControlPanel does on detach
    CHECK(sweep.state() == SweepPanel::State::Idle);
    CHECK(sweep.statusMessage().find("detached") != std::string::npos);
    CHECK(!sweep.startSweep());   // not connected any more

    serial.stop();
    ImGui::DestroyContext();
    printf("\n%s (%d failure%s)\n", failures ? "FAILED" : "ALL PASSED", failures, failures == 1 ? "" : "s");
    return failures ? 1 : 0;
}
