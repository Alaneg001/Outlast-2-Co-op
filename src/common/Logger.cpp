#include "Logger.hpp"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <cstdarg>
#include <cstdio>
#include <ctime>
#include <mutex>
#include <share.h>

namespace o2coop {

namespace {
std::mutex g_logMutex;
FILE*      g_logFile       = nullptr;
FILE*      g_consoleStream = nullptr;
bool       g_ownsConsole   = false;
} // namespace

Logger& Logger::Get() {
    static Logger instance;
    return instance;
}

Logger::~Logger() {
    Shutdown();
}

bool Logger::Init(const std::wstring& logFilePath, bool openConsole) {
    std::lock_guard<std::mutex> lock(g_logMutex);

    if (openConsole && !g_ownsConsole) {
        if (GetConsoleWindow() == nullptr) {
            if (AllocConsole()) {
                g_ownsConsole = true;
            }
        }
        if (GetConsoleWindow() != nullptr && !g_consoleStream) {
            freopen_s(&g_consoleStream, "CONOUT$", "w", stdout);
        }
    }

    if (!logFilePath.empty()) {
        if (g_logFile) {
            std::fclose(g_logFile);
            g_logFile = nullptr;
        }
        g_logFile = _wfsopen(logFilePath.c_str(), L"w", _SH_DENYWR);
    }
    return g_logFile != nullptr || g_consoleStream != nullptr;
}

void Logger::Shutdown() {
    std::lock_guard<std::mutex> lock(g_logMutex);
    if (g_logFile) {
        std::fflush(g_logFile);
        std::fclose(g_logFile);
        g_logFile = nullptr;
    }
    if (g_consoleStream) {
        std::fflush(g_consoleStream);
        std::fclose(g_consoleStream);
        g_consoleStream = nullptr;
    }
    if (g_ownsConsole) {
        FreeConsole();
        g_ownsConsole = false;
    }
}

void Logger::Log(const char* level, const char* fmt, ...) {
    std::lock_guard<std::mutex> lock(g_logMutex);

    SYSTEMTIME st{};
    GetLocalTime(&st);

    char msgBuf[2048]{};
    va_list args;
    va_start(args, fmt);
    std::vsnprintf(msgBuf, sizeof(msgBuf), fmt, args);
    va_end(args);

    char line[2304]{};
    std::snprintf(line, sizeof(line), "[%02u:%02u:%02u.%03u][%s] %s\n",
                  st.wHour, st.wMinute, st.wSecond, st.wMilliseconds, level, msgBuf);

    if (g_logFile) {
        std::fputs(line, g_logFile);
        std::fflush(g_logFile);
    }
    if (g_consoleStream) {
        std::fputs(line, g_consoleStream);
        std::fflush(g_consoleStream);
    } else {
        OutputDebugStringA(line);
    }
}

} // namespace o2coop
