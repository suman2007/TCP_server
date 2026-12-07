#include "tcp/tcp_server.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <future>
#include <mutex>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

using namespace std::chrono_literals;
using tcp::ServerConfig;
using tcp::Socket;
using tcp::TcpServer;

static ServerConfig config(std::size_t threads = 4) {
    ServerConfig cfg;
    cfg.worker_threads = threads;
    return cfg;
}

// The timeout makes a broken server fail the test instead of hanging it.
static Socket connect_to(const TcpServer& server) {
    Socket s = Socket::connect("127.0.0.1", server.port());
    s.set_recv_timeout(5s);
    return s;
}

static std::string echo(Socket& s, const std::string& msg) {
    s.send_all(msg);
    std::string reply(msg.size(), '\0');
    if (!s.recv_exact(&reply[0], reply.size())) return "<closed>";
    return reply;
}

// Polls until check() is true, for up to 5 seconds.
template <class F>
static bool wait_until(F check) {
    for (int i = 0; i < 1000; i++) {
        if (check()) return true;
        std::this_thread::sleep_for(5ms);
    }
    return check();
}

// Reads one byte and returns how many arrived. A reset counts as 0.
static std::size_t read_one(Socket& s) {
    char ch;
    try {
        return s.recv_some(&ch, 1);
    } catch (const std::system_error&) {
        return 0;
    }
}

TEST(TcpServer, RequiresHandler) {
    EXPECT_THROW(TcpServer(config(), nullptr), std::invalid_argument);
}

TEST(TcpServer, BindsEphemeralPort) {
    TcpServer server(config(), tcp::echo_handler());
    server.start();
    EXPECT_TRUE(server.running());
    EXPECT_NE(server.port(), 0);
    EXPECT_EQ(server.worker_threads(), 4u);
}

TEST(TcpServer, StartTwiceThrows) {
    TcpServer server(config(), tcp::echo_handler());
    server.start();
    EXPECT_THROW(server.start(), std::logic_error);
}

TEST(TcpServer, BindFailureThrows) {
    TcpServer first(config(), tcp::echo_handler());
    first.start();
    ServerConfig cfg = config();
    cfg.port = first.port();
    TcpServer second(cfg, tcp::echo_handler());
    EXPECT_THROW(second.start(), std::system_error);
}

TEST(TcpServer, EchoesMessages) {
    TcpServer server(config(), tcp::echo_handler());
    server.start();
    Socket c = connect_to(server);
    EXPECT_EQ(echo(c, "hello"), "hello");
    EXPECT_EQ(echo(c, "second message"), "second message");
}

TEST(TcpServer, EchoesLargePayload) {
    TcpServer server(config(), tcp::echo_handler());
    server.start();
    Socket c = connect_to(server);

    std::string data(4 * 1024 * 1024, '\0');
    for (std::size_t i = 0; i < data.size(); i++) data[i] = (char)(i * 31 + 7);

    // Send on another thread, otherwise both sides block once the
    // socket buffers fill up.
    auto sender = std::async(std::launch::async, [&] { c.send_all(data); });
    std::string reply(data.size(), '\0');
    ASSERT_TRUE(c.recv_exact(&reply[0], reply.size()));
    sender.get();
    EXPECT_TRUE(reply == data);
}

TEST(TcpServer, CustomHandler) {
    TcpServer server(config(), [](Socket& s) {
        char buf[256];
        std::size_t n;
        while ((n = s.recv_some(buf, sizeof buf)) > 0) {
            for (std::size_t i = 0; i < n; i++) buf[i] = (char)std::toupper(buf[i]);
            s.send_all(buf, n);
        }
    });
    server.start();
    Socket c = connect_to(server);
    EXPECT_EQ(echo(c, "shout"), "SHOUT");
}

