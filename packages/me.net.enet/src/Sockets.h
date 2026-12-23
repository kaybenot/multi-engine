#pragma once
// Plain sockets for the package's own UDP and TCP exchanges (port mapping, the rendezvous service): an owning handle,
// Winsock start-up, waiting with poll, names and addresses of both IP versions. Internal to me.net.enet.
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include "me/net/Rendezvous.h"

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
#include <ifaddrs.h>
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

// Waits for any of several sockets (revents says which).
#if defined(_WIN32)
using PollEntry = WSAPOLLFD;
constexpr short kPollRead = POLLRDNORM;
inline int pollSockets(std::vector<PollEntry>& entries, int ms) { return WSAPoll(entries.data(), static_cast<ULONG>(entries.size()), ms); }
#else
using PollEntry = pollfd;
constexpr short kPollRead = POLLIN;
inline int pollSockets(std::vector<PollEntry>& entries, int ms) { return ::poll(entries.data(), static_cast<nfds_t>(entries.size()), ms); }
#endif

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

// The IPv4 address of every network interface but loopback: a machine with a VPN has several, and only one of them
// leads to the router.
inline std::vector<in_addr> interfaceAddresses() {
    std::vector<in_addr> out;
    const auto add = [&](const in_addr& a) {
        const uint32_t ip = ntohl(a.s_addr);
        if (ip == 0 || (ip >> 24) == 127) return;
        if (std::none_of(out.begin(), out.end(), [&](const in_addr& o) { return o.s_addr == a.s_addr; })) out.push_back(a);
    };
#if defined(_WIN32)
    ULONG size = 0;
    if (GetIpAddrTable(nullptr, &size, FALSE) != ERROR_INSUFFICIENT_BUFFER) return out;
    std::vector<uint8_t> buffer(size);
    auto* table = reinterpret_cast<MIB_IPADDRTABLE*>(buffer.data());
    if (GetIpAddrTable(table, &size, FALSE) != NO_ERROR) return out;
    for (DWORD i = 0; i < table->dwNumEntries; ++i) {
        in_addr a;
        a.s_addr = table->table[i].dwAddr;
        add(a);
    }
#else
    ifaddrs* found = nullptr;
    if (getifaddrs(&found) != 0) return out;
    for (const ifaddrs* i = found; i; i = i->ifa_next) {
        if (!i->ifa_addr || i->ifa_addr->sa_family != AF_INET) continue;
        sockaddr_in in{};
        std::memcpy(&in, i->ifa_addr, sizeof(in));
        add(in.sin_addr);
    }
    freeifaddrs(found);
#endif
    return out;
}

// ---------------------------------------------------------------- IPv4 and IPv6 (rendezvous::Endpoint)

using rendezvous::Endpoint;

struct SocketAddress {
    sockaddr_storage storage{};
    socklen_t size = sizeof(sockaddr_storage);
    sockaddr* get() { return reinterpret_cast<sockaddr*>(&storage); }
    const sockaddr* get() const { return reinterpret_cast<const sockaddr*>(&storage); }
};

inline Endpoint endpointOf(const SocketAddress& a) {
    Endpoint e;
    if (a.storage.ss_family == AF_INET) {
        sockaddr_in in{};
        std::memcpy(&in, &a.storage, sizeof(in));
        return Endpoint::v4(ntohl(in.sin_addr.s_addr), ntohs(in.sin_port));
    }
    if (a.storage.ss_family == AF_INET6) {
        sockaddr_in6 in{};
        std::memcpy(&in, &a.storage, sizeof(in));
        std::memcpy(e.ip.data(), &in.sin6_addr, 16);
        e.port = ntohs(in.sin6_port);
    }
    return e;
}

// For a socket of the family: an IPv6 (dual-stack) socket sends to IPv4 as ::ffff:a.b.c.d. An IPv6 address on an IPv4
// socket gives an address nothing can be sent to (size 0).
inline SocketAddress socketAddress(const Endpoint& e, bool v6Socket) {
    SocketAddress a;
    if (v6Socket) {
        sockaddr_in6 in{};
        in.sin6_family = AF_INET6;
        in.sin6_port = htons(e.port);
        std::memcpy(&in.sin6_addr, e.ip.data(), 16);
        std::memcpy(&a.storage, &in, sizeof(in));
        a.size = sizeof(in);
    } else if (e.isV4()) {
        sockaddr_in in{};
        in.sin_family = AF_INET;
        in.sin_port = htons(e.port);
        std::memcpy(&in.sin_addr, e.ip.data() + 12, 4);
        std::memcpy(&a.storage, &in, sizeof(in));
        a.size = sizeof(in);
    } else {
        a.size = 0;
    }
    return a;
}

inline bool isLinkLocal(const Endpoint& e) { return e.ip[0] == 0xFE && (e.ip[1] & 0xC0) == 0x80; }  // fe80::/10: needs an interface, not usable here

// Every address of a host name (or the address itself), in the order the system prefers them (RFC 6724).
inline std::vector<Endpoint> resolve(const std::string& host, uint16_t port) {
    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_DGRAM;
    addrinfo* found = nullptr;
    std::vector<Endpoint> out;
    if (getaddrinfo(host.c_str(), nullptr, &hints, &found) != 0) return out;
    for (const addrinfo* i = found; i; i = i->ai_next) {
        if ((i->ai_family != AF_INET && i->ai_family != AF_INET6) || i->ai_addrlen > sizeof(sockaddr_storage)) continue;
        SocketAddress a;
        std::memcpy(&a.storage, i->ai_addr, i->ai_addrlen);
        Endpoint e = endpointOf(a);
        e.port = port;
        if (!isLinkLocal(e) && std::find(out.begin(), out.end(), e) == out.end()) out.push_back(e);
    }
    freeaddrinfo(found);
    return out;
}

// An address without a name lookup. False: not one.
inline bool parseAddress(const std::string& text, Endpoint& out) {
    in_addr v4{};
    if (inet_pton(AF_INET, text.c_str(), &v4) == 1) {
        out = Endpoint::v4(ntohl(v4.s_addr), out.port);
        return true;
    }
    return inet_pton(AF_INET6, text.c_str(), out.ip.data()) == 1;
}

// "" / "*" / "0.0.0.0" / "::": every interface.
inline bool isEveryInterface(const std::string& address) { return address.empty() || address == "*" || address == "0.0.0.0" || address == "::"; }

// This machine's address on the way to `to`, with port 0. Not valid (all zeros): no route, so the system has no
// connection of that IP version. Nothing is sent.
inline Endpoint localAddressToward(const Endpoint& to) {
    const bool v6 = !to.isV4();
    Socket s(::socket(v6 ? AF_INET6 : AF_INET, SOCK_DGRAM, IPPROTO_UDP));
    const SocketAddress target = socketAddress(to, v6);
    if (!s.ok() || ::connect(s.s, target.get(), target.size) != 0) return {};
    SocketAddress local;
    if (::getsockname(s.s, local.get(), &local.size) != 0) return {};
    Endpoint e = endpointOf(local);
    e.port = 0;
    return isLinkLocal(e) ? Endpoint{} : e;
}
inline bool hasRoute(const Endpoint& to) { return localAddressToward(to) != Endpoint{}; }

}  // namespace me::sockets
