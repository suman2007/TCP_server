#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <string>

namespace tcp {

#ifdef _WIN32
using native_socket = std::uintptr_t;  // SOCKET
const native_socket kInvalidSocket = ~native_socket(0);
#else
using native_socket = int;
const native_socket kInvalidSocket = -1;
#endif

// Wakes up any thread blocked in recv() on this socket.
void shutdown_native(native_socket s);

// Small RAII wrapper around a TCP socket. Errors throw std::system_error.
class Socket {
public:
    Socket() = default;
    explicit Socket(native_socket s) : sock_(s) {}
    ~Socket() { close(); }

    Socket(Socket&& other) noexcept;
    Socket& operator=(Socket&& other) noexcept;
    Socket(const Socket&) = delete;
    Socket& operator=(const Socket&) = delete;

    static Socket connect(const std::string& host, std::uint16_t port);
    static Socket listen(const std::string& host, std::uint16_t port, int backlog);

    // Returns an invalid socket if nobody connected within the timeout.
    Socket accept(std::chrono::milliseconds timeout);

    // Returns 0 when the other side has closed the connection.
    std::size_t recv_some(void* buf, std::size_t len);
    // Returns false if the connection closed before len bytes arrived.
    bool recv_exact(void* buf, std::size_t len);

    void send_all(const void* data, std::size_t len);
    void send_all(const std::string& s) { send_all(s.data(), s.size()); }

    void set_no_delay(bool on);
    void set_recv_timeout(std::chrono::milliseconds timeout);
    void shutdown_both() { shutdown_native(sock_); }
    void close();

    std::uint16_t local_port() const;
    std::string peer_address() const;  // "ip:port", or "?" on failure

    bool valid() const { return sock_ != kInvalidSocket; }
    native_socket native() const { return sock_; }

private:
    native_socket sock_ = kInvalidSocket;
};

}  // namespace tcp