TEST(TcpServer, ServesManyConcurrentClients) {
    TcpServer server(config(8), tcp::echo_handler());
    server.start();

    std::atomic<int> good{0};
    std::vector<std::thread> clients;
    for (int c = 0; c < 32; c++) {
        clients.emplace_back([&, c] {
            try {
                Socket s = connect_to(server);
                for (int m = 0; m < 200; m++) {
                    std::string msg = "client " + std::to_string(c) + " msg " + std::to_string(m);
                    if (echo(s, msg) == msg) good++;
                }
            } catch (...) {
            }
        });
    }
    for (auto& t : clients) t.join();
    EXPECT_EQ(good, 32 * 200);
    EXPECT_EQ(server.accepted(), 32u);
    EXPECT_EQ(server.rejected(), 0u);
}

TEST(TcpServer, HandlesConnectionsInParallel) {
    // Each handler waits until all 4 are running at the same time. A server
    // that handled one connection at a time would time out here.
    std::mutex m;
    std::condition_variable cv;
    int inside = 0;

    TcpServer server(config(4), [&](Socket& s) {
        std::unique_lock<std::mutex> lock(m);
        inside++;
        cv.notify_all();
        bool all_in = cv.wait_for(lock, 3s, [&] { return inside == 4; });
        lock.unlock();
        s.send_all(all_in ? "Y" : "N", 1);
    });
    server.start();

    std::vector<Socket> clients;
    for (int i = 0; i < 4; i++) clients.push_back(connect_to(server));
    for (auto& c : clients) {
        char reply = 0;
        ASSERT_TRUE(c.recv_exact(&reply, 1));
        EXPECT_EQ(reply, 'Y');
    }
}

TEST(TcpServer, StopWakesIdleConnections) {
    TcpServer server(config(2), tcp::echo_handler());
    server.start();
    Socket a = connect_to(server);
    Socket b = connect_to(server);
    ASSERT_EQ(echo(a, "x"), "x");
    ASSERT_EQ(echo(b, "y"), "y");
    ASSERT_TRUE(wait_until([&] { return server.active_connections() == 2; }));

    // Both workers are stuck in recv() on idle clients. stop() has to wake
    // them instead of waiting for the clients to hang up.
    auto start = std::chrono::steady_clock::now();
    server.stop();
    EXPECT_LT(std::chrono::steady_clock::now() - start, 2s);
    EXPECT_FALSE(server.running());
    EXPECT_EQ(server.active_connections(), 0u);
    EXPECT_EQ(read_one(a), 0u);
}

TEST(TcpServer, StopIsIdempotentAndRefusesNewConnections) {
    TcpServer server(config(), tcp::echo_handler());
    server.start();
    auto port = server.port();
    server.stop();
    server.stop();
    EXPECT_THROW(Socket::connect("127.0.0.1", port), std::system_error);
}

TEST(TcpServer, RejectsWhenQueueIsFull) {
    // One worker and room for one waiting connection, so the third is rejected.
    ServerConfig cfg = config(1);
    cfg.max_pending = 1;
    TcpServer server(cfg, tcp::echo_handler());
    server.start();

    Socket busy = connect_to(server);
    ASSERT_EQ(echo(busy, "a"), "a");
    Socket waiting = connect_to(server);
    ASSERT_TRUE(wait_until([&] { return server.accepted() == 2; }));
    Socket extra = connect_to(server);
    ASSERT_TRUE(wait_until([&] { return server.rejected() == 1; }));
    EXPECT_EQ(read_one(extra), 0u);

    // Once the worker is free, the waiting connection gets served.
    busy.close();
    EXPECT_EQ(echo(waiting, "b"), "b");
}

TEST(TcpServer, HandlerExceptionClosesOnlyThatConnection) {
    TcpServer server(config(), [](Socket& s) {
        char buf[16];
        std::size_t n = s.recv_some(buf, sizeof buf);
        if (n > 0 && buf[0] == '!') throw std::runtime_error("bad request");
        s.send_all(buf, n);
    });
    server.start();

    Socket bad = connect_to(server);
    bad.send_all("!", 1);
    EXPECT_EQ(read_one(bad), 0u);

    Socket good = connect_to(server);
    EXPECT_EQ(echo(good, "fine"), "fine");
}
