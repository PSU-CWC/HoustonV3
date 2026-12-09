#include "LiveDataPanel.h"
#include "../consumer/TypedConsumer.h"
#include "../Util.h"
#include <cmath>

static const double kRequestRetrySeconds = 1.0;
static const int kMaxRequestAttempts = 15;
static const double kSliderSendPeriod = 0.05;   // at most 20 modify packets/s while dragging

static float niceCeil(float v) {
    if (v <= 0.0f) return 1.0f;
    float p = std::pow(10.0f, std::floor(std::log10(v)));
    for (float m: {1.0f, 2.0f, 5.0f, 10.0f}) {
        if (m * p >= v) return m * p;
    }
    return 10.0f * p;
}

LiveDataPanel::~LiveDataPanel() = default;

const LiveDataPanel::LiveVar *LiveDataPanel::find(const std::string &label) const {
    for (auto &pair: vars) {
        if (label == pair.second.meta.label) return &pair.second;
    }
    return nullptr;
}

bool LiveDataPanel::setValue(const std::string &label, double value) {
    for (auto &pair: vars) {
        LiveVar &v = pair.second;
        if (label != v.meta.label) continue;
        switch (v.meta.valueType) {
            case TYPE_FLOAT:
                v.f = (float) value;
                break;
            case TYPE_BOOL:
                v.b = value != 0.0;
                break;
            case TYPE_UINT32:
                v.i = (int32_t) std::max(0.0, std::round(value));
                break;
            default:
                v.i = (int32_t) std::round(value);
                break;
        }
        v.dirty = false;
        sendModifyPacket(v);
        v.lastSend = Util::now();
        return true;
    }
    return false;
}

void LiveDataPanel::start() {
    vars.clear();
    awaitingList = true;
    requestAttempts = 0;
    lastRequest = -100.0;
}

void LiveDataPanel::stop() {
    awaitingList = false;
}

void LiveDataPanel::requestList() {
    DashboardPacketHeader_t header;
    craftDashboardHeaderPacket(&header, ID_Request_LiveData, 0, 0, 0);
    DashboardPacketTail_t tail;
    tail.payloadChecksum = crc32(nullptr, 0, 0);
    std::vector<uint8_t> buffer(sizeof(DashboardPacketHeader_t) + sizeof(DashboardPacketTail_t));
    std::memcpy(buffer.data(), &header, sizeof(DashboardPacketHeader_t));
    std::memcpy(buffer.data() + sizeof(DashboardPacketHeader_t), &tail, sizeof(DashboardPacketTail_t));
    dispatcher->sendData(std::move(buffer));
    requestAttempts++;
    lastRequest = Util::now();
}

void LiveDataPanel::sendModifyPacket(const LiveVar &v) {
    LiveDataPacket_t payload;
    std::memset(&payload, 0, sizeof(payload));
    payload.packetID = v.meta.packetID;
    std::memcpy(payload.label, v.meta.label, sizeof(payload.label));
    payload.valueType = v.meta.valueType;
    switch (v.meta.valueType) {
        case TYPE_FLOAT:
            payload.floatValue = v.f;
            break;
        case TYPE_BOOL:
            payload.boolValue = v.b;
            break;
        case TYPE_UINT32:
            payload.uint32Value = (uint32_t) std::max<int32_t>(0, v.i);
            break;
        default:
            payload.int32Value = v.i;
            break;
    }

    // The firmware expects the LiveDataPacket_t in the key field, value size 0.
    DashboardPacketHeader_t header;
    craftDashboardHeaderPacket(&header, ID_Modify, v.meta.valueType, sizeof(LiveDataPacket_t), 0);
    DashboardPacketTail_t tail;
    tail.payloadChecksum = crc32(reinterpret_cast<const char *>(&payload), sizeof(LiveDataPacket_t), 0);

    std::vector<uint8_t> buffer(sizeof(header) + sizeof(payload) + sizeof(tail));
    std::memcpy(buffer.data(), &header, sizeof(header));
    std::memcpy(buffer.data() + sizeof(header), &payload, sizeof(payload));
    std::memcpy(buffer.data() + sizeof(header) + sizeof(payload), &tail, sizeof(tail));
    dispatcher->sendData(std::move(buffer));
}

void LiveDataPanel::applyDevicePacket(const LiveDataPacket_t &packet) {
    bool isNew = vars.find(packet.packetID) == vars.end();
    LiveVar &v = vars[packet.packetID];
    v.meta = packet;
    v.deviceF = packet.floatValue;
    v.deviceB = packet.boolValue;
    v.deviceI = packet.valueType == TYPE_UINT32 ? (int32_t) packet.uint32Value : packet.int32Value;

    // Don't overwrite a value the user is in the middle of changing.
    if (isNew || (!v.dirty && !v.active)) {
        v.f = v.deviceF;
        v.i = v.deviceI;
        v.b = v.deviceB;
    }
    if (isNew) {
        // Default slider range from the starting value; editable in the Range popup.
        float af = std::fabs(v.deviceF);
        v.maxF = niceCeil(std::max(1.0f, af * 2.0f));
        v.minF = v.deviceF < 0.0f ? -v.maxF : 0.0f;
        int32_t ai = std::abs(v.deviceI);
        v.maxI = (int32_t) niceCeil((float) std::max(100, ai * 2));
        v.minI = v.deviceI < 0 ? -v.maxI : 0;
    }
}

