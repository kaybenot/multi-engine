#include "me/net/PortMapping.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <fstream>
#include <sstream>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
using SocketHandle = SOCKET;
constexpr SocketHandle kNoSocket = INVALID_SOCKET;
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
using SocketHandle = int;
constexpr SocketHandle kNoSocket = -1;
#endif

#include "me/core/Log.h"

namespace me {

namespace {

std::mutex g_wakeMutex;
std::condition_variable g_wake;  // removeMapping / the destructor wake the renewal wait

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
bool waitReadable(SocketHandle s, int ms) {
#if defined(_WIN32)
    WSAPOLLFD p{s, POLLRDNORM, 0};
    return WSAPoll(&p, 1, ms) > 0;
#else
    pollfd p{s, POLLIN, 0};
    return ::poll(&p, 1, ms) > 0;
#endif
}

bool waitWritable(SocketHandle s, int ms) {
#if defined(_WIN32)
    WSAPOLLFD p{s, POLLWRNORM, 0};
    return WSAPoll(&p, 1, ms) > 0 && !(p.revents & (POLLERR | POLLHUP));
#else
    pollfd p{s, POLLOUT, 0};
    return ::poll(&p, 1, ms) > 0 && !(p.revents & (POLLERR | POLLHUP));
#endif
}

bool resolveIPv4(const std::string& host, uint16_t port, sockaddr_in& out) {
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

std::string ipv4Text(const in_addr& a) {
    char text[INET_ADDRSTRLEN] = {};
    inet_ntop(AF_INET, &a, text, sizeof(text));
    return text;
}

// Sends a datagram and waits for an answer from the same host, resending with a doubling wait (NAT-PMP: 250 ms, ...).
std::vector<uint8_t> udpExchange(const sockaddr_in& to, const std::vector<uint8_t>& request, int totalMs) {
    Socket s(::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP));
    if (!s.ok()) return {};
    int wait = 250, spent = 0;
    while (spent < totalMs) {
        ::sendto(s.s, reinterpret_cast<const char*>(request.data()), static_cast<int>(request.size()), 0, reinterpret_cast<const sockaddr*>(&to),
                 sizeof(to));
        const int slice = std::min(wait, totalMs - spent);
        const auto started = std::chrono::steady_clock::now();
        while (waitReadable(s.s, std::max(1, slice - static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                                                         std::chrono::steady_clock::now() - started).count())))) {
            uint8_t buffer[1100];
            sockaddr_in from{};
            socklen_t fromSize = sizeof(from);
            const auto n = ::recvfrom(s.s, reinterpret_cast<char*>(buffer), sizeof(buffer), 0, reinterpret_cast<sockaddr*>(&from), &fromSize);
            if (n > 0 && from.sin_addr.s_addr == to.sin_addr.s_addr) return {buffer, buffer + n};
            if (std::chrono::steady_clock::now() - started > std::chrono::milliseconds(slice)) break;
        }
        spent += slice;
        wait *= 2;
    }
    return {};
}

// This machine's address on the way to `to` (the internal client UPnP needs).
std::string localAddressToward(const sockaddr_in& to) {
    Socket s(::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP));
    if (!s.ok() || ::connect(s.s, reinterpret_cast<const sockaddr*>(&to), sizeof(to)) != 0) return {};
    sockaddr_in local{};
    socklen_t size = sizeof(local);
    if (::getsockname(s.s, reinterpret_cast<sockaddr*>(&local), &size) != 0) return {};
    return ipv4Text(local.sin_addr);
}

struct Url {
    std::string host;
    uint16_t port = 80;
    std::string path = "/";
};

bool parseUrl(std::string_view url, Url& out) {
    constexpr std::string_view scheme = "http://";
    if (url.substr(0, scheme.size()) != scheme) return false;
    url.remove_prefix(scheme.size());
    const size_t slash = url.find('/');
    std::string_view authority = url.substr(0, slash);
    out.path = slash == std::string_view::npos ? "/" : std::string(url.substr(slash));
    const size_t colon = authority.rfind(':');
    if (colon != std::string_view::npos) {
        out.port = static_cast<uint16_t>(std::atoi(std::string(authority.substr(colon + 1)).c_str()));
        authority = authority.substr(0, colon);
    }
    out.host = std::string(authority);
    return !out.host.empty() && out.port != 0;
}

// A blocking HTTP/1.1 request with a deadline (UPnP devices speak plain HTTP on the LAN). Returns the status (0: failed).
int httpRequest(const std::string& url, const std::string& method, const std::string& extraHeaders, const std::string& body,
                std::string& response, int timeoutMs) {
    Url u;
    sockaddr_in to{};
    if (!parseUrl(url, u) || !resolveIPv4(u.host, u.port, to)) return 0;
    Socket s(::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP));
    if (!s.ok()) return 0;
