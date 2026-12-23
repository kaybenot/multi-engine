#pragma once
// Non-blocking TCP sockets for the WebSocket server and the native client. Internal to me.net.websocket.
#ifndef __EMSCRIPTEN__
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
#else
#include <arpa/inet.h>
#include <cerrno>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace me::ws {

#if defined(_WIN32)
using SocketHandle = SOCKET;
constexpr SocketHandle kNoSocket = INVALID_SOCKET;
#else
using SocketHandle = int;
constexpr SocketHandle kNoSocket = -1;
#endif

inline void closeSocket(SocketHandle s) {
    if (s == kNoSocket) return;
#if defined(_WIN32)
    closesocket(s);
#else
    ::close(s);
#endif
}

struct NetInit {  // Winsock is reference counted: one per transport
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

inline bool setNonBlocking(SocketHandle s) {
#if defined(_WIN32)
    u_long on = 1;
    return ioctlsocket(s, FIONBIO, &on) == 0;
#else
    fcntl(s, F_SETFD, FD_CLOEXEC);  // not for programs this process starts: they would keep the port taken
    const int flags = fcntl(s, F_GETFL, 0);
    return flags >= 0 && fcntl(s, F_SETFL, flags | O_NONBLOCK) == 0;
#endif
}

inline void setNoDelay(SocketHandle s) {  // game messages are small and should leave at once
    int on = 1;
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&on), sizeof(on));
}

inline bool wouldBlock() {
#if defined(_WIN32)
    const int e = WSAGetLastError();
    return e == WSAEWOULDBLOCK || e == WSAEINPROGRESS;
#else
    return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINPROGRESS;
#endif
}

// Bytes read (> 0), 0 when nothing is there now, -1 when the connection is closed or broken.
inline long receiveSome(SocketHandle s, uint8_t* data, size_t size) {
#if defined(_WIN32)
    const int got = ::recv(s, reinterpret_cast<char*>(data), static_cast<int>(size), 0);
#else
    const ssize_t got = ::recv(s, data, size, 0);
#endif
    if (got > 0) return static_cast<long>(got);
    if (got < 0 && wouldBlock()) return 0;
    return -1;
}

// Bytes written (>= 0), -1 when the connection is broken.
inline long sendSome(SocketHandle s, const uint8_t* data, size_t size) {
#if defined(_WIN32)
    const int sent = ::send(s, reinterpret_cast<const char*>(data), static_cast<int>(size), 0);
#elif defined(MSG_NOSIGNAL)
    const ssize_t sent = ::send(s, data, size, MSG_NOSIGNAL);
#else
    const ssize_t sent = ::send(s, data, size, 0);
#endif
    if (sent >= 0) return static_cast<long>(sent);
    return wouldBlock() ? 0 : -1;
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

}  // namespace me::ws
#endif
