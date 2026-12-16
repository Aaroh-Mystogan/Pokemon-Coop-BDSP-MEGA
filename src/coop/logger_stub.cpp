// The shared ImGui renderer (src/common/imgui_backend) logs through Luminescent's
// Logger, which isn't part of this module. Send those lines to the co-op log.

#include <cstdarg>
#include <cstdio>

#include "logger/logger.h"

#include "coop.hpp"

void Logger::log(const char* fmt, va_list args) {
    char buf[256];
    vsnprintf(buf, sizeof(buf), fmt, args);
    // Drop the trailing newline the renderer adds; our log adds its own.
    for (char* c = buf; *c; c++) {
        if (*c == '\n' && c[1] == 0) *c = 0;
    }
    coop::Trace("[coop overlay] %s", buf);  // no SD card access from the render thread
}

void Logger::log(const char* fmt, ...) {
    va_list args;
    va_start(args, fmt);
    log(fmt, args);
    va_end(args);
}
