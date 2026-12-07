#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

#include "tcp/socket.hpp"
#include "tcp/thread_pool.hpp"

namespace tcp {

struct ServerConfig {
    std::string bind_address = "127.0.0.1";
    std::uint16_t port = 0;          // 0 = let the OS pick a free port
    std::size_t worker_threads = 0;  // 0 = one per CPU core
    std::size_t max_pending = 1024;  // connections allowed to wait for a free worker
    int backlog = 128;
};

// Runs on a worker thread and serves one connection. When it returns (or
// throws) the connection is closed. Don't close the socket yourself.
using ConnectionHandler = std::function<void(Socket&)>;

// Sends back everything it receives.
ConnectionHandler echo_handler();

// One thread accepts connections and hands each one to a thread pool. A worker
// serves its connection until it closes. If max_pending connections are already
// waiting for a worker, new ones are closed straight away and counted as rejected.
class TcpServer {
public:
    TcpServer(ServerConfig config, ConnectionHandler handler);
    ~TcpServer();

    TcpServer(const TcpServer&) = delete;
    TcpServer& operator=(const TcpServer&) = delete;

    void start();  // throws std::system_error if the port can't be bound
    void stop();   // closes all connections and waits for the handlers to finish

    bool running() const { return running_; }
    std::uint16_t port() const { return port_; }
    std::size_t worker_threads() const { return threads_; }

    std::size_t active_connections() const;  // queued or being served
    std::uint64_t accepted() const { return accepted_; }
    std::uint64_t rejected() const { return rejected_; }

private:
    using Clock = std::chrono::steady_clock;

    void accept_loop();
    void serve(Socket& client, std::uint64_t id, Clock::time_point queued_at);
    bool forget(native_socket s);  // returns true if stop() closed this connection

    ServerConfig config_;
    ConnectionHandler handler_;
    std::size_t threads_;
    std::uint16_t port_ = 0;

    Socket listener_;
    std::unique_ptr<ThreadPool> pool_;
    std::thread acceptor_;

    std::atomic<bool> running_{false};
    std::atomic<std::uint64_t> accepted_{0};
    std::atomic<std::uint64_t> rejected_{0};
    std::uint64_t next_id_ = 0;  // only used by the acceptor thread

    // Open connections, so stop() can wake them up. The bool is set when stop()
    // does. A socket is removed from here before it is closed, so stop() never
    // touches a handle the OS has already given to someone else.
    mutable std::mutex conn_mutex_;
    std::map<native_socket, bool> connections_;
    std::mutex stop_mutex_;
};

}  // namespace tcp
