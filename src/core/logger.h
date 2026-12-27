#pragma once

#include <Windows.h>
#include <cstdint>

namespace bf1vr {

enum class LogLevel : int {
    Error = 0,
    Warn  = 1,
    Info  = 2,
    Debug = 3,
};

class Logger {
public:
    static Logger& Instance();

    void Init(int level);
    void Shutdown();

    void Log(LogLevel level, const char* fmt, ...);
    void LogRateLimited(LogLevel level, uint64_t& lastLogTickMs, uint64_t intervalMs, const char* fmt, ...);

    double ElapsedMs() const;
    static uint64_t NowMs();

private:
    Logger() = default;
    ~Logger() = default;
    Logger(const Logger&) = delete;
    Logger& operator=(const Logger&) = delete;

    void WriteLine(LogLevel level, const char* msg);

    CRITICAL_SECTION m_cs{};
    bool m_csInitialized = false;
    bool m_initialized = false;
    HANDLE m_file = INVALID_HANDLE_VALUE;
    int m_level = 2;
    LARGE_INTEGER m_qpcFreq{};
    LARGE_INTEGER m_qpcStart{};
};

#define LOG_ERR(fmt, ...)  bf1vr::Logger::Instance().Log(bf1vr::LogLevel::Error, fmt, ##__VA_ARGS__)
#define LOG_WARN(fmt, ...) bf1vr::Logger::Instance().Log(bf1vr::LogLevel::Warn,  fmt, ##__VA_ARGS__)
#define LOG_INFO(fmt, ...) bf1vr::Logger::Instance().Log(bf1vr::LogLevel::Info,  fmt, ##__VA_ARGS__)
#define LOG_DBG(fmt, ...)  bf1vr::Logger::Instance().Log(bf1vr::LogLevel::Debug, fmt, ##__VA_ARGS__)

} // namespace bf1vr
