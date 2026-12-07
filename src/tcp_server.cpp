#include "tcp/tcp_server.hpp"

#include <algorithm>
#include <stdexcept>

#include "tcp/logger.hpp"

namespace tcp {

ConnectionHandler echo_handler() {
    return [](Socket& conn) {
        char buf[16 * 1024];
        std::uint64_t total = 0;
        std::size_t n;
        while ((n = conn.recv_some(buf, sizeof buf)) > 0) {
            conn.send_all(buf, n);
            total += n;
        }
        TCP_LOG(Debug, "echo finished, " << total << " bytes echoed");
    };
}

TcpServer::TcpServer(ServerConfig config, ConnectionHandler handler)
    : config_(std::move(config)), handler_(std::move(handler)) {
    if (!handler_) throw std::invalid_argument("TcpServer needs a connection handler");
    threads_ = config_.worker_threads;
    if (threads_ == 0) threads_ = std::max(1u, std::thread::hardware_concurrency());
}

TcpServer::~TcpServer() {
    stop();
}

void TcpServer::start() {
    if (pool_) throw std::logic_error("TcpServer::start called twice");

    listener_ = Socket::listen(config_.bind_address, config_.port, config_.backlog);
    port_ = listener_.local_port();
    pool_ = std::make_unique<ThreadPool>(threads_, config_.max_pending);
    running_ = true;
    acceptor_ = std::thread([this] { accept_loop(); });

    TCP_LOG(Info, "server started on " << config_.bind_address << ":" << port_
                  << " (workers=" << threads_ << ", max_pending=" << config_.max_pending << ")");
}

void TcpServer::stop() {
    std::lock_guard<std::mutex> guard(stop_mutex_);
    if (!running_) return;
    running_ = false;
    TCP_LOG(Info, "server stopping");

    // The accept loop checks running_ every 50 ms.
    acceptor_.join();
    listener_.close();

    // Wake up every handler that is waiting in recv().
    {
        std::lock_guard<std::mutex> lock(conn_mutex_);
        TCP_LOG(Info, "closing " << connections_.size() << " open connection(s)");
        for (auto& [sock, closed_by_stop] : connections_) {
            closed_by_stop = true;
            shutdown_native(sock);
        }
    }

    pool_->shutdown();
    TCP_LOG(Info, "server stopped (accepted=" << accepted_ << ", rejected=" << rejected_ << ")");
}

std::size_t TcpServer::active_connections() const {
    std::lock_guard<std::mutex> lock(conn_mutex_);
    return connections_.size();
}

void TcpServer::accept_loop() {
    while (running_) {
        Socket client;
        try {
            client = listener_.accept(std::chrono::milliseconds(50));
        } catch (const std::exception& e) {
            TCP_LOG(Warn, "accept failed: " << e.what());
            continue;
        }
        if (!client.valid()) continue;

        {
            std::lock_guard<std::mutex> lock(conn_mutex_);
            connections_[client.native()] = false;
        }
        accepted_++;
        std::uint64_t id = ++next_id_;
        std::string peer = client.peer_address();
        TCP_LOG(Info, "conn#" << id << " accepted from " << peer);

        // std::function needs a copyable lambda, so share the socket.
        auto conn = std::make_shared<Socket>(std::move(client));
        auto queued_at = Clock::now();
        bool queued = pool_->try_post([this, conn, id, queued_at] {
            serve(*conn, id, queued_at);
        });
        if (!queued) {
            forget(conn->native());
            rejected_++;
            TCP_LOG(Warn, "conn#" << id << " from " << peer << " rejected: "
                          << config_.max_pending << " connections already waiting");
        }
    }
}

void TcpServer::serve(Socket& client, std::uint64_t id, Clock::time_point queued_at) {
    using std::chrono::duration_cast;
    using std::chrono::microseconds;
    using std::chrono::milliseconds;

    ConnectionScope scope(id);
    auto started = Clock::now();
    TCP_LOG(Debug, "picked up by worker after "
                   << duration_cast<microseconds>(started - queued_at).count() << " us in queue");

    std::string error;
    try {
        handler_(client);
    } catch (const std::exception& e) {
        error = e.what();
    } catch (...) {
        error = "unknown exception";
    }

    bool closed_by_stop = forget(client.native());
    auto ms = duration_cast<milliseconds>(Clock::now() - started).count();

    // When stop() closes a connection the handler usually fails with an
    // aborted recv(). That's expected, so it isn't reported as an error.
    if (closed_by_stop) {
        TCP_LOG(Info, "closed (server shutdown) after " << ms << " ms");
    } else if (!error.empty()) {
        TCP_LOG(Warn, "closed with error after " << ms << " ms: " << error);
    } else {
        TCP_LOG(Info, "closed (peer closed) after " << ms << " ms");
    }
    client.close();
}

bool TcpServer::forget(native_socket s) {
    std::lock_guard<std::mutex> lock(conn_mutex_);
    auto it = connections_.find(s);
    if (it == connections_.end()) return false;
    bool closed_by_stop = it->second;
    connections_.erase(it);
    return closed_by_stop;
}

}  // namespace tcp
