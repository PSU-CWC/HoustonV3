#include "TelemetryPanel.h"
#include "../Setting.h"
#include "../Util.h"
#include "ImuPanel.h"
#include "LiveDataPanel.h"
#include <filesystem>

namespace fs = std::filesystem;

namespace {
    struct PlotRange {
        const HistoryBuffer *buffer;
        size_t first;
    };

    ImPlotPoint HistoryGetter(int idx, void *data) {
        auto *r = static_cast<PlotRange *>(data);
        size_t i = r->first + (size_t) idx;
        return ImPlotPoint(r->buffer->x(i), r->buffer->y(i));
    }
}

void TelemetryPanel::start() {
    view.clear();
    prevCounts.clear();
    lastRefresh = -1.0;
    csvError.clear();
}

void TelemetryPanel::stop() {
    // Keep the last values and plots visible after detaching, but close the file.
    stopRecording();
}

void TelemetryPanel::stopRecording() {
    bool was = store->isRecording();
    store->stopRecording();
    if (was && imu) imu->stopRecording();  // after the CSV is closed: writes <csv>_merged.csv
}

TelemetryPanel::~TelemetryPanel() {
    store->stopRecording();
}

void TelemetryPanel::render() {
    // Refresh the table only at the chosen display rate.
    if (liveData) {
        std::map<std::string, double> live;
        for (const auto &[id, v]: liveData->variables()) {
            if (!v.isNumeric() && v.meta.valueType != TYPE_BOOL) continue;
            std::string label(v.meta.label, strnlen(v.meta.label, sizeof(v.meta.label)));
            live[label] = v.meta.valueType == TYPE_FLOAT ? v.deviceF : v.meta.valueType == TYPE_BOOL ? v.deviceB : v.deviceI;
        }
        store->setLiveValues(live);
    }

    double now = Util::now();
    double period = 1.0 / std::max(0.5f, Setting::displayRateHz);
    if (lastRefresh < 0.0 || now - lastRefresh >= period) {
        view = store->snapshot(prevCounts, prevSnapshotTime);
        lastRefresh = now;
    }

    if (ImGui::Begin("Telemetry")) {
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 10);
        ImGui::SliderFloat("Display rate", &Setting::displayRateHz, 1.0f, 60.0f, "%.0f Hz",
                           ImGuiSliderFlags_Logarithmic);
        ImGui::SetItemTooltip("How often this table and the Mimic refresh.\n"
                              "Plots and the CSV file always get every sample.");
        renderRecording();
        ImGui::Separator();
        renderTable();
    }
    ImGui::End();

    if (ImGui::Begin("Digital Plots")) {
        graphData();
    }
    ImGui::End();
}

void TelemetryPanel::renderTable() {
    if (view.empty()) {
        ImGui::TextDisabled("No telemetry yet.");
        return;
    }
    ImGuiTableFlags flags = ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_Resizable |
                            ImGuiTableFlags_ScrollY | ImGuiTableFlags_SizingStretchProp;
    if (ImGui::BeginTable("TelemetryTable", 3, flags)) {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("Name", ImGuiTableColumnFlags_WidthStretch, 2.0f);
        ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthStretch, 1.5f);
        ImGui::TableSetupColumn("Rate", ImGuiTableColumnFlags_WidthStretch, 0.8f);
        ImGui::TableHeadersRow();
        for (const auto &v: view) {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(v.key.c_str());
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(v.display.c_str());
            ImGui::TableNextColumn();
            ImGui::TextDisabled("%.0f Hz", v.rateHz);
        }
        ImGui::EndTable();
    }
}

