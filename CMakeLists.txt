cmake_minimum_required(VERSION 3.16)
project(HoustonV3 C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_C_STANDARD 11)          # anonymous unions in Dashboard.h; MSVC needs /std:c11 for them
set(CMAKE_C_STANDARD_REQUIRED ON)
set(PCH_HEADER "${CMAKE_SOURCE_DIR}/src/pch.h")
include(FetchContent)
# Every dependency is a fixed archive with a checksum, so Windows, macOS and Linux
# always build exactly the same library versions (and no git clone is needed).
if (POLICY CMP0135)
    cmake_policy(SET CMP0135 NEW)   # extracted files get the extraction time (avoids stale rebuilds)
endif ()

# ---------------------------------------------------------------------------
# Compiler settings shared by Windows (MSVC) and macOS/Linux (clang/gcc)
# ---------------------------------------------------------------------------
if (MSVC)
    add_compile_options(
            /utf-8          # read sources as UTF-8 whatever the Windows code page
            /MP             # build files in parallel
            $<$<COMPILE_LANGUAGE:CXX>:/Zc:__cplusplus>   # report the real C++ standard
    )
endif ()
# Windows: link the C/C++ runtime statically so HoustonV3.exe runs on any Windows 10/11 PC
# on its own: no Visual C++ Redistributable and no MinGW DLLs to ship next to it.
# (Set before any target, GLFW included, is created.)
if (MSVC)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
elseif (WIN32 AND CMAKE_CXX_COMPILER_ID STREQUAL "GNU")   # MinGW-w64
    add_link_options(-static -static-libgcc -static-libstdc++ $<$<CONFIG:Release>:-s>)
endif ()
if (WIN32)
    add_compile_definitions(
            _WIN32_WINNT=0x0A00        # Windows 10+, silences asio's warning in every file
            NOMINMAX                   # keep windows.h from defining min()/max() macros
            _CRT_SECURE_NO_WARNINGS    # getenv, localtime, strncpy are used on purpose
    )
endif ()

add_executable(HoustonV3 src/main.cpp
        src/Setting.h
        src/Util.h
        src/Dispatcher.h
        src/producer/DataProducer.h
        src/producer/SerialProducer.h
        src/telemetry/TelemetryStore.h
        src/consumer/DataConsumer.h
        src/consumer/TypedConsumer.h
        src/consumer/AlertConsumer.h
        src/consumer/TelemetryConsumer.h
        src/consumer/LiveDataConsumer.h
        src/components/Component.h
        src/components/ControlPanel.cpp
        src/components/ControlPanel.h
        src/components/TelemetryPanel.cpp
        src/components/TelemetryPanel.h
        src/components/AlertPanel.cpp
        src/components/AlertPanel.h
        src/components/LiveDataPanel.cpp
        src/components/LiveDataPanel.h
        src/components/ImuPanel.cpp
        src/components/ImuPanel.h
        src/components/WitMotion.h
        src/components/RunMerge.h
        src/components/MimicPanel.cpp
        src/components/MimicPanel.h
        src/components/SweepPanel.cpp
        src/components/SweepPanel.h
        # Protocol code shared with the ESP32 firmware
        esp32/Dashboard.c
        esp32/Dashboard.h
        esp32/COBS.c
        esp32/COBS.h
)
target_precompile_headers(HoustonV3 PRIVATE ${PCH_HEADER})
if (WIN32)
    # GUI app: no console window behind Houston. Keeps the standard main() entry point.
    set_target_properties(HoustonV3 PROPERTIES WIN32_EXECUTABLE ON)
    if (MSVC)
        target_link_options(HoustonV3 PRIVATE /ENTRY:mainCRTStartup)
    endif ()
endif ()

FetchContent_Declare(
        imgui
        # Docking branch, pinned to the commit Houston was tested with (v1.93.1-docking + 44).
        # The old floating "docking" tag meant every machine could build a different ImGui.
        URL https://github.com/ocornut/imgui/archive/c1e71618a602b32b56e00cd2924775acd0f4f512.tar.gz
        URL_HASH SHA256=a50a745fe9fa2fccb32b622a5502a77660a96d162e558125a5b0546b37e5e366
)

