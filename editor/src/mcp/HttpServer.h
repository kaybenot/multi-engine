#pragma once
// A small HTTP/1.1 server for the editor's MCP endpoint: localhost only, one thread per
// connection, keep-alive, Content-Length bodies, and streamed responses (Server-Sent Events).
// Not a general web server: it serves a few local programs (AI assistants), nothing more.
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace me::editor::mcp {

struct HttpRequest {
    std::string method;  // "GET", "POST", ...
    std::string path;    // without the query
    std::map<std::string, std::string> headers;  // keys in lower case
    std::string body;
    std::string header(const std::string& lowerName) const {
        auto it = headers.find(lowerName);
        return it == headers.end() ? std::string() : it->second;
    }
};

struct HttpResponse {
    int status = 200;
    std::string contentType = "application/json";
    std::string body;
    std::vector<std::pair<std::string, std::string>> headers;
};

// One client connection, given to the handler for each request.
class HttpConnection {
public:
    virtual ~HttpConnection() = default;
    virtual void respond(const HttpResponse& response) = 0;
    // A streamed answer (text/event-stream): headers now, then write() until the handler returns.
    virtual bool beginStream(const std::string& contentType, const std::vector<std::pair<std::string, std::string>>& headers) = 0;
    virtual bool write(const std::string& data) = 0;  // false: the client went away
    virtual bool stopping() const = 0;                // the server is shutting down
};

class HttpServer {
public:
    using Handler = std::function<void(const HttpRequest&, HttpConnection&)>;

    HttpServer();
    ~HttpServer();
    HttpServer(const HttpServer&) = delete;
    HttpServer& operator=(const HttpServer&) = delete;

    // Listens on 127.0.0.1:port (port 0 = any free one). False and `error` when it cannot.
    bool start(uint16_t port, Handler handler, std::string* error);
    // Closes the listening socket and every connection, waits for their threads.
    void stop();
    bool running() const { return running_.load(); }
    uint16_t port() const { return port_; }
    // Wakes streaming handlers that wait (they check their own state).
    void notifyAll();
    // Streaming handlers wait here (up to `ms`) for notifyAll() or stop().
    void wait(int ms);

private:
    struct Client;
    void acceptLoop();
    void serve(const std::shared_ptr<Client>& client);
    void reapClients(bool all);

    std::atomic<bool> running_{false};
    uint64_t listenSocket_;
    uint16_t port_ = 0;
    Handler handler_;
    std::thread acceptThread_;
    std::mutex clientsMutex_;
    std::vector<std::shared_ptr<Client>> clients_;
    std::mutex waitMutex_;
    std::condition_variable waitCv_;
    uint64_t notifyCount_ = 0;
};

}  // namespace me::editor::mcp
