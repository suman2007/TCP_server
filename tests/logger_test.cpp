#include "tcp/logger.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdlib>
#include <mutex>
#include <regex>
#include <string>
#include <thread>
#include <vector>

#include "tcp/tcp_server.hpp"

using namespace std::chrono_literals;
using tcp::Logger;
using tcp::LogLevel;

// Logging is off during tests. Set TCP_LOG_LEVEL=debug to see it.
class QuietLogs : public ::testing::Environment {
    void SetUp() override {
        const char* env = std::getenv("TCP_LOG_LEVEL");
        auto level = env ? tcp::parse_log_level(env) : std::nullopt;
        Logger::set_level(level.value_or(LogLevel::Off));
    }
};
static auto* quiet_logs = ::testing::AddGlobalTestEnvironment(new QuietLogs);

// Collects log lines during one test, then puts the logger back.
class LogCapture {
public:
    explicit LogCapture(LogLevel level) : old_level_(Logger::level()) {
        Logger::set_level(level);
        Logger::set_sink([this](LogLevel, const std::string& line) {
            std::lock_guard<std::mutex> lock(mutex_);
            lines_.push_back(line);
        });
    }
    ~LogCapture() {
        Logger::set_sink(nullptr);
        Logger::set_level(old_level_);
    }

    std::vector<std::string> lines() {
        std::lock_guard<std::mutex> lock(mutex_);
        return lines_;
    }
    bool contains(const std::string& text) {
        for (auto& line : lines())
            if (line.find(text) != std::string::npos) return true;
        return false;
    }

private:
    LogLevel old_level_;
    std::mutex mutex_;
    std::vector<std::string> lines_;
};

static void wait_for(LogCapture& cap, const std::string& text) {
    for (int i = 0; i < 500 && !cap.contains(text); i++) std::this_thread::sleep_for(5ms);
}

TEST(Logger, ParsesLevelNames) {
    EXPECT_EQ(tcp::parse_log_level("debug"), LogLevel::Debug);
    EXPECT_EQ(tcp::parse_log_level("INFO"), LogLevel::Info);
    EXPECT_EQ(tcp::parse_log_level("Warn"), LogLevel::Warn);
    EXPECT_EQ(tcp::parse_log_level("off"), LogLevel::Off);
    EXPECT_FALSE(tcp::parse_log_level("verbose").has_value());
}

TEST(Logger, FiltersByLevel) {
    LogCapture cap(LogLevel::Warn);
    TCP_LOG(Debug, "hidden");
    TCP_LOG(Info, "hidden");
    TCP_LOG(Warn, "shown");
    TCP_LOG(Error, "shown");
    auto lines = cap.lines();
    ASSERT_EQ(lines.size(), 2u);
    EXPECT_NE(lines[0].find("WARN"), std::string::npos);
    EXPECT_NE(lines[1].find("ERROR"), std::string::npos);
}

TEST(Logger, DisabledMessageIsNotBuilt) {
    LogCapture cap(LogLevel::Error);
    int calls = 0;
    auto expensive = [&] {
        calls++;
        return "x";
    };
    TCP_LOG(Debug, expensive());
    EXPECT_EQ(calls, 0);
}

TEST(Logger, LineFormat) {
    LogCapture cap(LogLevel::Info);
    {
        tcp::ConnectionScope scope(42);
        TCP_LOG(Info, "hello " << 7);
    }
    TCP_LOG(Info, "no connection");

    auto lines = cap.lines();
    ASSERT_EQ(lines.size(), 2u);
    std::regex format(R"(^\d{4}-\d\d-\d\d \d\d:\d\d:\d\d\.\d{3} INFO  \[t\d+\] conn#42 hello 7$)");
    EXPECT_TRUE(std::regex_match(lines[0], format)) << lines[0];
    EXPECT_EQ(lines[1].find("conn#"), std::string::npos);
}

TEST(Logger, ConcurrentWritersProduceWholeLines) {
    LogCapture cap(LogLevel::Info);
    std::vector<std::thread> threads;
    for (int t = 0; t < 8; t++) {
        threads.emplace_back([t] {
            for (int i = 0; i < 200; i++) TCP_LOG(Info, "writer " << t << " line " << i);
        });
    }
    for (auto& t : threads) t.join();

    auto lines = cap.lines();
    ASSERT_EQ(lines.size(), 1600u);
    std::regex whole(R"(.* \[t\d+\] writer \d line \d+$)");
    for (auto& line : lines) ASSERT_TRUE(std::regex_match(line, whole)) << line;
}

TEST(Logger, ServerLogsConnectionLifecycle) {
    LogCapture cap(LogLevel::Debug);
    {
        tcp::ServerConfig cfg;
        cfg.worker_threads = 2;
        tcp::TcpServer server(cfg, tcp::echo_handler());
        server.start();
        {
            tcp::Socket c = tcp::Socket::connect("127.0.0.1", server.port());
            c.set_recv_timeout(5s);
            c.send_all("ping");
            char buf[4];
            ASSERT_TRUE(c.recv_exact(buf, 4));
        }
        wait_for(cap, "closed (peer closed)");
    }
    EXPECT_TRUE(cap.contains("server started on 127.0.0.1:"));
    EXPECT_TRUE(cap.contains("conn#1 accepted from 127.0.0.1:"));
    EXPECT_TRUE(cap.contains("conn#1 picked up by worker after"));
    EXPECT_TRUE(cap.contains("conn#1 echo finished, 4 bytes echoed"));
    EXPECT_TRUE(cap.contains("conn#1 closed (peer closed) after"));
    EXPECT_TRUE(cap.contains("server stopped (accepted=1, rejected=0)"));
}

TEST(Logger, ServerLogsRejectionAndHandlerErrors) {
    LogCapture cap(LogLevel::Debug);
    {
        tcp::ServerConfig cfg;
        cfg.worker_threads = 1;
        cfg.max_pending = 1;
        tcp::TcpServer server(cfg, [](tcp::Socket& s) {
            char ch;
            if (s.recv_some(&ch, 1) == 1 && ch == '!') throw std::runtime_error("bad request");
            while (s.recv_some(&ch, 1) > 0) {
            }
        });
        server.start();
        auto port = server.port();

        // conn#1 makes the handler throw.
        tcp::Socket bad = tcp::Socket::connect("127.0.0.1", port);
        bad.set_recv_timeout(5s);
        bad.send_all("!", 1);
        char ch;
        EXPECT_EQ(bad.recv_some(&ch, 1), 0u);

        // conn#2 keeps the worker busy, conn#3 waits, conn#4 is rejected.
        tcp::Socket busy = tcp::Socket::connect("127.0.0.1", port);
        busy.send_all("a", 1);
        wait_for(cap, "conn#2 picked up by worker");
        tcp::Socket waiting = tcp::Socket::connect("127.0.0.1", port);
        for (int i = 0; i < 500 && server.accepted() < 3; i++) std::this_thread::sleep_for(5ms);
        tcp::Socket extra = tcp::Socket::connect("127.0.0.1", port);
        for (int i = 0; i < 500 && server.rejected() < 1; i++) std::this_thread::sleep_for(5ms);
        server.stop();
    }
    EXPECT_TRUE(cap.contains("conn#1 closed with error after"));
    EXPECT_TRUE(cap.contains("bad request"));
    EXPECT_TRUE(cap.contains("conn#4 from 127.0.0.1:"));
    EXPECT_TRUE(cap.contains("rejected: 1 connections already waiting"));
    EXPECT_TRUE(cap.contains("closed (server shutdown)"));
}
