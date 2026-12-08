#include "MimicPanel.h"
#include "../Setting.h"
#include "../Util.h"
#include <cmath>

namespace {
    constexpr double kPi = 3.14159265358979323846;
    constexpr double kStaleSeconds = 2.0;   // treat a channel as offline after this long without data

    float clamp01(double v) { return (float) std::min(1.0, std::max(0.0, v)); }

    float fract(double v) { return (float) (v - std::floor(v)); }

    ImU32 mix(ImVec4 a, ImVec4 b, float t, float alpha = 1.0f) {
        return ImGui::ColorConvertFloat4ToU32(ImVec4(a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t,
                                                     a.z + (b.z - a.z) * t, alpha));
    }

    // red -> yellow -> green
    ImU32 chargeColor(float frac, float alpha = 1.0f) {
        const ImVec4 red(0.86f, 0.24f, 0.22f, 1), yellow(0.95f, 0.78f, 0.20f, 1), green(0.25f, 0.78f, 0.35f, 1);
        return frac < 0.5f ? mix(red, yellow, frac * 2.0f, alpha) : mix(yellow, green, (frac - 0.5f) * 2.0f, alpha);
    }

    ImVec2 add(ImVec2 a, ImVec2 b) { return {a.x + b.x, a.y + b.y}; }

    // Text with a size relative to the current font, centred on x when centre is true.
    void drawText(ImDrawList *dl, ImVec2 pos, float size, ImU32 col, const char *text, bool centre = false) {
        ImFont *font = ImGui::GetFont();
        if (centre) {
            ImVec2 ts = font->CalcTextSizeA(size, FLT_MAX, 0.0f, text);
            pos.x -= ts.x * 0.5f;
        }
        dl->AddText(font, size, pos, col, text);
    }

    // Does `key` (lower case) contain `part`?
    bool has(const std::string &key, const char *part) { return key.find(part) != std::string::npos; }
}

void MimicPanel::start() {
    energyWh = 0.0;
    lastRefresh = -1.0;
    haveRpm = havePower = haveWind = false;
}

void MimicPanel::stop() {
}

void MimicPanel::autoDetect(const std::vector<std::string> &keys) {
    auto pick = [&](auto score) {
        std::string best;
        int bestScore = 0;
        for (const auto &k: keys) {
            int s = score(Util::toLower(k));
            if (s > bestScore) {
                bestScore = s;
                best = k;
            }
        }
        return best;
    };
    if (rpmAuto) {
        rpmKey = pick([](const std::string &k) {
            if (k == "rpm") return 3;
            if (has(k, "rpm") && !has(k, "raw") && !has(k, "reject") && !has(k, "alpha")) return 2;
            return has(k, "rpm") ? 1 : 0;
        });
    }
    if (powerAuto) {
        powerKey = pick([](const std::string &k) {
            if (k == "load power" || k == "power") return 3;
            if (has(k, "power") && !has(k, "set") && !has(k, "mode")) return 2;
            return 0;
        });
    }
    if (windAuto) {
        windKey = pick([](const std::string &k) {
            if (k == "wind speed" || k == "wind") return 3;
            return has(k, "wind") ? 2 : 0;
        });
    }
}

void MimicPanel::channelCombo(const char *label, std::string &key, bool &isAuto, const std::vector<std::string> &keys) {
    std::string preview = isAuto ? "Auto (" + (key.empty() ? std::string("none") + ")" : key + ")")
                                 : (key.empty() ? std::string("(none)") : key);
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 12);
    if (ImGui::BeginCombo(label, preview.c_str())) {
        if (ImGui::Selectable("Auto-detect", isAuto)) isAuto = true;
        if (ImGui::Selectable("(none)", !isAuto && key.empty())) {
            isAuto = false;
            key.clear();
        }
        for (const auto &k: keys) {
            if (ImGui::Selectable(k.c_str(), !isAuto && key == k)) {
                isAuto = false;
                key = k;
            }
        }
        ImGui::EndCombo();
    }
}