void TelemetryPanel::renderRecording() {
    bool recording = store->isRecording();

    ImGui::BeginDisabled(recording);
    ImGui::SetNextItemWidth(-ImGui::GetFontSize() * 6);
    ImGui::InputText("CSV file", csvFileBuffer, IM_ARRAYSIZE(csvFileBuffer));
    ImGui::EndDisabled();

    if (recording) {
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.8f, 0.1f, 0.1f, 1.0f));
        if (ImGui::Button("Stop Saving File")) {
            stopRecording();
        }
        ImGui::PopStyleColor();
        ImGui::SameLine();
        ImGui::TextColored(ImVec4(0, 1, 0, 1), "REC %llu rows", (unsigned long long) store->recordedRows());
        ImGui::SetItemTooltip("%s", store->recordingPath().c_str());
        size_t missing = store->recordingMissingKeys();
        if (missing > 0) {
            ImGui::TextColored(ImVec4(1.0f, 0.8f, 0.2f, 1.0f),
                               "%zu new channel(s) not in this file; restart saving to include them", missing);
        }
    } else {
        if (ImGui::Button("Start Saving File")) {
            std::string filename = csvFileBuffer;
            if (filename.empty()) filename = "telemetry_data.csv";
            fs::path p(filename);
            // Default to the Desktop when no folder is given
            if (!p.has_parent_path()) {
                const char *homeDir = getenv("HOME");
#ifdef _WIN32
                if (!homeDir) homeDir = getenv("USERPROFILE");
#endif
                if (homeDir) {
                    fs::path desktop = fs::path(homeDir) / "Desktop";
                    std::error_code ec;
                    if (fs::is_directory(desktop, ec)) p = desktop / p;
                }
            }
            if (p.extension().empty()) p += ".csv";
            csvError.clear();
            if (store->startRecording(p.string(), csvError)) {
                std::snprintf(csvFileBuffer, sizeof(csvFileBuffer), "%s", p.string().c_str());
                if (imu) imu->startRecording(p.string());
            }
        }
        ImGui::SameLine();
        ImGui::TextDisabled("Saves every sample at the full rate");
        if (!csvError.empty()) {
            ImGui::TextColored(ImVec4(1.0f, 0.4f, 0.4f, 1.0f), "%s", csvError.c_str());
        }
    }
}

void TelemetryPanel::graphData() {
    std::vector<std::string> keys = store->numericKeys();
    // shortcut: plots the latest IMU sample once per GUI frame, the IMU files keep all 200 Hz
    if (imu && !paused) {
        for (const auto &[name, value]: imu->latestValues()) imuHistory[name].add(store->now(), value);
    }
    for (const auto &kv: imuHistory) keys.push_back(kv.first);
    if (keys.empty()) {
        ImGui::TextDisabled("Plots appear once numeric telemetry arrives.");
        return;
    }

    // Channel checkboxes, wrapped to the window width
    float right = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
    for (size_t i = 0; i < keys.size(); i++) {
        ImGui::Checkbox(keys[i].c_str(), &showMap[keys[i]]);
        if (i + 1 < keys.size()) {
            float nextWidth = ImGui::CalcTextSize(keys[i + 1].c_str()).x + ImGui::GetFrameHeight() * 2.0f;
            if (ImGui::GetItemRectMax().x + nextWidth < right) ImGui::SameLine();
        }
    }

    if (ImGui::Checkbox("Pause", &paused) && paused) {
        pausedAt = store->now();
    }
    ImGui::SameLine();
    ImGui::Checkbox("Auto-fit Y", &autoFitY);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(-FLT_MIN);
    ImGui::SliderFloat("##History", &history, 1.0f, 60.0f, "History %.1f s");

    bool anyShown = false;
    for (const auto &k: keys) anyShown |= showMap[k];
    if (!anyShown) ImGui::TextDisabled("Tick channels above to plot them.");

    double tNow = paused ? pausedAt : store->now();
    ImPlotAxisFlags yFlags = autoFitY ? ImPlotAxisFlags_AutoFit : ImPlotAxisFlags_None;
    if (ImPlot::BeginPlot("##Digital", ImVec2(-1, -1))) {
        ImPlot::SetupAxes("Time (s)", "Value", ImPlotAxisFlags_None, yFlags);
        ImPlot::SetupAxisLimits(ImAxis_X1, tNow - history, tNow, paused ? ImGuiCond_Once : ImGuiCond_Always);
        if (!autoFitY) ImPlot::SetupAxisLimits(ImAxis_Y1, 0, 100, ImGuiCond_Once);

        double tMin = tNow - history - 1.0;
        store->withChannels([&](std::map<std::string, TelemetryChannel> &channels) {
            for (const auto &k: keys) {
                if (!showMap[k]) continue;
                auto it = channels.find(k);
                auto imuIt = imuHistory.find(k);
                if (it == channels.end() && imuIt == imuHistory.end()) continue;
                const HistoryBuffer &buf = it != channels.end() ? it->second.history : imuIt->second;
                if (buf.size() == 0) continue;
                // Only hand ImPlot the points inside the visible window
                PlotRange range{&buf, buf.lowerBound(tMin)};
                if (range.first > 0) range.first--;
                int count = (int) (buf.size() - range.first);
                ImPlot::PlotLineG(k.c_str(), HistoryGetter, &range, count);
            }
        });
        ImPlot::EndPlot();
    }
}