# Creates ${imgui_SOURCE_DIR} variable and downloads the content into it
FetchContent_MakeAvailable(imgui)

add_library(imgui STATIC
        ${imgui_SOURCE_DIR}/imgui.cpp
        ${imgui_SOURCE_DIR}/imgui_demo.cpp
        ${imgui_SOURCE_DIR}/imgui_draw.cpp
        ${imgui_SOURCE_DIR}/imgui_tables.cpp
        ${imgui_SOURCE_DIR}/imgui_widgets.cpp
        # ----------------------------------------------------------
        # PLATFORM BACKENDS (Change these if using SDL/Vulkan/DX11)
        # ----------------------------------------------------------
        ${imgui_SOURCE_DIR}/backends/imgui_impl_glfw.cpp
        ${imgui_SOURCE_DIR}/backends/imgui_impl_opengl3.cpp
)
target_include_directories(imgui PUBLIC
        ${imgui_SOURCE_DIR}           # For "imgui.h"
        ${imgui_SOURCE_DIR}/backends  # For "imgui_impl_glfw.h"
)

# GLFW Options
set(GLFW_BUILD_DOCS OFF CACHE BOOL "" FORCE)
set(GLFW_INSTALL OFF CACHE BOOL "" FORCE)
set(GLFW_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(GLFW_BUILD_TESTS OFF CACHE BOOL "" FORCE)
if (WIN32)
    message(STATUS "Configuring for Windows...")
    set(GLFW_BUILD_WIN32 ON CACHE BOOL "" FORCE)
    set(GLFW_BUILD_X11 OFF CACHE BOOL "" FORCE)
    set(GLFW_BUILD_WAYLAND OFF CACHE BOOL "" FORCE)
elseif (APPLE)
    message(STATUS "Configuring for macOS...")
    set(GLFW_BUILD_COCOA ON CACHE BOOL "" FORCE)
    set(GLFW_BUILD_X11 OFF CACHE BOOL "" FORCE)
    set(GLFW_BUILD_WAYLAND OFF CACHE BOOL "" FORCE)
elseif (UNIX)
    message(STATUS "Configuring for Linux (X11)...")
    set(GLFW_BUILD_X11 ON CACHE BOOL "" FORCE)
    set(GLFW_BUILD_WAYLAND OFF CACHE BOOL "" FORCE)
endif ()
FetchContent_Declare(
        glfw
        URL https://github.com/glfw/glfw/archive/refs/tags/3.4.tar.gz
        URL_HASH SHA256=c038d34200234d071fae9345bc455e4a8f2f544ab60150765d7704e08f3dac01
)
FetchContent_MakeAvailable(glfw)

# implot has no CMakeLists.txt, so MakeAvailable only downloads it; we build it below.
FetchContent_Declare(
        implot
        # pinned (was the floating "master" branch)
        URL https://github.com/epezent/implot/archive/72de27832d1e6299bcc930ce01073d899d420392.tar.gz
        URL_HASH SHA256=ab006ec1446f02140c271bce9615023aeb2b7b72efe6c83d8f15d774310af26c
)
FetchContent_MakeAvailable(implot)
add_library(implot STATIC
        ${implot_SOURCE_DIR}/implot.cpp
        ${implot_SOURCE_DIR}/implot_items.cpp
        ${implot_SOURCE_DIR}/implot_demo.cpp
)
target_include_directories(implot PUBLIC ${implot_SOURCE_DIR})
target_link_libraries(implot PUBLIC imgui)

find_package(OpenGL REQUIRED)

#linux requires sudo apt-get install libx11-dev
if (UNIX AND NOT APPLE)
    find_package(X11 REQUIRED)
    target_link_libraries(imgui PUBLIC ${X11_LIBRARIES})
endif ()

FetchContent_Declare(
        asio
        URL https://github.com/chriskohlhoff/asio/archive/refs/tags/asio-1-36-0.tar.gz
        URL_HASH SHA256=0310a76b27e1854f09f696b30de57dc490b5e1b17faed1eb8c9a2891f956e52b
)
FetchContent_MakeAvailable(asio)   # header only: just downloads it
add_library(asio INTERFACE)
target_include_directories(asio INTERFACE ${asio_SOURCE_DIR}/asio/include)
target_compile_definitions(asio INTERFACE ASIO_STANDALONE)

if (WIN32)
    target_link_libraries(asio INTERFACE ws2_32)
elseif(UNIX AND NOT APPLE)
    # Linux (X11) specific linking
    find_package(X11 REQUIRED)
    find_package(Threads REQUIRED)

    # ImGui Docking backend touches X11 directly
    target_link_libraries(imgui PUBLIC ${X11_LIBRARIES})

    # Asio needs threads/pthread on Linux
    target_link_libraries(asio INTERFACE Threads::Threads)
    target_link_libraries(asio INTERFACE dl)
endif()
target_link_libraries(HoustonV3 PRIVATE imgui)
target_link_libraries(imgui PUBLIC glfw OpenGL::GL)
target_link_libraries(HoustonV3 PRIVATE implot)
target_link_libraries(HoustonV3 PRIVATE asio)
target_include_directories(HoustonV3 PRIVATE ${CMAKE_SOURCE_DIR}/src ${CMAKE_SOURCE_DIR}/esp32)

# Visual Studio: make HoustonV3 the project that runs on F5, from the repo folder
set_property(DIRECTORY ${CMAKE_SOURCE_DIR} PROPERTY VS_STARTUP_PROJECT HoustonV3)
set_property(TARGET HoustonV3 PROPERTY VS_DEBUGGER_WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})

