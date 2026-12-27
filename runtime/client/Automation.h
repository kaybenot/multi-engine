#pragma once
// The automation channel of a game client started with --automation <file> (docs/design/agent-mode.md): a small HTTP
// endpoint on 127.0.0.1 (any free port) that the editor's build_client_* tools for AI assistants talk to. The file
// gets the port and a random token; every request must carry the token. Requests are JSON {"op": ..., ...}:
//   status                       what runs (connected, map, frame rate, background, the simulated devices)
//   input   {action, mode, x, y, seconds}          an input action held / pressed / released (like play_input)
//   pointer {action, x, y, pixels, button, toX, toY, steps, dy}   the simulated mouse (like play_pointer)
//   screenshot {maxWidth}        the last frame as PNG (base64), drawn offscreen (--background)
//   series {folder, frames, step}   the next frames (120), one after another, as <folder>/0000.ppm... Meanwhile every frame counts as
//                                `step` seconds of the game (1/60), however long it takes to save: motion and flicker as a player
//                                would see them. Answers at once; status has "series": {done, frames, error}
//   ...and the operations of packages (ClientAutomation.h; me.ui: ui_status, ui_interact, ui_events).
// "player": N in a request: that one of the people on this screen (LocalPlayers; 0, the first, without it). A pointer's
// place is then in that player's part of the screen.
// They run on the client's main thread between frames; the connection waits for the answer. Without --automation
// nothing of this exists: no socket, no thread.
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "me/net/HttpServer.h"

namespace me {

class ClientHost;
class GameSession;
namespace render {
class AppWindow;
}

// The process works in the background (--background): below-normal priority, no error message boxes of the OS, and
// ME_BACKGROUND=1 for whatever reads it (the audio engine starts silent).
void prepareBackgroundProcess();

class ClientAutomation {
public:
    ~ClientAutomation();
    // Listens and writes `discoveryFile` ({port, token, pid}). False and `error` when it cannot.
    bool start(const std::filesystem::path& discoveryFile, bool background, std::string* error);
    void stop();
    bool running() const { return http_.running(); }

    // Main thread, before the frame: runs the waiting requests (view: the game view's size in pointer pixels).
    void pump(GameSession& session, float viewWidth, float viewHeight, double fps);
    // Main thread, after the frame was submitted: screenshots read it.
    void afterFrame(render::AppWindow& app);
    // How many seconds of the game the next frame counts as while a series of pictures is taken; 0: as long as it takes.
    float seriesStep() const { return series_.done < series_.frames ? series_.step : 0.0f; }

private:
    struct Request {
        nlohmann::json body;
        nlohmann::json answer;
        int status = 200;
        bool done = false;
    };
    void handle(const HttpRequest& req, HttpConnection& conn);
    nlohmann::json run(const nlohmann::json& body, GameSession& session, float viewWidth, float viewHeight, double fps, bool& later);

    HttpServer http_;
    std::string token_;
    std::filesystem::path file_;
    bool background_ = false;
    std::mutex mutex_;
    std::condition_variable cv_;
    std::deque<std::shared_ptr<Request>> queue_;
    std::vector<std::shared_ptr<Request>> shots_;  // waiting for the frame to be read
    struct Series {  // main thread
        std::filesystem::path folder;
        int frames = 0, done = 0;
        float step = 0.0f;
        std::string error;
    } series_;
    void saveSeries(render::AppWindow& app);
};

}  // namespace me
