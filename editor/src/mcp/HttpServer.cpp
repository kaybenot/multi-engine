#include "HttpServer.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstring>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
using SocketHandle = SOCKET;
constexpr SocketHandle kNoSocket = INVALID_SOCKET;
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
using SocketHandle = int;
constexpr SocketHandle kNoSocket = -1;
#endif

namespace me::editor::mcp {

namespace {

constexpr size_t kMaxHeader = 64 * 1024;
constexpr size_t kMaxBody = 32 * 1024 * 1024;

void closeSocket(SocketHandle s) {
    if (s == kNoSocket) return;
#ifdef _WIN32
    closesocket(s);
#else
    ::close(s);
#endif
}

void shutdownSocket(SocketHandle s) {
    if (s == kNoSocket) return;
#ifdef _WIN32
    ::shutdown(s, SD_BOTH);
#else
    ::shutdown(s, SHUT_RDWR);
#endif
}

// Waits up to `ms` until `s` can be read (or accepted from): > 0 ready, 0 timeout, < 0 error.
// Blocking accept() / recv() are never left waiting on their own: on some Windows setups (network
// filter drivers) closing or shutting down the socket from another thread does not wake them.
int waitReadable(SocketHandle s, int ms) {
#ifdef _WIN32
    WSAPOLLFD p{s, POLLRDNORM, 0};
    return WSAPoll(&p, 1, ms);
#else
    pollfd p{s, POLLIN, 0};
    return ::poll(&p, 1, ms);
#endif
}

bool sendAll(SocketHandle s, const char* data, size_t size) {
    while (size > 0) {
        const int chunk = static_cast<int>(std::min<size_t>(size, 1 << 20));
#ifdef _WIN32
        const int sent = ::send(s, data, chunk, 0);
#else
        const int sent = static_cast<int>(::send(s, data, static_cast<size_t>(chunk), MSG_NOSIGNAL));
#endif
        if (sent <= 0) return false;
        data += sent;
        size -= static_cast<size_t>(sent);
    }
    return true;
}

const char* statusText(int status) {
    switch (status) {
        case 200: return "OK";
        case 202: return "Accepted";
        case 204: return "No Content";
        case 400: return "Bad Request";
        case 403: return "Forbidden";
        case 404: return "Not Found";
        case 405: return "Method Not Allowed";
        case 406: return "Not Acceptable";
        case 411: return "Length Required";
        case 413: return "Payload Too Large";
        case 415: return "Unsupported Media Type";
        case 500: return "Internal Server Error";
        case 503: return "Service Unavailable";
        default: return "Status";
    }
}

std::string lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

std::string trim(const std::string& s) {
    size_t a = 0, b = s.size();
    while (a < b && (s[a] == ' ' || s[a] == '\t')) ++a;
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r')) --b;
    return s.substr(a, b - a);
}

#ifdef _WIN32
struct WinsockInit {
    bool ok = false;
    WinsockInit() {
        WSADATA data;
        ok = WSAStartup(MAKEWORD(2, 2), &data) == 0;
    }
    ~WinsockInit() {
        if (ok) WSACleanup();
    }
};
#endif

}  // namespace

struct HttpServer::Client final : HttpConnection {
    HttpServer* server = nullptr;
    SocketHandle socket = kNoSocket;
    std::thread thread;
    std::atomic<bool> done{false};
    bool keepAlive = true;
    bool responded = false;
    bool streaming = false;
    std::string buffer;  // received, not yet used

    void respond(const HttpResponse& r) override {
        if (responded) return;
        responded = true;
        std::string head = "HTTP/1.1 " + std::to_string(r.status) + " " + statusText(r.status) + "\r\n";
        if (!r.body.empty() || r.status == 200) head += "Content-Type: " + r.contentType + "\r\n";
        head += "Content-Length: " + std::to_string(r.body.size()) + "\r\n";
        for (const auto& [k, v] : r.headers) head += k + ": " + v + "\r\n";
        head += keepAlive ? "Connection: keep-alive\r\n\r\n" : "Connection: close\r\n\r\n";
        if (!sendAll(socket, head.data(), head.size()) || !sendAll(socket, r.body.data(), r.body.size())) keepAlive = false;
    }
    bool beginStream(const std::string& contentType, const std::vector<std::pair<std::string, std::string>>& headers) override {
        if (responded) return false;
        responded = true;
        streaming = true;
        keepAlive = false;  // the stream ends with the connection
        std::string head = "HTTP/1.1 200 OK\r\nContent-Type: " + contentType + "\r\nCache-Control: no-cache\r\nConnection: close\r\n";
        for (const auto& [k, v] : headers) head += k + ": " + v + "\r\n";
        head += "\r\n";
        return sendAll(socket, head.data(), head.size());
    }
    bool write(const std::string& data) override { return streaming && sendAll(socket, data.data(), data.size()); }
    bool stopping() const override { return !server->running_.load(); }

