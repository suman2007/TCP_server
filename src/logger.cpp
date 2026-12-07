#include "tcp/logger.hpp"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <iomanip>
#include <mutex>

namespace tcp {

static std::atomic<LogLevel> g_level{LogLevel::Info};
static std::mutex g_mutex;  // protects g_sink and keeps lines from mixing
static Logger::Sink g_sink;

static std::atomic<int> g_thread_count{0};
static thread_local int t_thread = 0;
static thread_local std::uint64_t t_connection = 0;

static std::string timestamp() {
    using namespace std::chrono;
    auto now = system_clock::now();
    std::time_t secs = system_clock::to_time_t(now);
    int ms = (int)(duration_cast<milliseconds>(now.time_since_epoch()).count() % 1000);

    std::tm tm;
#ifdef _WIN32
    localtime_s(&tm, &secs);
#else
    localtime_r(&secs, &tm);
#endif
    char buf[32];
    std::strftime(buf, sizeof buf, "%Y-%m-%d %H:%M:%S", &tm);
    char out[40];
    std::snprintf(out, sizeof out, "%s.%03d", buf, ms);
    return out;
}

const char* to_string(LogLevel level) {
    switch (level) {
        case LogLevel::Debug: return "DEBUG";
        case LogLevel::Info:  return "INFO";
        case LogLevel::Warn:  return "WARN";
        case LogLevel::Error: return "ERROR";
        case LogLevel::Off:   return "OFF";
    }
    return "?";
}

std::optional<LogLevel> parse_log_level(std::string name) {
    std::transform(name.begin(), name.end(), name.begin(),
                   [](unsigned char c) { return (char)std::toupper(c); });
    for (LogLevel l : {LogLevel::Debug, LogLevel::Info, LogLevel::Warn, LogLevel::Error,
                       LogLevel::Off}) {
        if (name == to_string(l)) return l;
    }
    return std::nullopt;
}

void Logger::set_level(LogLevel level) { g_level = level; }
LogLevel Logger::level() { return g_level; }

bool Logger::enabled(LogLevel level) {
    return level != LogLevel::Off && level >= g_level.load(std::memory_order_relaxed);
}

void Logger::set_sink(Sink sink) {
    std::lock_guard<std::mutex> lock(g_mutex);
    g_sink = std::move(sink);
}

void Logger::write(LogLevel level, const std::string& message) {
    if (t_thread == 0) t_thread = ++g_thread_count;

    std::ostringstream line;
    line << timestamp() << ' ' << std::left << std::setw(5) << to_string(level)
         << " [t" << t_thread << "] ";
    if (t_connection != 0) line << "conn#" << t_connection << ' ';
    line << message;

    std::lock_guard<std::mutex> lock(g_mutex);
    if (g_sink) {
        g_sink(level, line.str());
    } else {
        std::fprintf(stderr, "%s\n", line.str().c_str());
        std::fflush(stderr);
    }
}

void Logger::set_connection(std::uint64_t id) { t_connection = id; }
std::uint64_t Logger::connection() { return t_connection; }

}  // namespace tcp
