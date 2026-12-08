#include "ControlPanel.h"
#include "../Util.h"
#include "../Setting.h"
#include "../producer/SerialProducer.h"

static const int kBaudRates[] = {115200, 230400, 460800, 921600, 1000000, 2000000};

void ControlPanel::start() {
}

void ControlPanel::attach() {
    if (availablePorts.empty()) return;
    auto *serial = new SerialProducer(dispatcher);
    serial->setPort(availablePorts[selectedPortIndex]);
    serial->setBaudRate((unsigned int) Setting::baudRate);

    dispatcher->stats.reset();
    dispatcher->clearTxData();
    store->reset();
    if (!serial->start()) {
        statusMessage = serial->lastError();
        statusIsError = true;
        delete serial;
        return;
    }
    dataProducer = serial;
    isEnable = true;
    statusMessage.clear();
    statusIsError = false;
    lastStatsTime = Util::now();
    lastBytes = lastPackets = lastRows = lastErrors = 0;
    for (auto &component: *pVector) {
        component->start();
    }
}

void ControlPanel::detach(const std::string &reason, bool isError) {
    // Stop the serial thread first so nothing writes into the panels while they reset.
    if (dataProducer) {
        dataProducer->stop();
        delete dataProducer;
        dataProducer = nullptr;
    }
    for (auto &component: *pVector) {
        if (component != this) component->stop();
    }
    isEnable = false;
    statusMessage = reason;
    statusIsError = isError;
}

void ControlPanel::pump() {
    if (dataProducer != nullptr) {
        if (dataProducer->status) {
            dataProducer->produce(dispatcher);
            dataProducer->send_data(dispatcher);
        } else if (isEnable) {
            detach("Connection lost: " + dataProducer->lastError(), true);
        }
    }
}

void ControlPanel::render() {
    // Pump outgoing packets every frame, even when this window is a hidden tab.
    pump();

    // Rescan ports every 2 s while detached (it used to rescan every frame when none were found).
    double now = Util::now();
    if (!isEnable && now - lastPortScan > 2.0) {
        std::string current = availablePorts.empty() ? "" : availablePorts[selectedPortIndex];
        availablePorts = Util::getAvailablePorts();
        lastPortScan = now;
        selectedPortIndex = 0;
        for (int i = 0; i < (int) availablePorts.size(); i++) {
            if (availablePorts[i] == current) selectedPortIndex = i;
        }
    }

    if (!ImGui::Begin("Control Panel")) {
        ImGui::End();
        return;
    }

    ImGui::BeginDisabled(isEnable);
    if (ImGui::Button("Refresh Ports")) {
        lastPortScan = -10.0;
    }
    if (!availablePorts.empty()) {
        ImGui::SameLine();
        ImGui::SetNextItemWidth(-FLT_MIN);
        if (ImGui::BeginCombo("##Port", availablePorts[selectedPortIndex].c_str())) {
            for (int i = 0; i < (int) availablePorts.size(); ++i) {
                const bool isSelected = (selectedPortIndex == i);
                if (ImGui::Selectable(availablePorts[i].c_str(), isSelected)) {
                    selectedPortIndex = i;
                }
                if (isSelected) ImGui::SetItemDefaultFocus();
            }
            ImGui::EndCombo();
        }
    } else {
        ImGui::TextColored(ImVec4(1.0f, 0.4f, 0.4f, 1.0f), "No serial ports detected.");
    }

    char baudLabel[32];
    std::snprintf(baudLabel, sizeof(baudLabel), "%d", Setting::baudRate);
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 8);
    if (ImGui::BeginCombo("Baud", baudLabel)) {
        for (int b: kBaudRates) {
            std::snprintf(baudLabel, sizeof(baudLabel), "%d", b);
            if (ImGui::Selectable(baudLabel, b == Setting::baudRate)) Setting::baudRate = b;
        }
        ImGui::EndCombo();
    }
    ImGui::SetItemTooltip("Must match the baud rate in the firmware's uart_config.\n"
                          "WEC 2025-2026 firmware uses 115200.");
    ImGui::EndDisabled();

    ImGui::Separator();

    if (isEnable) {
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.8f, 0.1f, 0.1f, 1.0f));
        if (ImGui::Button("Detach Device")) {
            detach("Detached.", false);
        }
        ImGui::PopStyleColor();
        ImGui::SameLine();
        ImGui::TextColored(ImVec4(0, 1, 0, 1), "Connected");
    } else {
        ImGui::BeginDisabled(availablePorts.empty());
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.1f, 0.6f, 0.1f, 1.0f));
        if (ImGui::Button("Attach Device")) {
            attach();
        }
        ImGui::PopStyleColor();
        ImGui::EndDisabled();
    }
    if (!statusMessage.empty()) {
        ImGui::PushTextWrapPos(0.0f);
        if (statusIsError) {
            ImGui::TextColored(ImVec4(1.0f, 0.4f, 0.4f, 1.0f), "%s", statusMessage.c_str());
        } else {
            ImGui::TextDisabled("%s", statusMessage.c_str());
        }
        ImGui::PopTextWrapPos();
    }

    if (isEnable) {
        renderStats();
    }

    ImGui::Separator();
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 8);
    ImGui::SliderFloat("Text size", &Setting::uiScaleUser, 0.5f, 2.5f, "%.2fx");
    if (ImGui::Button("Reset Layout")) {
        Setting::resetLayout = true;
    }
    ImGui::SameLine();
    ImGui::TextDisabled("%.0f FPS", ImGui::GetIO().Framerate);

    ImGui::End();
}