#if defined(_WIN32)
    u_long nonBlocking = 1;
    ioctlsocket(s.s, FIONBIO, &nonBlocking);
#else
    // a connect that does not hang: non-blocking until it is done
    const int flags = fcntl(s.s, F_GETFL, 0);
    fcntl(s.s, F_SETFL, flags | O_NONBLOCK);
#endif
    ::connect(s.s, reinterpret_cast<const sockaddr*>(&to), sizeof(to));
    if (!waitWritable(s.s, timeoutMs)) return 0;
    std::ostringstream request;
    request << method << ' ' << u.path << " HTTP/1.1\r\nHost: " << u.host << ':' << u.port << "\r\nConnection: close\r\n"
            << extraHeaders << "Content-Length: " << body.size() << "\r\n\r\n"
            << body;
    const std::string bytes = request.str();
    size_t sent = 0;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    while (sent < bytes.size()) {
        if (!waitWritable(s.s, timeoutMs)) return 0;
#if defined(MSG_NOSIGNAL)
        const auto n = ::send(s.s, bytes.data() + sent, static_cast<int>(bytes.size() - sent), MSG_NOSIGNAL);
#else
        const auto n = ::send(s.s, bytes.data() + sent, static_cast<int>(bytes.size() - sent), 0);
#endif
        if (n <= 0) return 0;
        sent += static_cast<size_t>(n);
    }
    std::string all;
    while (std::chrono::steady_clock::now() < deadline && all.size() < (1u << 20)) {
        const int left = static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now()).count());
        if (!waitReadable(s.s, std::max(1, left))) break;
        char buffer[4096];
        const auto n = ::recv(s.s, buffer, sizeof(buffer), 0);
        if (n <= 0) break;
        all.append(buffer, static_cast<size_t>(n));
    }
    const size_t headerEnd = all.find("\r\n\r\n");
    if (all.compare(0, 5, "HTTP/") != 0 || headerEnd == std::string::npos) return 0;
    const size_t space = all.find(' ');
    const int status = std::atoi(all.c_str() + space + 1);
    std::string head = all.substr(0, headerEnd);
    for (char& c : head) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    response = all.substr(headerEnd + 4);
    if (head.find("transfer-encoding: chunked") != std::string::npos) {  // a few devices answer in chunks
        std::string joined;
        size_t at = 0;
        while (at < response.size()) {
            const size_t lineEnd = response.find("\r\n", at);
            if (lineEnd == std::string::npos) break;
            const size_t size = std::strtoul(response.substr(at, lineEnd - at).c_str(), nullptr, 16);
            if (size == 0) break;
            joined.append(response, lineEnd + 2, size);
            at = lineEnd + 2 + size + 2;
        }
        response = std::move(joined);
    }
    return status;
}

std::string soapCall(const std::string& control, const std::string& service, const std::string& action, const std::string& arguments,
                     std::string& response, int timeoutMs, int* status) {
    const std::string body = "<?xml version=\"1.0\"?>\r\n"
                             "<s:Envelope xmlns:s=\"http://schemas.xmlsoap.org/soap/envelope/\" "
                             "s:encodingStyle=\"http://schemas.xmlsoap.org/soap/encoding/\"><s:Body>"
                             "<u:" + action + " xmlns:u=\"" + service + "\">" + arguments + "</u:" + action + "></s:Body></s:Envelope>\r\n";
    const std::string headers = "Content-Type: text/xml; charset=\"utf-8\"\r\nSOAPAction: \"" + service + "#" + action + "\"\r\n";
    *status = httpRequest(control, "POST", headers, body, response, timeoutMs);
    return response;
}

std::string xmlEscape(const std::string& text) {
    std::string out;
    for (char c : text) {
        if (c == '<') out += "&lt;";
        else if (c == '>') out += "&gt;";
        else if (c == '&') out += "&amp;";
        else out += c;
    }
    return out;
}

}  // namespace

// ---------------------------------------------------------------- the default gateway

