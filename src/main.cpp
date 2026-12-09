#include "pch.h"

#include <string>
#include <csignal>
#include <algorithm>
#include <cmath>
#ifdef _WIN32
#include <windows.h>    // MessageBoxA for startup errors
#endif
#include "GLFW/glfw3.h" // Will drag system OpenGL headers
#include "imgui_internal.h" // DockBuilder API

#include "Setting.h"
#include "components/Component.h"
#include "components/ControlPanel.h"
#include "components/TelemetryPanel.h"
#include "components/AlertPanel.h"
#include "components/LiveDataPanel.h"
#include "components/MimicPanel.h"
#include "components/SweepPanel.h"
#include "components/ImuPanel.h"
#include "telemetry/TelemetryStore.h"
#include "consumer/TelemetryConsumer.h"
#include "consumer/AlertConsumer.h"
#include "consumer/LiveDataConsumer.h"

#define GL_SILENCE_DEPRECATION
#if defined(IMGUI_IMPL_OPENGL_ES2)
#include <GLES2/gl2.h>
#endif

// [Win32] Our example includes a copy of glfw3.lib pre-compiled with VS2010 to maximize ease of testing and compatibility with old VS compilers.
// To link with VS2010-era libraries, VS2015+ requires linking with legacy_stdio_definitions.lib, which we do using this pragma.
#if defined(_MSC_VER) && (_MSC_VER >= 1900) && !defined(IMGUI_DISABLE_WIN32_FUNCTIONS)
#pragma comment(lib, "legacy_stdio_definitions")
#endif

static std::string g_lastGlfwError;

static void glfw_error_callback(int error, const char *description) {
    fprintf(stderr, "GLFW Error %d: %s\n", error, description);
    g_lastGlfwError = description ? description : "";
}

// The Windows build has no console, so a startup failure (typically no OpenGL 3.0 driver,
// e.g. over Remote Desktop or in a VM without 3D acceleration) would otherwise exit silently.
static int startupFailed(const char *what) {
    std::string msg = std::string(what);
    if (!g_lastGlfwError.empty()) msg += "\n\n" + g_lastGlfwError;
    msg += "\n\nHouston needs a graphics driver with OpenGL 3.0 or newer. "
           "Update the graphics driver, or run Houston on the PC itself rather than over Remote Desktop.";
    fprintf(stderr, "%s\n", msg.c_str());
#ifdef _WIN32
    MessageBoxA(nullptr, msg.c_str(), "Houston could not start", MB_OK | MB_ICONERROR);
#endif
    return 1;
}

// Default arrangement of the panels:
//   +---------------+-------------------------+----------------+
//   | Control Panel |                         |  Turbine Mimic |
//   |---------------|      Digital Plots      |                |
//   |               |                         |----------------|
//   |  Live Data /  |-------------------------|     Alerts     |
//   |  Sweep (tabs) |                         |                |
//   |               |        Telemetry        |                |
//   +---------------+-------------------------+----------------+
static void buildDefaultLayout(ImGuiID dockspaceId, ImVec2 size) {
    ImGui::DockBuilderRemoveNode(dockspaceId);
    ImGui::DockBuilderAddNode(dockspaceId, ImGuiDockNodeFlags_DockSpace);
    ImGui::DockBuilderSetNodeSize(dockspaceId, size);

    ImGuiID center = dockspaceId;
    ImGuiID left = ImGui::DockBuilderSplitNode(center, ImGuiDir_Left, 0.24f, nullptr, &center);
    ImGuiID right = ImGui::DockBuilderSplitNode(center, ImGuiDir_Right, 0.38f, nullptr, &center);
    ImGuiID leftTop = ImGui::DockBuilderSplitNode(left, ImGuiDir_Up, 0.40f, nullptr, &left);
    ImGuiID rightTop = ImGui::DockBuilderSplitNode(right, ImGuiDir_Up, 0.62f, nullptr, &right);
    ImGuiID centerBottom = ImGui::DockBuilderSplitNode(center, ImGuiDir_Down, 0.42f, nullptr, &center);

    ImGui::DockBuilderDockWindow("Control Panel", leftTop);
    ImGui::DockBuilderDockWindow("Live Data", left);
    ImGui::DockBuilderDockWindow("Sweep", left);   // tab next to Live Data
    ImGui::DockBuilderDockWindow("Digital Plots", center);
    ImGui::DockBuilderDockWindow("Telemetry", centerBottom);
    ImGui::DockBuilderDockWindow("Turbine Mimic", rightTop);
    ImGui::DockBuilderDockWindow("Alerts", right);
    ImGui::DockBuilderDockWindow("IMU (Bluetooth)", right);   // tab next to Alerts
    ImGui::DockBuilderFinish(dockspaceId);
}

