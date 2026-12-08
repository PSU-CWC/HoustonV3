#pragma once
#ifdef __cplusplus
#include "imgui.h"
#include "imgui_impl_glfw.h"
#include "imgui_impl_opengl3.h"
#include "implot.h"
// Standard headers used across the project. Listed explicitly because MSVC's
// standard library does not pull in the same headers indirectly as libc++/libstdc++.
#include <algorithm>
#include <atomic>
#include <cfloat>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <iostream>
#include <string>
#include <vector>
#include "asio.hpp"
#include <chrono>
#include <thread>
#include <map>
#endif