std::string defaultGatewayIPv4() {
#if defined(_WIN32)
    ULONG size = 0;
    if (GetIpForwardTable(nullptr, &size, FALSE) != ERROR_INSUFFICIENT_BUFFER) return {};
    std::vector<uint8_t> buffer(size);
    auto* table = reinterpret_cast<MIB_IPFORWARDTABLE*>(buffer.data());
    if (GetIpForwardTable(table, &size, TRUE) != NO_ERROR) return {};
    DWORD bestMetric = ~0u;
    std::string best;
    for (DWORD i = 0; i < table->dwNumEntries; ++i) {
        const MIB_IPFORWARDROW& row = table->table[i];
        if (row.dwForwardDest != 0 || row.dwForwardMask != 0 || row.dwForwardNextHop == 0) continue;
        if (row.dwForwardMetric1 < bestMetric) {
            bestMetric = row.dwForwardMetric1;
            in_addr a;
            a.s_addr = row.dwForwardNextHop;
            best = ipv4Text(a);
        }
    }
    return best;
#elif defined(__linux__)
    std::ifstream routes("/proc/net/route");
    std::string line;
    std::getline(routes, line);  // the header
    while (std::getline(routes, line)) {
        std::istringstream fields(line);
        std::string iface, destination, gateway;
        unsigned flags = 0;
        fields >> iface >> destination >> gateway >> std::hex >> flags;
        if (destination != "00000000" || !(flags & 0x2)) continue;  // RTF_GATEWAY
        in_addr a;
        a.s_addr = static_cast<uint32_t>(std::strtoul(gateway.c_str(), nullptr, 16));  // already in network order
        return ipv4Text(a);
    }
    return {};
#else
    return {};  // macOS: not read yet; UPnP finds the router by itself
#endif
}

// ---------------------------------------------------------------- building blocks

std::vector<uint8_t> PortMapping::natPmpMapRequest(uint16_t internalPort, uint16_t externalPort, uint32_t lifetime) {
    return {0, 1, 0, 0,  // version 0, opcode 1: map UDP, reserved
            static_cast<uint8_t>(internalPort >> 8), static_cast<uint8_t>(internalPort), static_cast<uint8_t>(externalPort >> 8),
            static_cast<uint8_t>(externalPort), static_cast<uint8_t>(lifetime >> 24), static_cast<uint8_t>(lifetime >> 16),
            static_cast<uint8_t>(lifetime >> 8), static_cast<uint8_t>(lifetime)};
}

bool PortMapping::parseNatPmpMap(const uint8_t* d, size_t size, uint16_t& externalPort, uint32_t& lifetime, std::string* error) {
    if (size < 16 || d[0] != 0 || d[1] != 129) {
        if (error) *error = "not a NAT-PMP answer";
        return false;
    }
    const uint16_t result = static_cast<uint16_t>(d[2] << 8 | d[3]);
    if (result != 0) {
        static const char* reasons[] = {"", "unsupported version", "not authorized (turned off on the router)", "network failure",
                                        "out of resources", "unsupported opcode"};
        if (error) *error = std::string("the router refused: ") + (result < 6 ? reasons[result] : "unknown error");
        return false;
    }
    externalPort = static_cast<uint16_t>(d[10] << 8 | d[11]);
    lifetime = static_cast<uint32_t>(d[12]) << 24 | static_cast<uint32_t>(d[13]) << 16 | static_cast<uint32_t>(d[14]) << 8 | d[15];
    return externalPort != 0;
}

bool PortMapping::parseNatPmpAddress(const uint8_t* d, size_t size, std::string& address) {
    if (size < 12 || d[0] != 0 || d[1] != 128 || d[2] != 0 || d[3] != 0) return false;
    in_addr a;
    std::memcpy(&a.s_addr, d + 8, 4);
    address = ipv4Text(a);
    return true;
}

std::string PortMapping::ssdpLocation(std::string_view response) {
    size_t at = 0;
    while (at < response.size()) {
        const size_t end = response.find("\r\n", at);
        const std::string_view line = response.substr(at, end == std::string_view::npos ? std::string_view::npos : end - at);
        if (line.size() > 9) {
            std::string key(line.substr(0, 9));
            for (char& c : key) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            if (key == "location:") {
                std::string_view value = line.substr(9);
                while (!value.empty() && value.front() == ' ') value.remove_prefix(1);
                while (!value.empty() && value.back() == ' ') value.remove_suffix(1);
                return std::string(value);
            }
        }
        if (end == std::string_view::npos) break;
        at = end + 2;
    }
    return {};
}

