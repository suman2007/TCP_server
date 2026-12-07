#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <sstream>
#include <string>

namespace tcp {

enum class LogLevel { Debug, Info, Warn, Error, Off };

const char* to_string(LogLevel level);
std::optional<LogLevel> parse_log_level(std::string name);  // "debug", "INFO", ...

// Thread-safe logger shared by the whole process. Lines look like:
//   2026-12-07 20:15:03.123 INFO  [t3] conn#7 accepted from 127.0.0.1:53211
// where t3 is a short thread number and conn#7 the connection being served.
class Logger {
public:
    using Sink = std::function<void(LogLevel, const std::string& line)>;

    static void set_level(LogLevel level);
    static LogLevel level();
    static bool enabled(LogLevel level);

    // Send lines somewhere other than stderr. nullptr goes back to stderr.
    static void set_sink(Sink sink);

    static void write(LogLevel level, const std::string& message);

    // Connection id added to lines logged from this thread (0 = none).
    static void set_connection(std::uint64_t id);
    static std::uint64_t connection();
};

// Tags log lines from this thread with conn#id until the scope ends.
class ConnectionScope {
public:
    explicit ConnectionScope(std::uint64_t id) : old_(Logger::connection()) {
        Logger::set_connection(id);
    }
    ~ConnectionScope() { Logger::set_connection(old_); }

private:
    std::uint64_t old_;
};

}  // namespace tcp

// TCP_LOG(Info, "got " << n << " bytes");
// The message is only built if the level is enabled.
#define TCP_LOG(LEVEL, MESSAGE)                                    \
    do {                                                           \
        if (tcp::Logger::enabled(tcp::LogLevel::LEVEL)) {          \
            std::ostringstream log_ss;                             \
            log_ss << MESSAGE;                                     \
            tcp::Logger::write(tcp::LogLevel::LEVEL, log_ss.str()); \
        }                                                          \
    } while (0)
