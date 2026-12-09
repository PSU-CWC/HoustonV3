#include "SweepPanel.h"
#include "../Util.h"
#include <cmath>
#include <ctime>
#include <filesystem>
#include <functional>

namespace fs = std::filesystem;

namespace {
    std::string formatDuration(double seconds) {
        if (seconds < 0) seconds = 0;
        long s = (long) std::lround(seconds);
        char buf[32];
        if (s >= 3600) std::snprintf(buf, sizeof(buf), "%ld:%02ld:%02ld", s / 3600, (s / 60) % 60, s % 60);
        else std::snprintf(buf, sizeof(buf), "%ld:%02ld", s / 60, s % 60);
        return buf;
    }

    std::string formatValue(double v, bool integer) {
        char buf[32];
        std::snprintf(buf, sizeof(buf), integer ? "%.0f" : "%.3f", v);
        return buf;
    }

    bool isIntegerType(uint8_t type) { return type == TYPE_INT32 || type == TYPE_UINT32; }
}

// ---------------------------------------------------------------------------
// Sweep logic
// ---------------------------------------------------------------------------

std::vector<double> SweepPanel::axisValues(const Axis &axis, bool integer) {
    std::vector<double> out;
    double start = axis.start, end = axis.end;
    double step = std::fabs((double) axis.step);
    if (integer) {
        start = std::round(start);
        end = std::round(end);
        step = std::max(1.0, std::round(step));
    }
    if (!(step > 0.0) || !std::isfinite(start) || !std::isfinite(end)) return out;
    double span = std::fabs(end - start);
    double dir = end >= start ? 1.0 : -1.0;
    size_t n = (size_t) std::floor(span / step + 1e-9) + 1;
    if (n > kMaxPoints) n = kMaxPoints;
    for (size_t i = 0; i < n; i++) {
        double v = start + dir * step * (double) i;
        out.push_back(integer ? std::round(v) : v);
    }
    // Always finish exactly on the end value (e.g. 0-2 step 0.3 ends ...1.8, 2.0)
    if (std::fabs(out.back() - end) > step * 1e-6 && out.size() < kMaxPoints) out.push_back(end);
    return out;
}

std::string SweepPanel::validate() const {
    if (!connected) return "Attach a device first.";
    if (axes.empty()) return "Add at least one variable.";
    double total = 1.0;
    for (size_t i = 0; i < axes.size(); i++) {
        const Axis &a = axes[i];
        const LiveDataPanel::LiveVar *v = live->find(a.label);
        if (a.label.empty()) return "Choose a variable for row " + std::to_string(i + 1) + ".";
        if (v == nullptr) return "'" + a.label + "' is not reported by the device (press Refresh in Live Data).";
        if (!v->isNumeric()) return "'" + a.label + "' is not a number.";
        if (!(a.step > 0.0f)) return "Step for '" + a.label + "' must be greater than 0.";
        for (size_t j = 0; j < i; j++) {
            if (axes[j].label == a.label) return "'" + a.label + "' is in the list twice.";
        }
        total *= (double) axisValues(a, isIntegerType(v->meta.valueType)).size();
    }
    if (total > (double) kMaxPoints) {
        return "Too many points (" + std::to_string((long long) total) + "); the limit is " +
               std::to_string(kMaxPoints) + ".";
    }
    return {};
}

bool SweepPanel::buildPoints(std::string &error) {
    error = validate();
    if (!error.empty()) return false;

    std::vector<std::vector<double>> values;
    for (const Axis &a: axes) {
        values.push_back(axisValues(a, isIntegerType(live->find(a.label)->meta.valueType)));
    }

    points.clear();
    std::vector<double> cur(axes.size());
    std::vector<bool> forward(axes.size(), true);
    // Nested loops, first axis outermost. With snake on, each inner axis reverses
    // direction on every pass so it never jumps from its end back to its start.
    std::function<void(size_t)> walk = [&](size_t k) {
        const auto &v = values[k];
        for (size_t j = 0; j < v.size(); j++) {
            cur[k] = v[forward[k] ? j : v.size() - 1 - j];
            if (k + 1 == axes.size()) points.push_back(cur);
            else walk(k + 1);
        }
        if (snake) forward[k] = !forward[k];
    };
    walk(0);
    return !points.empty();
}

double SweepPanel::waitAfter(size_t index) const {
    double settle = 0.0;
    for (size_t k = 0; k < axes.size() && index < points.size(); k++) {
        bool changed = index == 0 || points[index][k] != points[index - 1][k];
        if (changed) settle = std::max(settle, (double) axes[k].settle);
    }
    return std::max((double) kMinDwell, (double) dwell) + settle;
}