std::string PortMapping::xmlValue(std::string_view xml, std::string_view name) {
    // <name>, <prefix:name> or with attributes; good enough for the small documents routers send
    size_t at = 0;
    while ((at = xml.find('<', at)) != std::string_view::npos) {
        const size_t close = xml.find('>', at);
        if (close == std::string_view::npos) return {};
        std::string_view tag = xml.substr(at + 1, close - at - 1);
        if (!tag.empty() && tag.front() != '/') {
            tag = tag.substr(0, tag.find_first_of(" \t\r\n/"));
            const size_t colon = tag.find(':');
            if ((colon == std::string_view::npos ? tag : tag.substr(colon + 1)) == name && xml[close - 1] != '/') {
                const size_t end = xml.find("</", close + 1);
                if (end == std::string_view::npos) return {};
                std::string_view value = xml.substr(close + 1, end - close - 1);
                while (!value.empty() && std::isspace(static_cast<unsigned char>(value.front()))) value.remove_prefix(1);
                while (!value.empty() && std::isspace(static_cast<unsigned char>(value.back()))) value.remove_suffix(1);
                return std::string(value);
            }
        }
        at = close + 1;
    }
    return {};
}

bool PortMapping::findWanService(std::string_view description, std::string_view descriptionUrl, std::string& controlUrl,
                                 std::string& serviceType) {
    for (const char* wanted : {"urn:schemas-upnp-org:service:WANIPConnection:2", "urn:schemas-upnp-org:service:WANIPConnection:1",
                               "urn:schemas-upnp-org:service:WANPPPConnection:1"}) {
        size_t at = 0;
        while ((at = description.find("<service>", at)) != std::string_view::npos) {
            const size_t end = description.find("</service>", at);
            if (end == std::string_view::npos) break;
            const std::string_view block = description.substr(at, end - at);
            at = end;
            if (xmlValue(block, "serviceType") != wanted) continue;
            std::string control = xmlValue(block, "controlURL");
            if (control.empty()) continue;
            if (control.compare(0, 7, "http://") != 0) {  // relative: against URLBase or the description's URL
                std::string base = xmlValue(description, "URLBase");
                if (base.empty()) base = std::string(descriptionUrl);
                Url u;
                if (!parseUrl(base, u)) return false;
                if (control.front() != '/') control = "/" + control;
                control = "http://" + u.host + ":" + std::to_string(u.port) + control;
            }
            controlUrl = control;
            serviceType = wanted;
            return true;
        }
    }
    return false;
}

// ---------------------------------------------------------------- the worker

PortMapping::PortMapping(PortMappingOptions options) : options_(std::move(options)) {
    worker_ = std::thread([this] { run(); });
}

PortMapping::~PortMapping() {
    stop_ = true;
    g_wake.notify_all();
    if (worker_.joinable()) worker_.join();
}

PortMappingResult PortMapping::result() const {
    std::lock_guard lock(mutex_);
    return result_;
}

void PortMapping::run() {
    [[maybe_unused]] NetInit init;
    PortMappingResult r;
    std::string errors;
    bool mapped = false;
    if (options_.natPmp) {
        mapped = tryNatPmp(r);
        if (!mapped) errors = "NAT-PMP: " + r.error;
    }
    if (!mapped && options_.upnp && !stop_) {
        r = PortMappingResult{};
        mapped = tryUpnp(r);
        if (!mapped) errors += (errors.empty() ? "" : "; ") + std::string("UPnP: ") + r.error;
    }
    if (!mapped) r.error = errors;
    r.ok = mapped;
    {
        std::lock_guard lock(mutex_);
        result_ = r;
    }
    done_ = true;
    if (!mapped) return;
    // keep it: renew at half its life until stopped, then remove it
    const auto half = std::chrono::seconds(std::max<uint32_t>(30, options_.lifetimeSeconds / 2));
    while (!stop_) {
        std::unique_lock lock(g_wakeMutex);
        if (g_wake.wait_for(lock, half, [this] { return stop_.load(); })) break;
        lock.unlock();
        PortMappingResult again;
        const bool ok = r.method == "NAT-PMP" ? tryNatPmp(again) : tryUpnp(again);
        if (!ok) logWarn("port mapping: renewing failed ({})", again.error);
    }
    removeMapping();
}

bool PortMapping::tryNatPmp(PortMappingResult& out) {
    gateway_ = options_.gateway ? *options_.gateway : defaultGatewayIPv4();
    sockaddr_in to{};
    if (gateway_.empty() || !resolveIPv4(gateway_, options_.natPmpPort, to)) {
        out.error = "no default gateway";
        return false;
    }
    const std::vector<uint8_t> answer = udpExchange(to, natPmpMapRequest(options_.port, options_.port, options_.lifetimeSeconds), options_.timeoutMs);
    if (answer.empty()) {
        out.error = "the router did not answer";
        return false;
    }
    uint32_t lifetime = 0;
    if (!parseNatPmpMap(answer.data(), answer.size(), out.externalPort, lifetime, &out.error)) return false;
    const std::vector<uint8_t> address = udpExchange(to, {0, 0}, std::min(options_.timeoutMs, 1000));
    if (!address.empty()) parseNatPmpAddress(address.data(), address.size(), out.externalAddress);
    out.method = "NAT-PMP";
    return true;
}

