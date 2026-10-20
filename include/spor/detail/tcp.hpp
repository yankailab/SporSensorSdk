#pragma once
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cerrno>
#include <algorithm>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/tcp.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace spor::detail {
using Clock = std::chrono::steady_clock;
#ifdef _WIN32
using SocketHandle = SOCKET;
constexpr SocketHandle invalid_socket = INVALID_SOCKET;
inline int socket_error() { return WSAGetLastError(); }
inline bool interrupted(int e) { return e == WSAEINTR; }
inline bool would_block(int e) { return e == WSAEWOULDBLOCK || e == WSAEINPROGRESS; }
inline void close_socket(SocketHandle s) { closesocket(s); }
inline void ensure_network() {
    struct Network {
        Network() { WSADATA data{}; if (WSAStartup(MAKEWORD(2, 2), &data)) throw std::runtime_error("WSAStartup failed"); }
        ~Network() { WSACleanup(); }
    };
    static Network network;
    (void)network;
}
#else
using SocketHandle = int;
constexpr SocketHandle invalid_socket = -1;
inline int socket_error() { return errno; }
inline bool interrupted(int e) { return e == EINTR; }
inline bool would_block(int e) { return e == EAGAIN || e == EWOULDBLOCK || e == EINPROGRESS; }
inline void close_socket(SocketHandle s) { ::close(s); }
inline void ensure_network() {}
#endif
[[noreturn]] inline void fail_socket(const char* operation, int e) {
    throw std::runtime_error(std::string(operation) + " failed (socket error " + std::to_string(e) + ")");
}
inline bool ready(SocketHandle s, bool write, Clock::time_point deadline, bool immediate = false) {
    if (s == invalid_socket) throw std::runtime_error("TCP socket is not connected");
    for (;;) {
        const auto now = Clock::now();
        if (!immediate && now >= deadline) throw std::runtime_error("Sensor I/O timed out; outcome may be unknown");
        const auto remaining = immediate ? 0 : std::chrono::duration_cast<std::chrono::microseconds>(deadline - now).count();
        timeval tv{};
        tv.tv_sec = static_cast<long>(remaining / 1000000);
        tv.tv_usec = static_cast<long>(remaining % 1000000);
        fd_set set; FD_ZERO(&set); FD_SET(s, &set);
        fd_set errors; FD_ZERO(&errors); FD_SET(s, &errors);
        const int result = select(
#ifdef _WIN32
            0,
#else
            s + 1,
#endif
            write ? nullptr : &set, write ? &set : nullptr, &errors, &tv);
        if (result > 0) return true;
        if (result == 0) {
            if (immediate) return false;
            throw std::runtime_error("Sensor I/O timed out; outcome may be unknown");
        }
        const int e = socket_error();
        if (!interrupted(e)) fail_socket("select", e);
    }
}
class TcpSocket {
public:
    TcpSocket() = default;
    TcpSocket(const TcpSocket&) = delete;
    TcpSocket& operator=(const TcpSocket&) = delete;
    ~TcpSocket() { close(); }
    void close() noexcept { if (s_ != invalid_socket) { close_socket(s_); s_ = invalid_socket; } }
    void open(const std::string& address, std::uint16_t port, Clock::time_point deadline) {
        close(); ensure_network();
        sockaddr_in peer{}; peer.sin_family = AF_INET; peer.sin_port = htons(port);
        if (inet_pton(AF_INET, address.c_str(), &peer.sin_addr) != 1)
            throw std::invalid_argument("Use a numeric IPv4 sensor address");
        s_ = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (s_ == invalid_socket) fail_socket("socket", socket_error());
#ifndef _WIN32
        if (s_ >= FD_SETSIZE) { close(); throw std::runtime_error("Socket descriptor exceeds select limit"); }
#endif
        try {
#ifdef _WIN32
            u_long mode = 1;
            if (ioctlsocket(s_, FIONBIO, &mode) != 0) fail_socket("nonblocking mode", socket_error());
#else
            const int flags = fcntl(s_, F_GETFL, 0);
            if (flags < 0 || fcntl(s_, F_SETFL, flags | O_NONBLOCK) < 0) fail_socket("nonblocking mode", socket_error());
#endif
            int one = 1;
            if (setsockopt(s_, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&one), sizeof(one)) != 0)
                fail_socket("TCP_NODELAY", socket_error());
            if (::connect(s_, reinterpret_cast<const sockaddr*>(&peer), sizeof(peer)) != 0) {
                const int e = socket_error();
                if (!would_block(e)) fail_socket("connect", e);
                ready(s_, true, deadline);
                int status = 0;
#ifdef _WIN32
                int len = sizeof(status);
#else
                socklen_t len = sizeof(status);
#endif
                if (getsockopt(s_, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&status), &len) != 0)
                    fail_socket("getsockopt", socket_error());
                if (status != 0) fail_socket("connect", status);
            }
        } catch (...) { close(); throw; }
    }
    bool available() const { return ready(s_, false, Clock::now(), true); }
    void write_all(const std::vector<std::uint8_t>& data, Clock::time_point deadline) {
        std::size_t pos = 0;
        while (pos < data.size()) {
            ready(s_, true, deadline);
#ifdef _WIN32
            const int n = send(s_, reinterpret_cast<const char*>(data.data() + pos),
                               static_cast<int>(std::min(data.size() - pos,
                                   static_cast<std::size_t>((std::numeric_limits<int>::max)()))), 0);
#else
            const auto n = send(s_, data.data() + pos, data.size() - pos, MSG_NOSIGNAL);
#endif
            if (n > 0) pos += static_cast<std::size_t>(n);
            else if (n == 0) throw std::runtime_error("Sensor closed TCP connection");
            else { const int e = socket_error(); if (!would_block(e) && !interrupted(e)) fail_socket("send", e); }
        }
    }
    std::size_t read(std::uint8_t* data, std::size_t size, Clock::time_point deadline) {
        if (data == nullptr || size == 0) throw std::invalid_argument("TCP read requires a nonempty buffer");
        for (;;) {
            ready(s_, false, deadline);
#ifdef _WIN32
            const int n = recv(s_, reinterpret_cast<char*>(data),
                              static_cast<int>(std::min(size,
                                  static_cast<std::size_t>((std::numeric_limits<int>::max)()))), 0);
#else
            const auto n = recv(s_, data, size, 0);
#endif
            if (n > 0) return static_cast<std::size_t>(n);
            if (n == 0) throw std::runtime_error("Sensor closed TCP connection");
            const int e = socket_error();
            if (!would_block(e) && !interrupted(e)) fail_socket("recv", e);
        }
    }
private:
    SocketHandle s_ = invalid_socket;
};
} // namespace spor::detail