// Scale text (and padding) with the window size, relative to a 1280x720 window,
// times the user's own multiplier from the Control Panel.
static void updateUiScale(GLFWwindow *window, const ImGuiStyle &baseStyle) {
    int w = 0, h = 0;
    glfwGetWindowSize(window, &w, &h);
    if (w <= 0 || h <= 0) return;   // minimised
    float autoScale = std::min((float) w / 1280.0f, (float) h / 720.0f);
    autoScale = std::clamp(autoScale, 0.7f, 3.0f);
    Setting::uiScaleAuto = autoScale;

    float scale = autoScale * Setting::uiScaleUser;
    static float applied = 0.0f;
    if (std::fabs(scale - applied) < 0.01f) return;
    applied = scale;

    ImGuiStyle &style = ImGui::GetStyle();
    style = baseStyle;
    style.ScaleAllSizes(scale);
    style.FontScaleMain = scale;
}

// Ctrl+C in Terminal ends the main loop like closing the window, so cleanup still releases the IMU sensors
static volatile std::sig_atomic_t quitRequested = 0;

int main(int, char **) {
    std::signal(SIGINT, [](int) { quitRequested = 1; });
    std::signal(SIGTERM, [](int) { quitRequested = 1; });
    TelemetryStore telemetryStore;
    std::vector<Component *> components;

    Dispatcher dispatcher;
    auto *telemetryConsumer = new TelemetryConsumer(&telemetryStore);
    dispatcher.registerHandler(ID_Alert, new AlertConsumer());
    dispatcher.registerHandler(ID_Telemetry, telemetryConsumer);         // v2 firmware
    dispatcher.registerHandler(ID_Telemetry_Batch, telemetryConsumer);   // v3 firmware
    dispatcher.registerHandler(ID_Response_LiveData, new LiveDataConsumer());

    // ControlPanel goes first: it pumps the serial port each frame.
    auto *controlPanel = new ControlPanel("Control Panel", &dispatcher, &components, &telemetryStore);
    components.push_back(controlPanel);
    auto *imuPanel = new ImuPanel("IMU", &dispatcher);
    auto *telemetryPanel = new TelemetryPanel("Telemetry Panel", &dispatcher, &telemetryStore);
    telemetryPanel->imu = imuPanel;
    components.push_back(telemetryPanel);
    components.push_back(new AlertPanel("Alert Panel", &dispatcher));
    auto *liveDataPanel = new LiveDataPanel("Live Data", &dispatcher);
    telemetryPanel->liveData = liveDataPanel;
    components.push_back(liveDataPanel);
    components.push_back(new SweepPanel("Sweep", &dispatcher, liveDataPanel, &telemetryStore));
    components.push_back(new MimicPanel("Turbine Mimic", &dispatcher, &telemetryStore));
    components.push_back(imuPanel);   // deleted at quit with the rest, which releases the sensors

    glfwSetErrorCallback(glfw_error_callback);
    if (!glfwInit())
        return startupFailed("Could not initialise the windowing system (GLFW).");
    // Decide GL+GLSL versions
#if defined(IMGUI_IMPL_OPENGL_ES2)
    const char* glsl_version = "#version 100";
    glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 2);
    glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 0);
    glfwWindowHint(GLFW_CLIENT_API, GLFW_OPENGL_ES_API);
#elif defined(__APPLE__)
    // GL 3.2 + GLSL 150
    const char* glsl_version = "#version 150";
    glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 3);
    glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 2);
    glfwWindowHint(GLFW_OPENGL_PROFILE, GLFW_OPENGL_CORE_PROFILE);  // 3.2+ only
    glfwWindowHint(GLFW_OPENGL_FORWARD_COMPAT, GL_TRUE);            // Required on Mac
#else
    // GL 3.0 + GLSL 130
    const char *glsl_version = "#version 130";
    glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 3);
    glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 0);
