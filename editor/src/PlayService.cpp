#include "PlayService.h"

#include <algorithm>

#include "me/editor/I18n.h"
#include "me/replication/ClientHost.h"
#include "me/runtime/Session.h"

namespace me::editor {

bool PlayService::start(IGameModule& module, const PackageSet* packages) {
    if (session_) return true;
    session_ = std::make_unique<PlaySession>(module, settings_, packages);
    const auto run = [this] {
        if (!session_->start()) session_.reset();
    };
    const bool ok = guard_ ? guard_("Play", run) : (run(), true);
    if (!ok || !session_) {
        session_.reset();
        return false;
    }
    setSessionControl(session_.get());  // Session.StartLocal / Connect / Leave of the test clients
    paused_ = false;
    // Like a real game: the Scene view and the Hierarchy show the first client's world (the server world is one
    // click away).
    viewed_ = session_->clientCount() > 0 ? 1 : 0;
    return true;
}

void PlayService::stop() {
    if (!session_) return;
    setSessionControl(nullptr);
    if (guard_) guard_("Stop", [this] { session_.reset(); });
    session_.reset();
}

bool PlayService::advance(float dt) {
    if (!session_ || (paused_ && !stepOnce_)) return true;
    const float step = stepOnce_ ? 1.0f / 60.0f : dt * timeScale_;
    const auto run = [&] { session_->update(std::min(step, 0.1f)); };
    // Game code (C++ modules, C# is guarded on its side) failing in play mode stops play mode instead of the editor.
    if (guard_ ? !guard_("Play mode", run) : (run(), false)) return false;
    stepOnce_ = false;
    return true;
}

World* PlayService::world(int index) {
    if (!session_) return nullptr;
    if (index == 0) {
        MapInstance* instance = viewedInstance();
        return instance ? &instance->world() : nullptr;
    }
    if (index - 1 < session_->clientCount()) return &session_->client(index - 1).world();
    return nullptr;
}

ClientHost* PlayService::client(int index) {
    if (!session_ || index <= 0 || index - 1 >= session_->clientCount()) return nullptr;
    return &session_->client(index - 1);
}

std::string PlayService::worldName(int index) {
    if (index == 0) {
        MapInstance* viewedOne = viewedInstance();
        return viewedOne ? trf("Server: {}", viewedOne->name()) : std::string(tr("Server"));
    }
    ClientHost* c = client(index);
    return c ? trf("Client {} (player {})", index - 1, c->id()) : std::string("?");
}

MapInstance* PlayService::viewedInstance() {
    if (!session_) return nullptr;
    ServerHost& server = session_->server();
    if (MapInstance* chosen = server.instance(viewedInstance_)) return chosen;
    MapInstance* first = server.defaultInstance();  // the chosen one was closed (or none chosen yet)
    viewedInstance_ = first ? first->id() : kNoMapInstance;
    return first;
}

void PlayService::defaultsFor(GameType type) {
    if (type != GameType::Singleplayer) return;
    settings_.clientCount = 1;  // the player
    settings_.network = {};     // an in-memory network: no lag, no loss
}

void PlayService::removeLastClient() {
    if (!session_ || session_->clientCount() == 0) return;
    inputClient_ = nullptr;
    for (int i = 0; i < session_->clientCount(); ++i) session_->setScreenInput(i, nullptr);
    session_->removeClient(session_->clientCount() - 1);
    view(std::min(viewed_, session_->clientCount()));
}

}  // namespace me::editor