double SweepPanel::remainingSeconds(double now) const {
    if (points.empty()) return 0.0;
    double t = runState == State::Paused ? pausedRemaining : std::max(0.0, nextChange - now);
    for (size_t i = current + 1; i < points.size(); i++) t += waitAfter(i);
    return t;
}

void SweepPanel::applyPoint(size_t index) {
    const auto &p = points[index];
    for (size_t k = 0; k < runLabels.size(); k++) {
        bool changed = index == 0 || p[k] != points[index - 1][k];
        if (changed && !live->setValue(runLabels[k], p[k])) {
            finish("'" + runLabels[k] + "' disappeared from the device.", true);
            return;
        }
    }
    store->setSweepPoint((int64_t) index, p);
}

bool SweepPanel::startSweep() {
    if (runState != State::Idle) return false;
    std::string error;
    if (!buildPoints(error)) {
        message = error.empty() ? "Nothing to sweep." : error;
        messageIsError = true;
        return false;
    }

    runLabels.clear();
    originals.clear();
    for (const Axis &a: axes) {
        runLabels.push_back(a.label);
        originals.push_back(live->find(a.label)->value());
    }
    store->setSweepColumns(runLabels);

    recordingStartedHere = false;
    if (autoRecord) {
        // New file named after the sweep so its header includes the setpoint columns.
        char stamp[32];
        std::time_t t = std::time(nullptr);
        std::strftime(stamp, sizeof(stamp), "_%Y%m%d_%H%M%S.csv", std::localtime(&t));
        fs::path p = std::string(recordName[0] ? recordName : "sweep") + stamp;
        if (!p.has_parent_path()) {
            const char *home = getenv("HOME");
#ifdef _WIN32
            if (!home) home = getenv("USERPROFILE");
#endif
            std::error_code ec;
            if (home && fs::is_directory(fs::path(home) / "Desktop", ec)) p = fs::path(home) / "Desktop" / p;
        }
        if (store->isRecording()) store->stopRecording();
        std::string err;
        if (!store->startRecording(p.string(), err)) {
            message = err;
            messageIsError = true;
            store->clearSweepPoint();
            return false;
        }
        recordingStartedHere = true;
    }

    runState = State::Running;
    current = 0;
    message = recordingStartedHere ? "Recording to " + store->recordingPath() : "";
    messageIsError = false;
    applyPoint(0);
    if (runState == State::Running) nextChange = Util::now() + waitAfter(0);
    return runState == State::Running;
}

void SweepPanel::tick() {
    if (runState != State::Running) return;
    double now = Util::now();
    if (now < nextChange) return;
    if (current + 1 >= points.size()) {
        finish("Sweep complete: " + std::to_string(points.size()) + " points.", false);
        return;
    }
    current++;
    applyPoint(current);
    // Schedule from the planned time, not from now, so frame jitter does not add up.
    nextChange = std::max(now, nextChange) + waitAfter(current);
    if (nextChange < now) nextChange = now + waitAfter(current);
}

void SweepPanel::pauseSweep() {
    if (runState != State::Running) return;
    pausedRemaining = std::max(0.0, nextChange - Util::now());
    runState = State::Paused;
}

void SweepPanel::resumeSweep() {
    if (runState != State::Paused) return;
    nextChange = Util::now() + pausedRemaining;
    runState = State::Running;
}

void SweepPanel::skipPoint() {
    if (runState == State::Running) nextChange = Util::now();
    else if (runState == State::Paused) pausedRemaining = 0.0;
}

void SweepPanel::stopSweep(const std::string &reason) {
    if (runState == State::Idle) return;
    finish(reason, false);
}

void SweepPanel::finish(const std::string &reason, bool isError) {
    if (runState == State::Idle) return;
    runState = State::Idle;
    if (restoreWhenDone && connected) {
        for (size_t k = 0; k < runLabels.size() && k < originals.size(); k++) {
            live->setValue(runLabels[k], originals[k]);
        }
    }
    store->clearSweepPoint();
    if (recordingStartedHere) {
        store->stopRecording();
        recordingStartedHere = false;
    }
    message = reason;
    messageIsError = isError;
}

void SweepPanel::start() {
    connected = true;
}

void SweepPanel::stop() {
    connected = false;   // set first: no point sending the restore values to a closed port
    if (runState != State::Idle) finish("Sweep aborted: device detached.", true);
}

// ---------------------------------------------------------------------------
// UI
// ---------------------------------------------------------------------------

