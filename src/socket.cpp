#include "tcp/socket.hpp"

#include <mutex>
#include <system_error>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#include <csignal>
#endif

namespace tcp {

#ifdef _WIN32
using sock_len = int;
static int last_error() { return WSAGetLastError(); }
static void close_socket(native_socket s) { closesocket(s); }
#else
using sock_len = socklen_t;
static int last_error() { return errno; }
static void close_socket(native_socket s) { ::close(s); }
#endif

[[noreturn]] static void fail(const std::string& what) {
    throw std::system_error(last_error(), std::system_category(), what);
}

// WSAStartup on Windows. On Linux, ignore SIGPIPE so writing to a closed
// socket returns an error instead of killing the process.
static void init_network() {
    static std::once_flag once;
    std::call_once(once, [] {
#ifdef _WIN32
        WSADATA data;
        WSAStartup(MAKEWORD(2, 2), &data);
#else
        signal(SIGPIPE, SIG_IGN);
#endif
    });
}

// Tries each address getaddrinfo() returns until one works.
static Socket open_socket(const std::string& host, std::uint16_t port, bool server,
                          int backlog) {
    init_network();

    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    if (server) hints.ai_flags = AI_PASSIVE;

    addrinfo* list = nullptr;
    std::string port_str = std::to_string(port);
    const char* node = host.empty() ? nullptr : host.c_str();  // "" = any address
    int rc = getaddrinfo(node, port_str.c_str(), &hints, &list);
    if (rc != 0) throw std::system_error(rc, std::system_category(), "getaddrinfo " + host);

    int err = 0;
    for (addrinfo* ai = list; ai; ai = ai->ai_next) {
        Socket s(socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol));
        if (!s.valid()) {
            err = last_error();
            continue;
        }
        bool ok;
        if (server) {
#ifdef _WIN32
            BOOL on = TRUE;
            setsockopt(s.native(), SOL_SOCKET, SO_EXCLUSIVEADDRUSE, (const char*)&on, sizeof on);
#else
            int on = 1;
            setsockopt(s.native(), SOL_SOCKET, SO_REUSEADDR, &on, sizeof on);
#endif
            ok = bind(s.native(), ai->ai_addr, (sock_len)ai->ai_addrlen) == 0 &&
                 ::listen(s.native(), backlog) == 0;
        } else {
            ok = ::connect(s.native(), ai->ai_addr, (sock_len)ai->ai_addrlen) == 0;
            if (ok) s.set_no_delay(true);
        }
        if (ok) {
            freeaddrinfo(list);
            return s;
        }
        err = last_error();
    }
    freeaddrinfo(list);
    std::string what = (server ? "listen " : "connect ") + host + ":" + port_str;
    throw std::system_error(err, std::system_category(), what);
}

void shutdown_native(native_socket s) {
    if (s == kInvalidSocket) return;
#ifdef _WIN32
    shutdown(s, SD_BOTH);
    // Unlike Linux, Windows doesn't wake a blocked recv() on shutdown().
    // Cancelling the pending I/O does.
    CancelIoEx((HANDLE)s, nullptr);
#else
    shutdown(s, SHUT_RDWR);
#endif
}

Socket::Socket(Socket&& other) noexcept : sock_(other.sock_) {
    other.sock_ = kInvalidSocket;
}

Socket& Socket::operator=(Socket&& other) noexcept {
    if (this != &other) {
        close();
        sock_ = other.sock_;
        other.sock_ = kInvalidSocket;
    }
    return *this;
}

Socket Socket::connect(const std::string& host, std::uint16_t port) {
    return open_socket(host, port, false, 0);
}

Socket Socket::listen(const std::string& host, std::uint16_t port, int backlog) {
    return open_socket(host, port, true, backlog);
}

Socket Socket::accept(std::chrono::milliseconds timeout) {
    fd_set fds;
    FD_ZERO(&fds);
    FD_SET(sock_, &fds);
    timeval tv;
    tv.tv_sec = (long)(timeout.count() / 1000);
    tv.tv_usec = (long)(timeout.count() % 1000) * 1000;

    if (select((int)sock_ + 1, &fds, nullptr, nullptr, &tv) <= 0) return Socket();

    Socket client(::accept(sock_, nullptr, nullptr));
    if (client.valid()) client.set_no_delay(true);
    return client;
}

std::size_t Socket::recv_some(void* buf, std::size_t len) {
    while (true) {
        auto n = recv(sock_, (char*)buf, (int)len, 0);
        if (n >= 0) return (std::size_t)n;
#ifndef _WIN32
        if (errno == EINTR) continue;
#endif
        fail("recv");
    }
}

bool Socket::recv_exact(void* buf, std::size_t len) {
    char* p = (char*)buf;
    while (len > 0) {
        std::size_t n = recv_some(p, len);
        if (n == 0) return false;
        p += n;
        len -= n;
    }
    return true;
}

void Socket::send_all(const void* data, std::size_t len) {
    const char* p = (const char*)data;
    while (len > 0) {
        auto n = send(sock_, p, (int)len, 0);
        if (n < 0) {
#ifndef _WIN32
            if (errno == EINTR) continue;
#endif
            fail("send");
        }
        p += n;
        len -= (std::size_t)n;
    }
}

void Socket::set_no_delay(bool on) {
    int flag = on ? 1 : 0;
    if (setsockopt(sock_, IPPROTO_TCP, TCP_NODELAY, (const char*)&flag, sizeof flag) != 0)
        fail("TCP_NODELAY");
}

void Socket::set_recv_timeout(std::chrono::milliseconds timeout) {
#ifdef _WIN32
    DWORD ms = (DWORD)timeout.count();
    int rc = setsockopt(sock_, SOL_SOCKET, SO_RCVTIMEO, (const char*)&ms, sizeof ms);
#else
    timeval tv;
    tv.tv_sec = timeout.count() / 1000;
    tv.tv_usec = (timeout.count() % 1000) * 1000;
    int rc = setsockopt(sock_, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
#endif
    if (rc != 0) fail("SO_RCVTIMEO");
}

void Socket::close() {
    if (sock_ != kInvalidSocket) {
        close_socket(sock_);
        sock_ = kInvalidSocket;
    }
}

std::uint16_t Socket::local_port() const {
    sockaddr_storage addr{};
    sock_len len = sizeof addr;
    if (getsockname(sock_, (sockaddr*)&addr, &len) != 0) fail("getsockname");
    if (addr.ss_family == AF_INET6) return ntohs(((sockaddr_in6*)&addr)->sin6_port);
    return ntohs(((sockaddr_in*)&addr)->sin_port);
}

std::string Socket::peer_address() const {
    sockaddr_storage addr{};
    sock_len len = sizeof addr;
    char host[NI_MAXHOST], port[NI_MAXSERV];
    if (getpeername(sock_, (sockaddr*)&addr, &len) != 0 ||
        getnameinfo((sockaddr*)&addr, len, host, sizeof host, port, sizeof port,
                    NI_NUMERICHOST | NI_NUMERICSERV) != 0) {
        return "?";
    }
    return std::string(host) + ":" + port;
}

}  // namespace tcp
