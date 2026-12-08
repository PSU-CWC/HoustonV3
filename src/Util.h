#pragma once

#include <string>
#include <vector>
#include <algorithm>
#include <chrono>
#include <cctype>

// Platform-specific includes for port detection
#ifdef _WIN32
    #ifndef NOMINMAX
        #define NOMINMAX
    #endif
    #include <windows.h>
    #include <cstdio>
#else
    #include <glob.h>
#endif

namespace Util {

    inline void globInto(const char *pattern, std::vector<std::string> &out) {
#ifndef _WIN32
        glob_t glob_result;
        if (glob(pattern, 0, nullptr, &glob_result) == 0) {
            for (size_t i = 0; i < glob_result.gl_pathc; ++i) {
                out.emplace_back(glob_result.gl_pathv[i]);
            }
        }
        globfree(&glob_result);
#else
        (void) pattern;
        (void) out;
#endif
    }

    // Cross-platform serial port detection
    inline std::vector<std::string> getAvailablePorts() {
        std::vector<std::string> ports;

#ifdef _WIN32
        // QueryDosDevice lists ports without opening them, so a port that is
        // already in use still shows up (CreateFile would fail on it).
        char target[512];
        for (int i = 1; i <= 64; i++) {
            std::string name = "COM" + std::to_string(i);
            if (QueryDosDeviceA(name.c_str(), target, sizeof(target)) != 0) {
                ports.push_back(name);
            }
        }
#else
        globInto("/dev/cu.*", ports);       // macOS
        globInto("/dev/ttyUSB*", ports);    // Linux USB-UART (CP210x, CH340, FTDI)
        globInto("/dev/ttyACM*", ports);    // Linux USB CDC (ESP32-S3 native USB)
        // Bluetooth entries on macOS are never the board
        ports.erase(std::remove_if(ports.begin(), ports.end(), [](const std::string &p) {
            return p.find("Bluetooth") != std::string::npos || p.find("debug-console") != std::string::npos;
        }), ports.end());
#endif
        return ports;
    }

    inline auto splitString(const std::string &in, char sep) {
        std::vector<std::string> r;
        r.reserve(std::count(in.begin(), in.end(), sep) + 1);
        for (auto p = in.begin();; ++p) {
            auto q = p;
            p = std::find(p, in.end(), sep);
            r.emplace_back(q, p);
            if (p == in.end())
                return r;
        }
    }

    // Seconds since the program started, on a monotonic clock.
    inline double now() {
        using clock = std::chrono::steady_clock;
        static const clock::time_point start = clock::now();
        return std::chrono::duration<double>(clock::now() - start).count();
    }

    inline std::string toLower(std::string s) {
        std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return (char) std::tolower(c); });
        return s;
    }
}
