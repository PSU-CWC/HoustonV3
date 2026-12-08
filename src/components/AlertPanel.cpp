#include "AlertPanel.h"
#include "../consumer/TypedConsumer.h"
#include <ctime>

static const size_t kMaxAlerts = 5000;

static std::string clockTime() {
    std::time_t t = std::time(nullptr);
    char buf[16];
    std::strftime(buf, sizeof(buf), "%H:%M:%S", std::localtime(&t));
    return buf;
}

AlertPanel::~AlertPanel() = default;

void AlertPanel::start() {
}

void AlertPanel::render() {
    DataConsumer *consumer = dispatcher->getHandler(ID_Alert);
    if (consumer) {
        auto *alertConsumer = static_cast<TypedConsumer<std::string> *>(consumer);
        backlog = alertConsumer->isFillingUpTooFast() || alertConsumer->droppedCount() > 0;
        std::string now = clockTime();
        while (auto data = alertConsumer->pop()) {
            alerts.push_back({now, std::move(*data)});
        }
        if (alerts.size() > kMaxAlerts) {
            alerts.erase(alerts.begin(), alerts.begin() + (long) (alerts.size() - kMaxAlerts));
        }
    }

    if (ImGui::Begin("Alerts")) {
        if (ImGui::Button("Clear")) {
            alerts.clear();
        }
        ImGui::SameLine();
        ImGui::Checkbox("Auto-scroll", &autoScroll);
        if (backlog) {
            ImGui::SameLine();
            ImGui::TextColored(ImVec4(1.0f, 0.8f, 0.2f, 1.0f), "Alerts arriving faster than shown");
        }
        ImGui::Separator();
        if (ImGui::BeginChild("AlertScroll", ImVec2(0, 0), ImGuiChildFlags_None,
                              ImGuiWindowFlags_HorizontalScrollbar)) {
            ImGuiListClipper clipper;
            clipper.Begin((int) alerts.size());
            while (clipper.Step()) {
                for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; i++) {
                    ImGui::TextDisabled("%s", alerts[i].time.c_str());
                    ImGui::SameLine();
                    ImGui::TextUnformatted(alerts[i].text.c_str());
                }
            }
            if (autoScroll && ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - 1.0f) {
                ImGui::SetScrollHereY(1.0f);
            }
        }
        ImGui::EndChild();
    }
    ImGui::End();
}

void AlertPanel::stop() {
}
