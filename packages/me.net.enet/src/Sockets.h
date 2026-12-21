#pragma once
// Plain sockets for the package's own UDP and TCP exchanges (port mapping, the rendezvous service): an owning handle,
// Winsock start-up, waiting with poll, IPv4 names. Internal to me.net.enet.
#include <cstdint>
#include <cstring>
#include <string>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace me::sockets {

#if defined(_WIN32)
using SocketHandle = SOCKET;
constexpr SocketHandle kNoSocket = INVALID_SOCKET;
#else
using SocketHandle = int;
constexpr SocketHandle kNoSocket = -1;
#endif

struct Socket {
    SocketHandle s = kNoSocket;
    Socket() = default;
    explicit Socket(SocketHandle h) : s(h) {}
    ~Socket() {
        if (s == kNoSocket) return;
#if defined(_WIN32)
        closesocket(s);
#else
        ::close(s);
#endif
    }
    Socket(const Socket&) = delete;
    Socket& operator=(const Socket&) = delete;
    bool ok() const { return s != kNoSocket; }
};

struct NetInit {  // Winsock is reference counted: one more for the worker's lifetime
#if defined(_WIN32)
    bool ok = false;
    NetInit() {
        WSADATA data;
        ok = WSAStartup(MAKEWORD(2, 2), &data) == 0;
    }
    ~NetInit() {
        if (ok) WSACleanup();
    }
#endif
};

// Waits until the socket can be read, at most `ms`. False on timeout or error.
inline bool waitReadable(SocketHandle s, int ms) {
#if defined(_WIN32)
    WSAPOLLFD p{s, POLLRDNORM, 0};
    return WSAPoll(&p, 1, ms) > 0;
#else
    pollfd p{s, POLLIN, 0};
    return ::poll(&p, 1, ms) > 0;
#endif
}

inline bool waitWritable(SocketHandle s, int ms) {
#if defined(_WIN32)
    WSAPOLLFD p{s, POLLWRNORM, 0};
    return WSAPoll(&p, 1, ms) > 0 && !(p.revents & (POLLERR | POLLHUP));
#else
    pollfd p{s, POLLOUT, 0};
    return ::poll(&p, 1, ms) > 0 && !(p.revents & (POLLERR | POLLHUP));
#endif
}

inline bool resolveIPv4(const std::string& host, uint16_t port, sockaddr_in& out) {
    std::memset(&out, 0, sizeof(out));
    out.sin_family = AF_INET;
    out.sin_port = htons(port);
    if (inet_pton(AF_INET, host.c_str(), &out.sin_addr) == 1) return true;
    addrinfo hints{};
    hints.ai_family = AF_INET;
    addrinfo* found = nullptr;
    if (getaddrinfo(host.c_str(), nullptr, &hints, &found) != 0 || !found) return false;
    out.sin_addr = reinterpret_cast<sockaddr_in*>(found->ai_addr)->sin_addr;
    freeaddrinfo(found);
    return true;
}

inline std::string ipv4Text(const in_addr& a) {
    char text[INET_ADDRSTRLEN] = {};
    inet_ntop(AF_INET, &a, text, sizeof(text));
    return text;
}

// This machine's address on the way to `to` (the internal client UPnP needs).
inline std::string localAddressToward(const sockaddr_in& to) {
    Socket s(::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP));
    if (!s.ok() || ::connect(s.s, reinterpret_cast<const sockaddr*>(&to), sizeof(to)) != 0) return {};
    sockaddr_in local{};
    socklen_t size = sizeof(local);
    if (::getsockname(s.s, reinterpret_cast<sockaddr*>(&local), &size) != 0) return {};
    return ipv4Text(local.sin_addr);
}

}  // namespace me::sockets