void SweepPanel::renderAxes(bool running) {
    const float field = ImGui::GetFontSize() * 4.5f;
    int removeIndex = -1, moveUp = -1, moveDown = -1;

    for (size_t i = 0; i < axes.size(); i++) {
        Axis &a = axes[i];
        const LiveDataPanel::LiveVar *v = live->find(a.label);
        bool integer = v && isIntegerType(v->meta.valueType);
        ImGui::PushID((int) i);
        ImGui::BeginChild("axis", ImVec2(0, 0), ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY);

        ImGui::AlignTextToFramePadding();
        ImGui::TextDisabled(i == 0 ? "%zu. outer" : (i + 1 == axes.size() ? "%zu. inner" : "%zu."), i + 1);
        ImGui::SameLine();
        ImGui::BeginDisabled(running);
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 9);
        if (ImGui::BeginCombo("##var", a.label.empty() ? "(choose)" : a.label.c_str())) {
            for (auto &pair: live->variables()) {
                const auto &lv = pair.second;
                if (!lv.isNumeric()) continue;
                if (ImGui::Selectable(lv.meta.label, a.label == lv.meta.label)) {
                    a.label = lv.meta.label;
                    // sensible defaults from the Live Data slider range
                    if (isIntegerType(lv.meta.valueType)) {
                        a.start = (float) lv.minI;
                        a.end = (float) lv.maxI;
                        a.step = std::max(1.0f, std::round((a.end - a.start) / 10.0f));
                    } else {
                        a.start = lv.minF;
                        a.end = lv.maxF;
                        a.step = (a.end - a.start) / 10.0f;
                    }
                }
            }
            ImGui::EndCombo();
        }
        ImGui::SameLine();
        if (ImGui::ArrowButton("##up", ImGuiDir_Up)) moveUp = (int) i;
        ImGui::SameLine();
        if (ImGui::ArrowButton("##down", ImGuiDir_Down)) moveDown = (int) i;
        ImGui::SameLine();
        if (ImGui::SmallButton("Remove")) removeIndex = (int) i;

        const char *fmt = integer ? "%.0f" : "%.3f";
        // Fit Start / End / Step on one line at any panel width
        const ImGuiStyle &st = ImGui::GetStyle();
        float labels = ImGui::CalcTextSize("StartEndStep").x + st.ItemInnerSpacing.x * 3 + st.ItemSpacing.x * 2;
        float rangeField = std::max(ImGui::GetFontSize() * 2.5f,
                                    std::min(field, (ImGui::GetContentRegionAvail().x - labels) / 3.0f));
        ImGui::SetNextItemWidth(rangeField);
        ImGui::InputFloat("Start", &a.start, 0, 0, fmt);
        ImGui::SameLine();
        ImGui::SetNextItemWidth(rangeField);
        ImGui::InputFloat("End", &a.end, 0, 0, fmt);
        ImGui::SameLine();
        ImGui::SetNextItemWidth(rangeField);
        ImGui::InputFloat("Step", &a.step, 0, 0, fmt);
        if (a.step < 0.0f) a.step = -a.step;
        ImGui::EndDisabled();

        // Settle time stays editable while the sweep runs.
        ImGui::SetNextItemWidth(field);
        ImGui::DragFloat("Settle (s)", &a.settle, 0.05f, 0.0f, 3600.0f, "%.2f");
        if (a.settle < 0.0f) a.settle = 0.0f;
        ImGui::SetItemTooltip("Extra wait after %s changes, on top of the hold time.",
                              a.label.empty() ? "this variable" : a.label.c_str());
        if (v) {
            ImGui::SameLine();
            ImGui::TextDisabled("%zu values", axisValues(a, integer).size());
        }

        ImGui::EndChild();
        ImGui::PopID();
    }

    if (!running) {
        if (removeIndex >= 0) axes.erase(axes.begin() + removeIndex);
        else if (moveUp > 0) std::swap(axes[moveUp], axes[moveUp - 1]);
        else if (moveDown >= 0 && moveDown + 1 < (int) axes.size()) std::swap(axes[moveDown], axes[moveDown + 1]);

        if (ImGui::Button("+ Add variable")) {
            Axis a;
            // first numeric variable not already in the list
            for (auto &pair: live->variables()) {
                const auto &lv = pair.second;
                if (!lv.isNumeric()) continue;
                bool used = false;
                for (auto &x: axes) used |= x.label == lv.meta.label;
                if (used) continue;
                a.label = lv.meta.label;
                if (isIntegerType(lv.meta.valueType)) {
                    a.start = (float) lv.minI;
                    a.end = (float) lv.maxI;
                    a.step = std::max(1.0f, std::round((a.end - a.start) / 10.0f));
                } else {
                    a.start = lv.minF;
                    a.end = lv.maxF;
                    a.step = (a.end - a.start) / 10.0f;
                }
                break;
            }
            axes.push_back(a);
        }
    }
}