# ---------------------------------------------------------------------------
# Tests (macOS/Linux): cmake -B build -DHOUSTON_TESTS=ON
#   cmake --build build --target houston_tests && ./build/houston_tests
# ---------------------------------------------------------------------------
option(HOUSTON_TESTS "Build the end-to-end protocol and sweep tests" OFF)
if (HOUSTON_TESTS AND NOT WIN32)
    add_executable(houston_tests tests/houston_tests.cpp
            src/components/LiveDataPanel.cpp
            src/components/SweepPanel.cpp
            esp32/Dashboard.c
            esp32/COBS.c)
    target_precompile_headers(houston_tests PRIVATE ${PCH_HEADER})
    target_include_directories(houston_tests PRIVATE ${CMAKE_SOURCE_DIR}/src ${CMAKE_SOURCE_DIR}/esp32)
    target_link_libraries(houston_tests PRIVATE imgui implot asio)
    enable_testing()
    add_test(NAME houston_tests COMMAND houston_tests)
endif ()

# Bluetooth for the WitMotion IMU panel. SimpleBLE is BUSL-1.1: free for non-commercial use (this team), see its LICENSE.md
# Linux needs: sudo apt-get install libdbus-1-dev
FetchContent_Declare(
        simpleble
        GIT_REPOSITORY https://github.com/simpleble/simpleble.git
        GIT_TAG v1.4.0
        GIT_SHALLOW YES
)
FetchContent_GetProperties(simpleble)
if (NOT simpleble_POPULATED)
    FetchContent_Populate(simpleble)
    list(APPEND CMAKE_MODULE_PATH "${simpleble_SOURCE_DIR}/cmake/find")
    set(SIMPLEBLE_INSTALL OFF CACHE BOOL "" FORCE)
    add_subdirectory("${simpleble_SOURCE_DIR}/simpleble" "${simpleble_BINARY_DIR}")
endif ()
target_link_libraries(HoustonV3 PRIVATE simpleble::simpleble)

# After Stop Saving, open the new _merged.csv in the Graph repo's blade viewer (skipped when the script or Python is missing)
set(BLADE_VIEWER_SCRIPT "${CMAKE_SOURCE_DIR}/../Graph/blade_imu/blade_torque.py" CACHE FILEPATH "blade_torque.py, run on each _merged.csv")
execute_process(COMMAND python3 -c "import sys; print(sys.executable)" OUTPUT_VARIABLE _blade_py OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
set(BLADE_VIEWER_PYTHON "${_blade_py}" CACHE FILEPATH "Python with numpy and pandas, for the blade viewer")
target_compile_definitions(HoustonV3 PRIVATE BLADE_VIEWER_SCRIPT="${BLADE_VIEWER_SCRIPT}" BLADE_VIEWER_PYTHON="${BLADE_VIEWER_PYTHON}")