void MimicPanel::render() {
    std::vector<std::string> keys = store->numericKeys();
    autoDetect(keys);

    double now = Util::now();
    float dt = std::min(0.1f, std::max(0.0f, ImGui::GetIO().DeltaTime));

    auto read = [&](const std::string &key, double &value) {
        double age = 0.0;
        return !key.empty() && store->latest(key, value, age) && age < kStaleSeconds;
    };

    // Numbers refresh at the display rate chosen in the Telemetry panel.
    double period = 1.0 / std::max(0.5f, Setting::displayRateHz);
    if (lastRefresh < 0.0 || now - lastRefresh >= period) {
        double v = 0.0;
        haveRpm = read(rpmKey, v);
        shownRpm = haveRpm ? v : 0.0;
        haveWind = read(windKey, v);
        shownWind = haveWind ? v : 0.0;
        havePower = read(powerKey, v);
        shownPower = havePower ? v : 0.0;
        lastRefresh = now;
    }

    // Energy uses the newest power value every frame, not the throttled one.
    double livePower = 0.0;
    if (read(powerKey, livePower) && livePower > 0.0) {
        energyWh += livePower * dt / 3600.0;
    }

    // Ease the animation toward the shown values so steps in the data look smooth.
    double k = 1.0 - std::exp(-dt * 6.0);
    smoothRpm += (shownRpm - smoothRpm) * k;
    smoothPower += (shownPower - smoothPower) * k;
    smoothWind += (shownWind - smoothWind) * k;

    if (!ImGui::Begin("Turbine Mimic")) {
        ImGui::End();
        return;
    }

    if (ImGui::CollapsingHeader("Mimic settings")) {
        channelCombo("RPM channel", rpmKey, rpmAuto, keys);
        channelCombo("Power channel", powerKey, powerAuto, keys);
        channelCombo("Wind channel", windKey, windAuto, keys);
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 12);
        ImGui::DragFloat("Full battery at (W)", &maxPower, 0.5f, 1.0f, 10000.0f, "%.1f W");
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 12);
        ImGui::DragFloat("Full wind gauge at", &maxWind, 0.1f, 1.0f, 100.0f, "%.1f m/s");
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 12);
        ImGui::SliderFloat("Rotor animation", &animSpeed, 0.01f, 1.0f, "%.2fx real", ImGuiSliderFlags_Logarithmic);
        ImGui::SetItemTooltip("At full speed a fast rotor strobes on screen, so it is slowed down for display.");
        if (ImGui::Button("Reset energy")) energyWh = 0.0;
        ImGui::Separator();
    }

    ImVec2 avail = ImGui::GetContentRegionAvail();
    if (avail.x > 60.0f && avail.y > 60.0f) {
        ImVec2 p0 = ImGui::GetCursorScreenPos();
        ImGui::InvisibleButton("##mimic", avail);
        ImDrawList *dl = ImGui::GetWindowDrawList();
        dl->PushClipRect(p0, add(p0, avail), true);
        drawScene(dl, p0, avail, dt);
        dl->PopClipRect();
    }
    ImGui::End();
}