bool PortMapping::tryUpnp(PortMappingResult& out) {
    std::string location = options_.upnpLocation ? *options_.upnpLocation : std::string();
    if (location.empty()) {
        // SSDP: ask the LAN for an internet gateway device
        Socket s(::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP));
        sockaddr_in group{};
        if (!s.ok() || !resolveIPv4("239.255.255.250", 1900, group)) {
            out.error = "no UDP socket";
            return false;
        }
        for (const char* target : {"urn:schemas-upnp-org:device:InternetGatewayDevice:1", "urn:schemas-upnp-org:device:InternetGatewayDevice:2"}) {
            const std::string search = std::string("M-SEARCH * HTTP/1.1\r\nHOST: 239.255.255.250:1900\r\nMAN: \"ssdp:discover\"\r\nMX: 2\r\nST: ") +
                                       target + "\r\n\r\n";
            ::sendto(s.s, search.data(), static_cast<int>(search.size()), 0, reinterpret_cast<const sockaddr*>(&group), sizeof(group));
        }
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(options_.timeoutMs);
        while (location.empty() && std::chrono::steady_clock::now() < deadline) {
            const int left = static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now()).count());
            if (!waitReadable(s.s, std::max(1, left))) break;
            char buffer[2048];
            const auto n = ::recv(s.s, buffer, sizeof(buffer) - 1, 0);
            if (n > 0) location = ssdpLocation(std::string_view(buffer, static_cast<size_t>(n)));
        }
        if (location.empty()) {
            out.error = "no router answered the search (UPnP off?)";
            return false;
        }
    }
    std::string description;
    if (httpRequest(location, "GET", "", "", description, options_.timeoutMs) != 200) {
        out.error = "cannot read the router's description at " + location;
        return false;
    }
    if (!findWanService(description, location, upnpControl_, upnpService_)) {
        out.error = "the router has no WAN connection service";
        return false;
    }
    Url control;
    sockaddr_in to{};
    parseUrl(upnpControl_, control);
    const std::string internal = resolveIPv4(control.host, control.port, to) ? localAddressToward(to) : std::string();
    if (internal.empty()) {
        out.error = "cannot tell this machine's address on the LAN";
        return false;
    }
    const std::string port = std::to_string(options_.port);
    const std::string arguments = "<NewRemoteHost></NewRemoteHost><NewExternalPort>" + port + "</NewExternalPort><NewProtocol>UDP</NewProtocol>"
                                  "<NewInternalPort>" + port + "</NewInternalPort><NewInternalClient>" + internal + "</NewInternalClient>"
                                  "<NewEnabled>1</NewEnabled><NewPortMappingDescription>" + xmlEscape(options_.description) +
                                  "</NewPortMappingDescription><NewLeaseDuration>" + std::to_string(options_.lifetimeSeconds) +
                                  "</NewLeaseDuration>";
    std::string response;
    int status = 0;
    soapCall(upnpControl_, upnpService_, "AddPortMapping", arguments, response, options_.timeoutMs, &status);
    if (status != 200) {
        const std::string why = xmlValue(response, "errorDescription");
        out.error = "the router refused the mapping" + (why.empty() ? std::string() : " (" + why + ")");
        return false;
    }
    soapCall(upnpControl_, upnpService_, "GetExternalIPAddress", "", response, options_.timeoutMs, &status);
    if (status == 200) out.externalAddress = xmlValue(response, "NewExternalIPAddress");
    out.externalPort = options_.port;
    out.method = "UPnP";
    return true;
}

void PortMapping::removeMapping() {
    PortMappingResult r = result();
    if (!r.ok) return;
    if (r.method == "NAT-PMP") {
        sockaddr_in to{};
        if (resolveIPv4(gateway_, options_.natPmpPort, to)) udpExchange(to, natPmpMapRequest(options_.port, 0, 0), 500);  // lifetime 0: remove
    } else {
        std::string response;
        int status = 0;
        soapCall(upnpControl_, upnpService_, "DeletePortMapping",
                 "<NewRemoteHost></NewRemoteHost><NewExternalPort>" + std::to_string(r.externalPort) + "</NewExternalPort><NewProtocol>UDP</NewProtocol>",
                 response, 1000, &status);
    }
}

}  // namespace me
