#include "me/net/TransportProvider.h"

#include <unordered_map>
#include <utility>

namespace me {

ITransportProvider* transportProviderFor(const std::vector<ITransportProvider*>& providers, std::string_view address) {
    const auto colon = address.find(':');
    if (colon == std::string_view::npos) return nullptr;
    for (ITransportProvider* provider : providers)
        if (provider && provider->scheme() == address.substr(0, colon)) return provider;
    return nullptr;
}

namespace {

class MergedTransport final : public ITransport {
public:
    explicit MergedTransport(std::vector<std::unique_ptr<ITransport>> parts) {
        for (auto& part : parts) parts_.push_back({std::move(part), {}});
    }

    void send(ConnectionId connection, Channel channel, std::span<const uint8_t> data) override {
        if (const Link* link = find(connection)) parts_[link->part].transport->send(link->id, channel, data);
    }

    bool poll(NetEvent& out) override {
        for (size_t i = 0; i < parts_.size(); ++i) {
            Part& part = parts_[i];
            while (part.transport->poll(out)) {
                const ConnectionId inner = out.connection;
                if (out.type == NetEvent::Type::Connected) {
                    const ConnectionId id = nextId_++;
                    part.ids[inner] = id;
                    links_[id] = {i, inner};
                }
                const auto known = part.ids.find(inner);
                if (known == part.ids.end()) continue;  // closed by the server already
                out.connection = known->second;
                if (out.type == NetEvent::Type::Disconnected) forget(known->second);
                return true;
            }
        }
        return false;
    }

    void disconnect(ConnectionId connection) override {
        const Link* link = find(connection);
        if (!link) return;
        const Link copy = *link;
        forget(connection);  // the id may be used again by the part; JoinedTransport reports the end itself
        parts_[copy.part].transport->disconnect(copy.id);
    }

    void update() override {
        for (Part& part : parts_) part.transport->update();
    }
    void flush() override {
        for (Part& part : parts_) part.transport->flush();
    }

    bool stats(ConnectionId connection, TransportStats& out) const override {
        const auto it = links_.find(connection);
        return it != links_.end() && parts_[it->second.part].transport->stats(it->second.id, out);
    }

    bool reach(TransportReach& out) const override {
        bool any = false;
        for (const Part& part : parts_) {
            TransportReach one;
            if (!part.transport->reach(one)) continue;
            any = true;
            if (out.publicAddress.empty()) out.publicAddress = one.publicAddress;
            if (out.joinCode.empty()) out.joinCode = one.joinCode;
            if (out.platformAddress.empty()) out.platformAddress = one.platformAddress;
        }
        return any;
    }

private:
    struct Part {
        std::unique_ptr<ITransport> transport;
        std::unordered_map<ConnectionId, ConnectionId> ids;  // the part's id -> ours
    };
    struct Link {
        size_t part = 0;
        ConnectionId id = 0;
    };
    const Link* find(ConnectionId connection) const {
        const auto it = links_.find(connection);
        return it == links_.end() ? nullptr : &it->second;
    }
    void forget(ConnectionId connection) {
        const auto it = links_.find(connection);
        if (it == links_.end()) return;
        parts_[it->second.part].ids.erase(it->second.id);
        links_.erase(it);
    }

    std::vector<Part> parts_;
    std::unordered_map<ConnectionId, Link> links_;
    ConnectionId nextId_ = 1;
};

}  // namespace

std::unique_ptr<ITransport> mergeServerTransports(std::vector<std::unique_ptr<ITransport>> parts) {
    std::erase(parts, nullptr);
    if (parts.empty()) return nullptr;
    if (parts.size() == 1) return std::move(parts.front());
    return std::make_unique<MergedTransport>(std::move(parts));
}

}  // namespace me