void ControlPanel::renderStats() {
    LinkStats &s = dispatcher->stats;
    double now = Util::now();
    double dt = now - lastStatsTime;
    if (dt >= 1.0) {
        uint64_t bytes = s.bytesRx, packets = s.packetsOk, rows = store->rowCount(), errors = s.errors();
        bytesPerSec = (double) (bytes - lastBytes) / dt;
        packetsPerSec = (double) (packets - lastPackets) / dt;
        rowsPerSec = (double) (rows - lastRows) / dt;
        errorsRising = errors > lastErrors;
        lastBytes = bytes;
        lastPackets = packets;
        lastRows = rows;
        lastErrors = errors;
        lastStatsTime = now;
    }

    double capacity = Setting::baudRate / 10.0;   // 8N1 = 10 bits per byte
    double load = capacity > 0 ? bytesPerSec / capacity : 0.0;

    ImGui::Text("RX %.1f kB/s  (%.0f%% of link)", bytesPerSec / 1000.0, load * 100.0);
    ImGui::Text("%.0f packets/s, %.0f telemetry rows/s", packetsPerSec, rowsPerSec);
    if (load > 0.9) {
        ImGui::TextColored(ImVec4(1.0f, 0.8f, 0.2f, 1.0f), "Link is saturated: raise the baud rate");
        ImGui::SetItemTooltip("At this load the firmware's uart_write_bytes() blocks and slows its control loop.");
    }

    uint64_t errors = s.errors();
    ImVec4 col = errorsRising ? ImVec4(1.0f, 0.4f, 0.4f, 1.0f) : ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled);
    ImGui::TextColored(col, "Bad frames: %llu", (unsigned long long) errors);
    ImGui::SetItemTooltip("COBS: %llu (often ESP_LOG text in the stream)\nHeader: %llu\nPayload CRC: %llu\n"
                          "Oversize: %llu\nUnknown packet type: %llu",
                          (unsigned long long) s.cobsErrors.load(), (unsigned long long) s.headerErrors.load(),
                          (unsigned long long) s.payloadErrors.load(), (unsigned long long) s.oversizeFrames.load(),
                          (unsigned long long) s.unknownPackets.load());
}

void ControlPanel::stop() {
}

ControlPanel::~ControlPanel() {
    if (dataProducer) {
        dataProducer->stop();
        delete dataProducer;
    }
}