    // recv() that gives up when the server stops (see waitReadable()).
    int receive(char* data, int size) {
        while (!stopping()) {
            const int ready = waitReadable(socket, 100);
            if (ready < 0) return -1;
            if (ready > 0) return static_cast<int>(::recv(socket, data, size, 0));
        }
        return -1;
    }
    // Reads until `buffer` holds `n` bytes. False: connection closed / error / server stopping.
    bool fill(size_t n) {
        char chunk[16384];
        while (buffer.size() < n) {
            const int got = receive(chunk, sizeof(chunk));
            if (got <= 0) return false;
            buffer.append(chunk, static_cast<size_t>(got));
        }
        return true;
    }
    // Reads the next request. False: no more requests on this connection.
    bool readRequest(HttpRequest& req, int& errorStatus) {
        errorStatus = 0;
        size_t headerEnd;
        char chunk[16384];
        while ((headerEnd = buffer.find("\r\n\r\n")) == std::string::npos) {
            if (buffer.size() > kMaxHeader) {
                errorStatus = 400;
                return false;
            }
            const int got = receive(chunk, sizeof(chunk));
            if (got <= 0) return false;
            buffer.append(chunk, static_cast<size_t>(got));
        }
        const std::string head = buffer.substr(0, headerEnd);
        buffer.erase(0, headerEnd + 4);
        size_t lineEnd = head.find("\r\n");
        const std::string requestLine = head.substr(0, lineEnd);
        const size_t sp1 = requestLine.find(' ');
        const size_t sp2 = requestLine.find(' ', sp1 + 1);
        if (sp1 == std::string::npos || sp2 == std::string::npos) {
            errorStatus = 400;
            return false;
        }
        req = {};
        req.method = requestLine.substr(0, sp1);
        req.path = requestLine.substr(sp1 + 1, sp2 - sp1 - 1);
        if (const size_t q = req.path.find('?'); q != std::string::npos) req.path.resize(q);
        const bool http10 = requestLine.compare(sp2 + 1, std::string::npos, "HTTP/1.0") == 0;
        size_t pos = lineEnd == std::string::npos ? head.size() : lineEnd + 2;
        while (pos < head.size()) {
            size_t end = head.find("\r\n", pos);
            if (end == std::string::npos) end = head.size();
            const std::string line = head.substr(pos, end - pos);
            if (const size_t colon = line.find(':'); colon != std::string::npos)
                req.headers[lower(trim(line.substr(0, colon)))] = trim(line.substr(colon + 1));
            pos = end + 2;
        }
        const std::string connection = lower(req.header("connection"));
        keepAlive = http10 ? connection == "keep-alive" : connection != "close";
        if (lower(req.header("transfer-encoding")).find("chunked") != std::string::npos) {
            errorStatus = 411;  // MCP clients send Content-Length
            return false;
        }
        size_t length = 0;
        if (std::string cl = req.header("content-length"); !cl.empty()) {
            try {
                length = static_cast<size_t>(std::stoull(cl));
            } catch (...) {
                errorStatus = 400;
                return false;
            }
        }
        if (length > kMaxBody) {
            errorStatus = 413;
            return false;
        }
        if (!fill(length)) return false;
        req.body = buffer.substr(0, length);
        buffer.erase(0, length);
        return true;
    }
};

HttpServer::HttpServer() : listenSocket_(static_cast<uint64_t>(kNoSocket)) {}

HttpServer::~HttpServer() { stop(); }

bool HttpServer::start(uint16_t port, Handler handler, std::string* error) {
    stop();
#ifdef _WIN32
    static WinsockInit winsock;
    if (!winsock.ok) {
        if (error) *error = "Winsock could not start";
        return false;
    }
#endif
    SocketHandle s = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == kNoSocket) {
        if (error) *error = "cannot create a socket";
        return false;
    }
#ifdef _WIN32
    // no SO_REUSEADDR on Windows (it would let two editors share the port): exclusive instead
    BOOL exclusive = TRUE;
    setsockopt(s, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&exclusive), sizeof(exclusive));
#else
    int reuse = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));