void SweepPanel::renderRun() {
    double now = Util::now();
    float progress = points.empty() ? 0.0f : (float) (current + 1) / (float) points.size();
    char overlay[64];
    std::snprintf(overlay, sizeof(overlay), "Point %zu / %zu", current + 1, points.size());
    ImGui::ProgressBar(progress, ImVec2(-FLT_MIN, 0), overlay);

    if (now - etaCacheTime > 0.25) {
        etaSeconds = remainingSeconds(now);
        etaCacheTime = now;
    }
    double toNext = runState == State::Paused ? pausedRemaining : std::max(0.0, nextChange - now);
    ImGui::Text("Next change in %.1f s   Remaining %s%s", toNext, formatDuration(etaSeconds).c_str(),
                runState == State::Paused ? "   (paused)" : "");

    if (current < points.size()) {
        for (size_t k = 0; k < runLabels.size(); k++) {
            const auto *v = live->find(runLabels[k]);
            bool integer = v && isIntegerType(v->meta.valueType);
            ImGui::BulletText("%s = %s", runLabels[k].c_str(), formatValue(points[current][k], integer).c_str());
        }
    }

    if (runState == State::Running) {
        if (ImGui::Button("Pause")) pauseSweep();
    } else {
        if (ImGui::Button("Resume")) resumeSweep();
    }
    ImGui::SameLine();
    if (ImGui::Button("Next point")) skipPoint();
    ImGui::SameLine();
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.8f, 0.1f, 0.1f, 1.0f));
    if (ImGui::Button("Stop")) stopSweep();
    ImGui::PopStyleColor();
}

void SweepPanel::render() {
    if (!ImGui::Begin("Sweep")) {
        ImGui::End();
        return;
    }
    bool running = runState != State::Idle;

    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 6);
    if (ImGui::DragFloat("Hold time per point (s)", &dwell, 0.05f, kMinDwell, 3600.0f, "%.2f")) {
        dwell = std::max(kMinDwell, dwell);
    }
    ImGui::SetItemTooltip("Time between changes. Can be changed while the sweep runs.");

    ImGui::BeginDisabled(running);
    ImGui::Checkbox("Snake order", &snake);
    ImGui::SetItemTooltip("Inner variables run back and forth instead of jumping\n"
                          "from their end back to their start on every outer step.");
    ImGui::SameLine();
    ImGui::Checkbox("Restore values after", &restoreWhenDone);
    ImGui::SetItemTooltip("Put every swept variable back to its starting value when the sweep ends or is stopped.");
    ImGui::Checkbox("Record new CSV", &autoRecord);
    ImGui::SetItemTooltip("Start a new CSV (on the Desktop) for this sweep, with columns for the\n"
                          "sweep point and every setpoint. Without this, an already running\n"
                          "recording still gets a sweep_point column.");
    if (autoRecord) {
        ImGui::SameLine();
        ImGui::SetNextItemWidth(-FLT_MIN);
        ImGui::InputText("##name", recordName, sizeof(recordName));
    }
    ImGui::EndDisabled();
    ImGui::Separator();

    renderAxes(running);
    ImGui::Separator();

    if (running) {
        renderRun();
    } else {
        std::string problem = validate();
        if (problem.empty()) {
            // Rebuild the preview only when something that affects it changed.
            std::string key = std::to_string(snake) + "|" + std::to_string(dwell);
            for (auto &a: axes) {
                key += "|" + a.label + "," + std::to_string(a.start) + "," + std::to_string(a.end) + "," +
                       std::to_string(a.step) + "," + std::to_string(a.settle);
            }
            if (key != previewKey) {
                std::string err;
                buildPoints(err);
                previewTotal = 0.0;
                for (size_t i = 0; i < points.size(); i++) previewTotal += waitAfter(i);
                previewKey = key;
            }
            ImGui::Text("%zu points, about %s", points.size(), formatDuration(previewTotal).c_str());
        } else {
            ImGui::TextDisabled("%s", problem.c_str());
        }
        ImGui::BeginDisabled(!problem.empty());
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.1f, 0.6f, 0.1f, 1.0f));
        if (ImGui::Button("Start Sweep")) startSweep();
        ImGui::PopStyleColor();
        ImGui::EndDisabled();
    }

    if (!message.empty()) {
        ImGui::PushTextWrapPos(0.0f);
        if (messageIsError) ImGui::TextColored(ImVec4(1.0f, 0.4f, 0.4f, 1.0f), "%s", message.c_str());
        else ImGui::TextDisabled("%s", message.c_str());
        ImGui::PopTextWrapPos();
    }
    ImGui::End();
}
