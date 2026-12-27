#include "core/logger.h"
#include "proxy/dxgi_proxy.h"

#include <cstdarg>
#include <cstdio>
#include <string>

namespace bf1vr {

namespace {

const char* LevelTag(LogLevel lvl) {
    switch (lvl) {
    case LogLevel::Error: return "ERR";
    case LogLevel::Warn:  return "WRN";
    case LogLevel::Info:  return "INF";
    case LogLevel::Debug: return "DBG";
    default:              return "UNK";
    }
}

} // namespace

Logger& Logger::Instance() {
    static Logger instance;
    return instance;
}

void Logger::Init(int level) {
    if (!m_csInitialized) {
        InitializeCriticalSection(&m_cs);
        m_csInitialized = true;
    }

    EnterCriticalSection(&m_cs);
    m_level = level;
    QueryPerformanceFrequency(&m_qpcFreq);
    QueryPerformanceCounter(&m_qpcStart);

    if (m_file == INVALID_HANDLE_VALUE) {
        std::wstring dir = GetThisModuleDir();
        std::wstring logPath = dir.empty() ? L"vr_bf1_poc.log" : (dir + L"\\vr_bf1_poc.log");
        m_file = CreateFileW(
            logPath.c_str(),
            GENERIC_WRITE,
            FILE_SHARE_READ | FILE_SHARE_WRITE,
            nullptr,
            CREATE_ALWAYS,
            FILE_ATTRIBUTE_NORMAL,
            nullptr);
    }
    m_initialized = (m_file != INVALID_HANDLE_VALUE);
    LeaveCriticalSection(&m_cs);
}

void Logger::Shutdown() {
    if (!m_csInitialized) {
        return;
    }
    EnterCriticalSection(&m_cs);
    if (m_file != INVALID_HANDLE_VALUE) {
        FlushFileBuffers(m_file);
        CloseHandle(m_file);
        m_file = INVALID_HANDLE_VALUE;
    }
    m_initialized = false;
    LeaveCriticalSection(&m_cs);
}

double Logger::ElapsedMs() const {
    if (m_qpcFreq.QuadPart == 0) {
        return 0.0;
    }
    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    return static_cast<double>(now.QuadPart - m_qpcStart.QuadPart) * 1000.0 /
           static_cast<double>(m_qpcFreq.QuadPart);
}

uint64_t Logger::NowMs() {
    return GetTickCount64();
}

void Logger::Log(LogLevel level, const char* fmt, ...) {
    if (!m_initialized || static_cast<int>(level) > m_level) {
        return;
    }
    char msg[2048];
    va_list args;
    va_start(args, fmt);
    vsnprintf(msg, sizeof(msg), fmt, args);
    va_end(args);
    msg[sizeof(msg) - 1] = '\0';
    WriteLine(level, msg);
}

void Logger::LogRateLimited(LogLevel level, uint64_t& lastLogTickMs, uint64_t intervalMs, const char* fmt, ...) {
    if (!m_initialized || static_cast<int>(level) > m_level) {
        return;
    }
    uint64_t now = NowMs();
    if (lastLogTickMs != 0 && (now - lastLogTickMs) < intervalMs) {
        return;
    }
    lastLogTickMs = now;

    char msg[2048];
    va_list args;
    va_start(args, fmt);
    vsnprintf(msg, sizeof(msg), fmt, args);
    va_end(args);
    msg[sizeof(msg) - 1] = '\0';
    WriteLine(level, msg);
}

void Logger::WriteLine(LogLevel level, const char* msg) {
    if (!m_csInitialized) {
        return;
    }
    SYSTEMTIME st{};
    GetLocalTime(&st);
    double elapsed = ElapsedMs();
    DWORD tid = GetCurrentThreadId();

    char line[2304];
    int len = snprintf(
        line,
        sizeof(line),
        "[%02u:%02u:%02u.%03u +%9.2fms][T:%05lu][%s] %s\r\n",
        st.wHour,
        st.wMinute,
        st.wSecond,
        st.wMilliseconds,
        elapsed,
        tid,
        LevelTag(level),
        msg);
    if (len <= 0) {
        return;
    }
    if (len >= static_cast<int>(sizeof(line))) {
        len = static_cast<int>(sizeof(line)) - 1;
    }

    EnterCriticalSection(&m_cs);
    if (m_file != INVALID_HANDLE_VALUE) {
        DWORD written = 0;
        WriteFile(m_file, line, static_cast<DWORD>(len), &written, nullptr);
    }
    LeaveCriticalSection(&m_cs);
}

} // namespace bf1vr