void MimicPanel::drawScene(ImDrawList *dl, ImVec2 p0, ImVec2 size, float dt) {
    const float W = size.x, H = size.y;
    const float S = std::min(W, H);
    const float textSmall = std::max(ImGui::GetFontSize(), S * 0.035f);
    const float textBig = std::max(ImGui::GetFontSize() * 1.3f, S * 0.07f);
    const ImU32 white = IM_COL32(240, 244, 248, 255);
    const ImU32 dim = IM_COL32(170, 180, 190, 200);
    char buf[64];

    // Sky and ground
    dl->AddRectFilledMultiColor(p0, add(p0, size), IM_COL32(28, 52, 84, 255), IM_COL32(28, 52, 84, 255),
                                IM_COL32(70, 110, 150, 255), IM_COL32(70, 110, 150, 255));
    const float groundY = p0.y + H * 0.88f;
    dl->AddRectFilled(ImVec2(p0.x, groundY), add(p0, size), IM_COL32(48, 92, 52, 255));

    // Turbine geometry: left 62% of the canvas
    const float sceneW = W * 0.62f;
    const float L = std::min(H * 0.28f, sceneW * 0.42f);   // blade length
    const float cx = p0.x + sceneW * 0.5f;
    const float hubY = p0.y + L + H * 0.07f;
    const ImVec2 hub(cx, hubY);

    // Wind streaks, behind everything else
    float windFrac = clamp01(smoothWind / maxWind);
    windPhase += dt * (0.12 + windFrac * 1.1);
    if (haveWind && smoothWind > 0.05) {
        int streaks = 4 + (int) (windFrac * 12.0f);
        float thick = std::max(1.0f, H * 0.004f);
        for (int i = 0; i < streaks; i++) {
            float y = p0.y + H * (0.06f + 0.76f * fract(i * 0.618034));
            float speedMul = 0.7f + 0.6f * fract(i * 0.371);
            float x = p0.x + W * (fract(windPhase * speedMul + i * 0.29) * 1.3f - 0.15f);
            float len = W * (0.04f + 0.12f * windFrac);
            int alpha = (int) (255 * (0.18f + 0.45f * windFrac));
            dl->AddLine(ImVec2(x - len, y), ImVec2(x, y), IM_COL32(255, 255, 255, alpha), thick);
        }
    }

    // Tower and nacelle
    const float towerTop = L * 0.06f, towerBottom = L * 0.15f;
    ImVec2 tower[4] = {ImVec2(cx - towerTop * 0.5f, hubY), ImVec2(cx + towerTop * 0.5f, hubY),
                       ImVec2(cx + towerBottom * 0.5f, groundY), ImVec2(cx - towerBottom * 0.5f, groundY)};
    dl->AddConvexPolyFilled(tower, 4, IM_COL32(205, 210, 216, 255));
    dl->AddRectFilled(ImVec2(cx - L * 0.11f, hubY - L * 0.065f), ImVec2(cx + L * 0.17f, hubY + L * 0.065f),
                      IM_COL32(175, 182, 190, 255), L * 0.04f);

    // Rotor
    double omega = smoothRpm * animSpeed * 2.0 * kPi / 60.0;   // rad/s
    rotorAngle = std::fmod(rotorAngle + omega * dt, 2.0 * kPi);
    double stepPerFrame = std::fabs(omega * dt);
    if (stepPerFrame > 0.3) {
        int alpha = (int) std::min(70.0, 20.0 + stepPerFrame * 40.0);
        dl->AddCircleFilled(hub, L, IM_COL32(235, 240, 245, alpha), 64);   // motion blur disc
    }
    // Blade outline in (along, across) units of L, root to tip and back
    static const ImVec2 bladeShape[] = {
            {0.06f, -0.035f}, {0.25f, -0.075f}, {0.65f, -0.045f}, {1.00f, -0.012f},
            {1.00f, 0.010f}, {0.65f, 0.022f}, {0.25f, 0.035f}, {0.06f, 0.035f}};
    const int n = IM_ARRAYSIZE(bladeShape);
    for (int b = 0; b < 3; b++) {
        double a = rotorAngle + b * 2.0 * kPi / 3.0 - kPi / 2.0;
        ImVec2 dir((float) std::cos(a), (float) std::sin(a));
        ImVec2 perp(-dir.y, dir.x);
        ImVec2 pts[n];
        for (int i = 0; i < n; i++) {
            float r = bladeShape[i].x * L, w = bladeShape[i].y * L;
            pts[i] = ImVec2(hub.x + dir.x * r + perp.x * w, hub.y + dir.y * r + perp.y * w);
        }
        dl->AddConcavePolyFilled(pts, n, IM_COL32(245, 247, 250, 255));
        dl->AddPolyline(pts, n, IM_COL32(120, 130, 140, 255), ImDrawFlags_Closed, std::max(1.0f, L * 0.008f));
    }
    dl->AddCircleFilled(hub, L * 0.085f, IM_COL32(225, 229, 234, 255), 32);
    dl->AddCircle(hub, L * 0.085f, IM_COL32(120, 130, 140, 255), 32, std::max(1.0f, L * 0.008f));

    // Battery: right side of the canvas
    const float bH = std::min(H * 0.50f, (groundY - p0.y) * 0.62f);
    const float bW = std::min(W * 0.20f, bH * 0.55f);
    const float bcx = p0.x + W * 0.81f;
    const ImVec2 b0(bcx - bW * 0.5f, groundY - H * 0.05f - bH);
    const ImVec2 b1(bcx + bW * 0.5f, groundY - H * 0.05f);
    const float wall = std::max(2.0f, bW * 0.06f);
    const float powerFrac = havePower ? clamp01(smoothPower / maxPower) : 0.0f;

    // Cable from the tower base to the battery, with dots flowing at a speed set by power
    ImVec2 cable[3] = {ImVec2(cx + towerBottom * 0.5f, groundY - H * 0.02f), ImVec2(bcx, groundY - H * 0.02f),
                       ImVec2(bcx, b1.y)};
    float cableThick = std::max(2.0f, H * 0.008f);
    dl->AddPolyline(cable, 3, IM_COL32(40, 40, 40, 255), ImDrawFlags_None, cableThick);
    if (havePower && smoothPower > 0.0) {
        flowPhase += dt * (0.15 + 1.5 * powerFrac);
        float seg1 = cable[1].x - cable[0].x, seg2 = cable[1].y - cable[2].y, total = seg1 + seg2;
        for (int i = 0; i < 10; i++) {
            float d = fract(i / 10.0 + flowPhase) * total;
            ImVec2 p = d < seg1 ? ImVec2(cable[0].x + d, cable[0].y) : ImVec2(bcx, cable[1].y - (d - seg1));
            dl->AddCircleFilled(p, cableThick * 0.9f, IM_COL32(255, 214, 64, 255), 12);
        }
    }

    // Battery shell, terminal and charge
    dl->AddRectFilled(ImVec2(bcx - bW * 0.18f, b0.y - bH * 0.06f), ImVec2(bcx + bW * 0.18f, b0.y + wall),
                      IM_COL32(200, 205, 210, 255), wall * 0.5f);
    dl->AddRectFilled(b0, b1, IM_COL32(25, 30, 36, 230), wall);
    ImVec2 in0(b0.x + wall * 1.5f, b0.y + wall * 1.5f), in1(b1.x - wall * 1.5f, b1.y - wall * 1.5f);
    float fillTop = in1.y - (in1.y - in0.y) * powerFrac;
    if (powerFrac > 0.0f) {
        dl->AddRectFilled(ImVec2(in0.x, fillTop), in1, chargeColor(powerFrac), wall * 0.5f);
        // Shimmer moving up while charging
        chargePhase += dt * (0.3 + powerFrac);
        float fillH = in1.y - fillTop;
        float bandH = std::max(2.0f, fillH * 0.18f);
        float bandY = in1.y - fract(chargePhase) * (fillH + bandH);
        dl->PushClipRect(ImVec2(in0.x, fillTop), in1, true);
        dl->AddRectFilled(ImVec2(in0.x, bandY - bandH), ImVec2(in1.x, bandY), IM_COL32(255, 255, 255, 50));
        dl->PopClipRect();
    }
    dl->AddRect(b0, b1, IM_COL32(200, 205, 210, 255), wall, 0, wall);
    if (havePower && smoothPower > maxPower * 0.01) {
        // Lightning bolt
        float s = bW * 0.55f;
        ImVec2 c((b0.x + b1.x) * 0.5f, (b0.y + b1.y) * 0.5f);
        ImVec2 bolt[6] = {ImVec2(c.x + 0.10f * s, c.y - 0.50f * s), ImVec2(c.x - 0.28f * s, c.y + 0.08f * s),
                          ImVec2(c.x - 0.02f * s, c.y + 0.08f * s), ImVec2(c.x - 0.10f * s, c.y + 0.50f * s),
                          ImVec2(c.x + 0.28f * s, c.y - 0.08f * s), ImVec2(c.x + 0.02f * s, c.y - 0.08f * s)};
        dl->AddConcavePolyFilled(bolt, 6, IM_COL32(255, 255, 255, 220));
    }

    // Readouts
    float pad = S * 0.03f;
    float lineGap = textSmall * 0.1f;
    const float blockH = textSmall * 2.0f + textBig * 2.0f + textSmall * 0.6f + lineGap * 4.0f +
                         std::max(4.0f, textSmall * 0.35f);
    // bottom-left, below the rotor disc and left of the tower
    ImVec2 rp(p0.x + pad, std::max(p0.y + pad, groundY - pad - blockH));
    {
        // dark backing so the numbers stay readable when a blade passes behind them
        float gwPre = std::min(sceneW * 0.35f, S * 0.3f);
        float blockW = std::max(ImGui::GetFont()->CalcTextSizeA(textBig, FLT_MAX, 0.0f, "00000 RPM").x, gwPre);
        float m = pad * 0.5f;
        dl->AddRectFilled(ImVec2(rp.x - m, rp.y - m), ImVec2(rp.x + blockW + m, rp.y + blockH + m),
                          IM_COL32(10, 20, 35, 150), m);
    }

    drawText(dl, rp, textSmall, dim, "ROTOR");
    rp.y += textSmall + lineGap;
    if (haveRpm) std::snprintf(buf, sizeof(buf), "%.0f RPM", shownRpm);
    else std::snprintf(buf, sizeof(buf), "-- RPM");
    drawText(dl, rp, textBig, haveRpm ? white : dim, buf);
    rp.y += textBig + textSmall * 0.6f;

    drawText(dl, rp, textSmall, dim, "WIND");
    rp.y += textSmall + lineGap;
    if (haveWind) std::snprintf(buf, sizeof(buf), "%.1f m/s", shownWind);
    else std::snprintf(buf, sizeof(buf), "-- m/s");
    drawText(dl, rp, textBig, haveWind ? white : dim, buf);
    rp.y += textBig + lineGap * 2.0f;
    // wind gauge bar
    float gw = std::min(sceneW * 0.35f, S * 0.3f), gh = std::max(4.0f, textSmall * 0.35f);
    dl->AddRectFilled(rp, ImVec2(rp.x + gw, rp.y + gh), IM_COL32(255, 255, 255, 40), gh * 0.5f);
    if (haveWind) {
        dl->AddRectFilled(rp, ImVec2(rp.x + gw * windFrac, rp.y + gh), IM_COL32(140, 200, 255, 230), gh * 0.5f);
    }

    // Power and energy above the battery
    float ty = b0.y - bH * 0.06f - textBig - textSmall * 2.2f;
    drawText(dl, ImVec2(bcx, ty), textSmall, dim, "POWER", true);
    if (havePower) std::snprintf(buf, sizeof(buf), "%.1f W", shownPower);
    else std::snprintf(buf, sizeof(buf), "-- W");
    drawText(dl, ImVec2(bcx, ty + textSmall + lineGap), textBig, havePower ? white : dim, buf, true);
    std::snprintf(buf, sizeof(buf), "%.0f%%", powerFrac * 100.0f);
    drawText(dl, ImVec2(bcx, in0.y + wall), textSmall, white, buf, true);
    std::snprintf(buf, sizeof(buf), "Energy %.3f Wh", energyWh);
    drawText(dl, ImVec2(p0.x + pad, groundY + (H - (groundY - p0.y)) * 0.5f - textSmall * 0.5f),
             textSmall, white, buf);
}