void LiveDataPanel::render() {
    DataConsumer *consumer = dispatcher->getHandler(ID_Response_LiveData);
    if (consumer) {
        auto *liveDataConsumer = static_cast<TypedConsumer<std::vector<LiveDataPacket_t>> *>(consumer);
        while (auto list = liveDataConsumer->pop()) {
            awaitingList = false;
            for (auto &packet: *list) {
                applyDevicePacket(packet);
            }
        }
    }

    if (awaitingList && requestAttempts < kMaxRequestAttempts &&
        Util::now() - lastRequest >= kRequestRetrySeconds) {
        requestList();
    }

    if (!ImGui::Begin("Live Data")) {
        ImGui::End();
        return;
    }

    if (vars.empty()) {
        if (awaitingList && requestAttempts < kMaxRequestAttempts) {
            ImGui::TextDisabled("Requesting live variables from the device... (%d)", requestAttempts);
        } else {
            ImGui::TextDisabled("No live variables registered.");
            ImGui::TextDisabled("Check the connection and press Refresh.");
        }
    } else {
        ImGuiTableFlags flags = ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH |
                                ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_ScrollY;
        float footer = ImGui::GetFrameHeightWithSpacing() * 1.5f;
        if (ImGui::BeginTable("LiveVars", 3, flags, ImVec2(0, -footer))) {
            float nameWidth = 0.0f;
            for (auto &pair: vars) nameWidth = std::max(nameWidth, ImGui::CalcTextSize(pair.second.meta.label).x);
            ImGui::TableSetupColumn("Name", ImGuiTableColumnFlags_WidthFixed, nameWidth);
            ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthStretch);
            ImGui::TableSetupColumn("Mode", ImGuiTableColumnFlags_WidthFixed);
            for (auto &pair: vars) {
                ImGui::PushID(pair.first);
                renderVar(pair.second);
                ImGui::PopID();
            }
            ImGui::EndTable();
        }
    }

    if (ImGui::Button("Refresh List")) {
        awaitingList = true;
        requestAttempts = 0;
        requestList();
    }
    ImGui::SameLine();
    ImGui::Checkbox("Send while dragging", &sliderSendWhileDragging);
    ImGui::SetItemTooltip("On: sliders update the device live (max 20/s).\nOff: sliders send when released.");

    ImGui::End();
}

void LiveDataPanel::renderVar(LiveVar &v) {
    ImGui::TableNextRow();
    ImGui::TableNextColumn();
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(v.meta.label);

    ImGui::TableNextColumn();
    const uint8_t type = v.meta.valueType;
    const bool isFloat = type == TYPE_FLOAT;
    const bool isBool = type == TYPE_BOOL;
    bool send = false;
    double now = Util::now();

    if (isBool) {
        if (ImGui::Checkbox("##v", &v.b)) send = true;
        ImGui::SameLine();
        ImGui::TextDisabled(v.b ? "on" : "off");
    } else if (v.useSlider) {
        ImGui::SetNextItemWidth(-FLT_MIN);
        bool changed = isFloat
                       ? ImGui::SliderFloat("##v", &v.f, v.minF, v.maxF, "%.3f")
                       : ImGui::SliderInt("##v", &v.i, v.minI, v.maxI);
        v.active = ImGui::IsItemActive();
        if (changed) v.dirty = true;
        if (ImGui::IsItemDeactivatedAfterEdit()) {
            send = true;     // always send the final value on release
        } else if (changed && sliderSendWhileDragging && now - v.lastSend >= kSliderSendPeriod) {
            send = true;
        }
        ImGui::SetItemTooltip("Ctrl+click to type a value");
    } else {
        float applyWidth = ImGui::CalcTextSize("Apply").x + ImGui::GetStyle().FramePadding.x * 2.0f;
        ImGui::SetNextItemWidth(-(applyWidth + ImGui::GetStyle().ItemSpacing.x));
        bool enter = isFloat
                     ? ImGui::InputFloat("##v", &v.f, 0.0f, 0.0f, "%.3f", ImGuiInputTextFlags_EnterReturnsTrue)
                     : ImGui::InputInt("##v", &v.i, 0, 0, ImGuiInputTextFlags_EnterReturnsTrue);
        v.active = ImGui::IsItemActive();
        if (ImGui::IsItemEdited()) v.dirty = true;
        if (enter) send = true;
        ImGui::SameLine();
        ImGui::BeginDisabled(!v.dirty);
        if (ImGui::Button("Apply")) send = true;
        ImGui::EndDisabled();
    }

    // Show the device value when the edit has not been applied yet
    if (v.dirty && !isBool && !v.active) {
        if (isFloat) ImGui::TextDisabled("device: %.3f", v.deviceF);
        else ImGui::TextDisabled("device: %d", v.deviceI);
    }

    if (send) {
        sendModifyPacket(v);
        v.lastSend = now;
        v.dirty = v.active;   // stays dirty until the drag ends
    }

    ImGui::TableNextColumn();
    if (!isBool) {
        if (ImGui::SmallButton(v.useSlider ? "Slider" : "Type")) {
            v.useSlider = !v.useSlider;
        }
        ImGui::SetItemTooltip("Switch between typing a value and a slider");
        if (v.useSlider) {
            ImGui::SameLine();
            if (ImGui::SmallButton("Range")) ImGui::OpenPopup("range");
            if (ImGui::BeginPopup("range")) {
                ImGui::SetNextItemWidth(ImGui::GetFontSize() * 10);
                if (isFloat) {
                    ImGui::InputFloat("Min", &v.minF, 0, 0, "%.3f");
                    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 10);
                    ImGui::InputFloat("Max", &v.maxF, 0, 0, "%.3f");
                    if (v.maxF <= v.minF) v.maxF = v.minF + 1.0f;
                } else {
                    ImGui::InputInt("Min", &v.minI);
                    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 10);
                    ImGui::InputInt("Max", &v.maxI);
                    if (v.maxI <= v.minI) v.maxI = v.minI + 1;
                }
                ImGui::EndPopup();
            }
        }
    }
}