#endif

    GLFWwindow *window = glfwCreateWindow(1440, 860, "Houston", nullptr, nullptr);
    if (window == nullptr)
        return startupFailed("Could not open an OpenGL 3.0 window.");
    glfwMakeContextCurrent(window);
    glfwSwapInterval(1); // Enable vsync

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImPlot::CreateContext();
    ImGuiIO &io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableGamepad;
    io.ConfigFlags |= ImGuiConfigFlags_DockingEnable;
    io.ConfigFlags |= ImGuiConfigFlags_ViewportsEnable;

    ImGui::StyleColorsDark();
    ImGuiStyle &style = ImGui::GetStyle();
    if (io.ConfigFlags & ImGuiConfigFlags_ViewportsEnable) {
        style.WindowRounding = 0.0f;
        style.Colors[ImGuiCol_WindowBg].w = 1.0f;
    }
    style.FontSizeBase = 15.0f;
    const ImGuiStyle baseStyle = style;

    ImGui_ImplGlfw_InitForOpenGL(window, true);
    ImGui_ImplOpenGL3_Init(glsl_version);

    // Scalable embedded font: stays sharp at any text size.
    io.Fonts->AddFontDefaultVector();

    ImVec4 clear_color = ImVec4(0.10f, 0.11f, 0.13f, 1.00f);
    bool layoutChecked = false;

    while (!glfwWindowShouldClose(window) && !quitRequested) {
        glfwPollEvents();
        if (glfwGetWindowAttrib(window, GLFW_ICONIFIED) != 0) {
            // Minimised: the serial thread keeps logging; keep sweeps running and packets flowing.
            for (auto component: components) component->tick();
            controlPanel->pump();
            ImGui_ImplGlfw_Sleep(10);
            continue;
        }

        for (auto component: components) component->tick();
        updateUiScale(window, baseStyle);

        ImGui_ImplOpenGL3_NewFrame();
        ImGui_ImplGlfw_NewFrame();
        ImGui::NewFrame();

        // Full-window dockspace host
        const ImGuiViewport *viewport = ImGui::GetMainViewport();
        ImGui::SetNextWindowPos(viewport->WorkPos);
        ImGui::SetNextWindowSize(viewport->WorkSize);
        ImGui::SetNextWindowViewport(viewport->ID);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
        ImGuiWindowFlags window_flags = ImGuiWindowFlags_MenuBar | ImGuiWindowFlags_NoDocking |
                                        ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoCollapse |
                                        ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                                        ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoNavFocus;
        ImGui::Begin("DockSpace Demo", nullptr, window_flags);
        ImGui::PopStyleVar(3);

        if (ImGui::BeginMenuBar()) {
            if (ImGui::BeginMenu("View")) {
                if (ImGui::MenuItem("Reset Layout")) Setting::resetLayout = true;
                if (ImGui::MenuItem("Larger Text", "Ctrl +"))
                    Setting::uiScaleUser = std::min(2.5f, Setting::uiScaleUser + 0.1f);
                if (ImGui::MenuItem("Smaller Text", "Ctrl -"))
                    Setting::uiScaleUser = std::max(0.5f, Setting::uiScaleUser - 0.1f);
                if (ImGui::MenuItem("Default Text Size", "Ctrl 0")) Setting::uiScaleUser = 1.0f;
                ImGui::EndMenu();
            }
            ImGui::EndMenuBar();
        }
        if (io.KeyCtrl || io.KeySuper) {
            if (ImGui::IsKeyPressed(ImGuiKey_Equal) || ImGui::IsKeyPressed(ImGuiKey_KeypadAdd))
                Setting::uiScaleUser = std::min(2.5f, Setting::uiScaleUser + 0.1f);
            if (ImGui::IsKeyPressed(ImGuiKey_Minus) || ImGui::IsKeyPressed(ImGuiKey_KeypadSubtract))
                Setting::uiScaleUser = std::max(0.5f, Setting::uiScaleUser - 0.1f);
            if (ImGui::IsKeyPressed(ImGuiKey_0)) Setting::uiScaleUser = 1.0f;
        }

        ImGuiID dockspace_id = ImGui::GetID("MyDockSpace");
        if (!layoutChecked) {
            // First frame: use the default layout unless imgui.ini already has one.
            layoutChecked = true;
            ImGuiDockNode *node = ImGui::DockBuilderGetNode(dockspace_id);
            if (node == nullptr || node->IsLeafNode()) Setting::resetLayout = true;
        }
        if (Setting::resetLayout) {
            Setting::resetLayout = false;
            buildDefaultLayout(dockspace_id, viewport->WorkSize);
        }
        ImGui::DockSpace(dockspace_id, ImVec2(0.0f, 0.0f), ImGuiDockNodeFlags_None);

        for (auto component: components) {
            component->render();
        }
        ImGui::End();

        ImGui::Render();
        int display_w, display_h;
        glfwGetFramebufferSize(window, &display_w, &display_h);
        glViewport(0, 0, display_w, display_h);
        glClearColor(clear_color.x * clear_color.w, clear_color.y * clear_color.w, clear_color.z * clear_color.w,
                     clear_color.w);
        glClear(GL_COLOR_BUFFER_BIT);
        ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());

        if (io.ConfigFlags & ImGuiConfigFlags_ViewportsEnable) {
            GLFWwindow *backup_current_context = glfwGetCurrentContext();
            ImGui::UpdatePlatformWindows();
            ImGui::RenderPlatformWindowsDefault();
            glfwMakeContextCurrent(backup_current_context);
        }

        glfwSwapBuffers(window);
    }

    // Stop the serial thread before anything it writes into is destroyed.
    for (auto component: components) {
        delete component;
    }
    components.clear();

    ImGui_ImplOpenGL3_Shutdown();
    ImGui_ImplGlfw_Shutdown();
    ImPlot::DestroyContext();
    ImGui::DestroyContext();

    glfwDestroyWindow(window);
    glfwTerminate();

    return 0;
}
