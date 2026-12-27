#pragma once
#include <string>

namespace o2coop {

class Logger {
public:
    static Logger& Get();

    bool Init(const std::wstring& logFilePath, bool openConsole = true);
    void Shutdown();

    void Log(const char* level, const char* fmt, ...);

private:
    Logger() = default;
    ~Logger();
};

} // namespace o2coop

#define O2_LOG_INFO(fmt, ...)  ::o2coop::Logger::Get().Log("INFO",  fmt, ##__VA_ARGS__)
#define O2_LOG_WARN(fmt, ...)  ::o2coop::Logger::Get().Log("WARN",  fmt, ##__VA_ARGS__)
#define O2_LOG_ERROR(fmt, ...) ::o2coop::Logger::Get().Log("ERROR", fmt, ##__VA_ARGS__)