#endif
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);  // this computer only
    addr.sin_port = htons(port);
    if (::bind(s, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
        if (error) *error = "port " + std::to_string(port) + " is in use (another editor or program)";
        closeSocket(s);
        return false;
    }
    if (::listen(s, 16) != 0) {
        if (error) *error = "cannot listen";
        closeSocket(s);
        return false;
    }
    sockaddr_in bound{};
#ifdef _WIN32
    int len = sizeof(bound);
#else
    socklen_t len = sizeof(bound);
#endif
    getsockname(s, reinterpret_cast<sockaddr*>(&bound), &len);
    port_ = ntohs(bound.sin_port);
    listenSocket_ = static_cast<uint64_t>(s);
    handler_ = std::move(handler);
    running_ = true;
    acceptThread_ = std::thread([this] { acceptLoop(); });
    return true;
}

void HttpServer::stop() {
    if (!running_.exchange(false)) {
        if (acceptThread_.joinable()) acceptThread_.join();
        return;
    }
    // the accept loop sees running_ within its poll timeout; the socket is closed only after it
    // is done with it (closing it under a blocked accept() does not wake it on every Windows setup)
    if (acceptThread_.joinable()) acceptThread_.join();
    closeSocket(static_cast<SocketHandle>(listenSocket_));
    listenSocket_ = static_cast<uint64_t>(kNoSocket);
    {
        std::lock_guard lock(clientsMutex_);
        for (auto& c : clients_) shutdownSocket(c->socket);  // unblocks recv()
    }
    notifyAll();  // wakes streams
    reapClients(true);
}

void HttpServer::notifyAll() {
    {
        std::lock_guard lock(waitMutex_);
        ++notifyCount_;
    }
    waitCv_.notify_all();
}

void HttpServer::wait(int ms) {
    std::unique_lock lock(waitMutex_);
    const uint64_t seen = notifyCount_;
    waitCv_.wait_for(lock, std::chrono::milliseconds(ms), [&] { return notifyCount_ != seen || !running_.load(); });
}

void HttpServer::acceptLoop() {
    const auto listen = static_cast<SocketHandle>(listenSocket_);
    while (running_.load()) {
        const int ready = waitReadable(listen, 100);  // stop() is seen within 100 ms
        if (ready == 0) continue;
        if (ready < 0) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            continue;
        }
        sockaddr_in from{};
#ifdef _WIN32
        int len = sizeof(from);
#else
        socklen_t len = sizeof(from);
#endif
        const SocketHandle s = ::accept(listen, reinterpret_cast<sockaddr*>(&from), &len);
        if (s == kNoSocket) {
            if (!running_.load()) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            continue;
        }
        int noDelay = 1;
        setsockopt(s, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&noDelay), sizeof(noDelay));
        auto client = std::make_shared<Client>();
        client->server = this;
        client->socket = s;
        {
            std::lock_guard lock(clientsMutex_);
            clients_.push_back(client);
        }
        client->thread = std::thread([this, client] { serve(client); });
        reapClients(false);
    }
}

void HttpServer::serve(const std::shared_ptr<Client>& client) {
    while (running_.load()) {
        HttpRequest req;
        int errorStatus = 0;
        if (!client->readRequest(req, errorStatus)) {
            if (errorStatus) {
                client->keepAlive = false;
                client->responded = false;
                client->respond({.status = errorStatus, .contentType = "text/plain", .body = statusText(errorStatus)});
            }
            break;
        }
        client->responded = false;
        client->streaming = false;
        try {
            handler_(req, *client);
        } catch (const std::exception& e) {
            if (!client->responded) client->respond({.status = 500, .contentType = "text/plain", .body = e.what()});
        }
        if (!client->responded) client->respond({.status = 500, .contentType = "text/plain", .body = "no response"});
        if (!client->keepAlive) break;
    }
    shutdownSocket(client->socket);
    closeSocket(client->socket);
    client->socket = kNoSocket;
    client->done = true;
}

void HttpServer::reapClients(bool all) {
    std::vector<std::shared_ptr<Client>> finished;
    {
        std::lock_guard lock(clientsMutex_);
        for (auto it = clients_.begin(); it != clients_.end();) {
            if (all || (*it)->done.load()) {
                finished.push_back(*it);
                it = clients_.erase(it);
            } else {
                ++it;
            }
        }
    }
    for (auto& c : finished)
        if (c->thread.joinable()) {
            if (c->thread.get_id() == std::this_thread::get_id()) c->thread.detach();
            else c->thread.join();
        }
}

}  // namespace me::editor::mcp
