#include "Automation.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <random>
#include <stdexcept>

#include <SDL3/SDL_iostream.h>
#include <SDL3/SDL_surface.h>

#include "me/core/Input.h"
#include "me/core/Log.h"
#include "me/render/AppWindow.h"
#include "me/replication/ClientAutomation.h"
#include "me/replication/ClientHost.h"
#include "me/runtime/GameSession.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <process.h>
#define ME_PID _getpid()
#else
#include <cstdlib>
#include <unistd.h>
#define ME_PID getpid()
#endif

namespace me {

using nlohmann::json;

namespace {

std::string base64(const std::string& data) {
    static const char* chars = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve((data.size() + 2) / 3 * 4);
    size_t i = 0;
    for (; i + 2 < data.size(); i += 3) {
        const uint32_t v = (static_cast<uint8_t>(data[i]) << 16) | (static_cast<uint8_t>(data[i + 1]) << 8) | static_cast<uint8_t>(data[i + 2]);
        out += chars[(v >> 18) & 63];
        out += chars[(v >> 12) & 63];
        out += chars[(v >> 6) & 63];
        out += chars[v & 63];
    }
    if (i < data.size()) {
        uint32_t v = static_cast<uint8_t>(data[i]) << 16;
        if (i + 1 < data.size()) v |= static_cast<uint8_t>(data[i + 1]) << 8;
        out += chars[(v >> 18) & 63];
        out += chars[(v >> 12) & 63];
        out += i + 1 < data.size() ? chars[(v >> 6) & 63] : '=';
        out += '=';
    }
    return out;
}

std::string png(std::vector<uint8_t>& rgba, uint32_t width, uint32_t height, uint32_t maxWidth, uint32_t& outW, uint32_t& outH) {
    SDL_Surface* surface = SDL_CreateSurfaceFrom(static_cast<int>(width), static_cast<int>(height), SDL_PIXELFORMAT_RGBA32, rgba.data(), static_cast<int>(width * 4));
    if (!surface) return {};
    SDL_Surface* scaled = surface;
    outW = width;
    outH = height;
    if (width > maxWidth) {
        outW = maxWidth;
        outH = std::max<uint32_t>(1, static_cast<uint32_t>(uint64_t{height} * maxWidth / width));
        scaled = SDL_ScaleSurface(surface, static_cast<int>(outW), static_cast<int>(outH), SDL_SCALEMODE_LINEAR);
        if (!scaled) scaled = surface, outW = width, outH = height;
    }
    std::string bytes;
    if (SDL_IOStream* io = SDL_IOFromDynamicMem()) {
        if (SDL_SavePNG_IO(scaled, io, false)) {
            const Sint64 size = SDL_TellIO(io);
            const void* data = SDL_GetPointerProperty(SDL_GetIOProperties(io), SDL_PROP_IOSTREAM_DYNAMIC_MEMORY_POINTER, nullptr);
            if (data && size > 0) bytes.assign(static_cast<const char*>(data), static_cast<size_t>(size));
        }
        SDL_CloseIO(io);
    }
    if (scaled != surface) SDL_DestroySurface(scaled);
    SDL_DestroySurface(surface);
    return bytes;
}

}  // namespace

void prepareBackgroundProcess() {
#ifdef _WIN32
    SetPriorityClass(GetCurrentProcess(), BELOW_NORMAL_PRIORITY_CLASS);
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
    _putenv_s("ME_BACKGROUND", "1");
#else
    if (nice(5) == -1) logWarn("could not lower the process priority");
    setenv("ME_BACKGROUND", "1", 1);
#endif
}

ClientAutomation::~ClientAutomation() { stop(); }

bool ClientAutomation::start(const std::filesystem::path& discoveryFile, bool background, std::string* error) {
    background_ = background;
    std::random_device rd;
    char token[33];
    for (int i = 0; i < 4; ++i) std::snprintf(token + i * 8, 9, "%08x", rd());
    token_ = token;
    if (!http_.start(0, [this](const HttpRequest& r, HttpConnection& c) { handle(r, c); }, error)) return false;
    file_ = discoveryFile;
    std::error_code ec;
    if (file_.has_parent_path()) std::filesystem::create_directories(file_.parent_path(), ec);
    std::ofstream out(file_, std::ios::binary | std::ios::trunc);
    out << json{{"port", http_.port()}, {"token", token_}, {"pid", ME_PID}, {"ops", clientAutomationOps()}}.dump(2);
    logInfo("automation: 127.0.0.1:{} (token in {})", http_.port(), file_.string());
    return true;
}

void ClientAutomation::stop() {
    if (!http_.running()) return;
    {
        std::lock_guard lock(mutex_);
        for (auto& r : queue_) r->done = true, r->status = 503, r->answer = {{"error", "the client is closing"}};
        for (auto& r : shots_) r->done = true, r->status = 503, r->answer = {{"error", "the client is closing"}};
        queue_.clear();
        shots_.clear();
    }
    cv_.notify_all();
    http_.stop();
    std::error_code ec;
    std::filesystem::remove(file_, ec);
}

void ClientAutomation::handle(const HttpRequest& req, HttpConnection& conn) {
    HttpResponse res;
    const std::string auth = req.header("authorization");
    const json body = json::parse(req.body, nullptr, false);
    const bool authorized = auth == "Bearer " + token_ || (body.is_object() && body.value("token", std::string()) == token_);
    if (!authorized) {
        res.status = 401;
        res.body = json{{"error", "the token of the automation file is missing or wrong"}}.dump();
        conn.respond(res);
        return;
    }
    if (req.method != "POST" || !body.is_object() || !body.contains("op")) {
        res.status = 400;
        res.body = json{{"error", "POST a JSON object {\"op\": ...}"}}.dump();
        conn.respond(res);
        return;
    }
    auto r = std::make_shared<Request>();
    r->body = body;
    {
        std::unique_lock lock(mutex_);
        queue_.push_back(r);
        // the main loop answers between frames (a screenshot: after the next one)
        cv_.wait_for(lock, std::chrono::seconds(20), [&] { return r->done || conn.stopping(); });
        if (!r->done) r->status = 504, r->answer = {{"error", "the client did not answer in time"}};
    }
    res.status = r->status;
    res.body = r->answer.dump();
    conn.respond(res);
}

void ClientAutomation::pump(GameSession& session, float viewWidth, float viewHeight, double fps) {
    std::deque<std::shared_ptr<Request>> requests;
    {
        std::lock_guard lock(mutex_);
        requests.swap(queue_);
    }
    if (requests.empty()) return;
    for (auto& r : requests) {
        bool later = false;
        try {
            r->answer = run(r->body, session, viewWidth, viewHeight, fps, later);
        } catch (const std::exception& e) {
            r->status = 400;
            r->answer = {{"error", e.what()}};
        }
        std::lock_guard lock(mutex_);
        if (later) shots_.push_back(r);
        else r->done = true;
    }
    cv_.notify_all();
}

void ClientAutomation::saveSeries(render::AppWindow& app) {
    if (series_.done >= series_.frames) return;
    std::vector<uint8_t> rgba;
    uint32_t width = 0, height = 0;
    char name[16];
    std::snprintf(name, sizeof(name), "%04d.ppm", series_.done);
    if (!app.offscreen() || !app.readFrame(rgba, width, height)) {
        series_.error = "a frame can be read only while the client draws offscreen (started with --background)";
    } else {
        // (not a PNG: packing one takes half a second)
        const size_t pixels = static_cast<size_t>(width) * height;
        for (size_t i = 0; i < pixels; ++i) std::copy_n(&rgba[i * 4], 3, &rgba[i * 3]);
        std::ofstream file(series_.folder / name, std::ios::binary);
        file << "P6\n" << width << ' ' << height << "\n255\n";
        file.write(reinterpret_cast<const char*>(rgba.data()), static_cast<std::streamsize>(pixels * 3));
        file.close();
        if (!file) series_.error = std::string("cannot write ") + name;
    }
    if (series_.error.empty()) ++series_.done;
    else series_.frames = series_.done;  // (over)
}

void ClientAutomation::afterFrame(render::AppWindow& app) {
    saveSeries(app);
    std::vector<std::shared_ptr<Request>> shots;
    {
        std::lock_guard lock(mutex_);
        if (shots_.empty()) return;
        shots.swap(shots_);
    }
    std::vector<uint8_t> rgba;
    uint32_t width = 0, height = 0;
    const bool read = app.offscreen() && app.readFrame(rgba, width, height);
    for (auto& r : shots) {
        if (!read) {
            r->status = 409;
            r->answer = {{"error", "the frame can be read only while the client draws offscreen (started with --background)"}};
        } else {
            std::vector<uint8_t> copy = rgba;
            uint32_t w = 0, h = 0;
            const std::string bytes = png(copy, width, height, static_cast<uint32_t>(std::clamp(r->body.value("maxWidth", 1280), 64, 4096)), w, h);
            r->answer = {{"width", w}, {"height", h}, {"png", base64(bytes)}};
        }
        std::lock_guard lock(mutex_);
        r->done = true;
    }
    cv_.notify_all();
}

json ClientAutomation::run(const json& body, GameSession& session, float viewWidth, float viewHeight, double fps, bool& later) {
    const std::string op = body.value("op", std::string());
    const int32_t player = body.value("player", 0);
    ClientHost* client = session.client(player);
    if (!client && player != 0) throw std::runtime_error("no player " + std::to_string(player) + " on this screen now (status lists them)");
    if (const ScreenPart part = session.localPlayers().view(player); !part.empty()) {  // the pointer is in the player's part
        viewWidth *= part.width;
        viewHeight *= part.height;
    }
    if (op == "status") {
        json players = json::array();
        for (const auto& p : session.localPlayers().all())
            if (session.client(p->number)) players.push_back(p->number);
        json s{{"player", player}, {"players", std::move(players)}, {"background", background_}, {"fps", fps}, {"view", {viewWidth, viewHeight}}, {"ops", clientAutomationOps()}};
        if (client) {
            s["connected"] = client->connected();
            s["map"] = client->map();
            s["simulatingDevices"] = client->simulatingDevices();
            json held = json::array();
            for (const auto& h : client->simulatedActions()) held.push_back(h.action);
            s["heldActions"] = std::move(held);
        } else {
            s["connected"] = false;
        }
        if (series_.step > 0.0f) {
            s["series"] = {{"done", series_.done}, {"frames", series_.frames}};
            if (!series_.error.empty()) s["series"]["error"] = series_.error;
        }
        return s;
    }
    if (op == "screenshot") {
        later = true;  // after the next frame
        return {};
    }
    if (op == "series") {
        if (series_.done < series_.frames) throw std::runtime_error("a series is being taken (status says how far it is)");
        const std::string folder = body.value("folder", std::string());
        if (folder.empty()) throw std::runtime_error("give folder: where the pictures go");
        Series next;
        next.folder = std::filesystem::path(std::u8string(folder.begin(), folder.end()));
        std::error_code ec;
        std::filesystem::create_directories(next.folder, ec);
        if (ec) throw std::runtime_error("cannot make the folder: " + ec.message());
        next.frames = std::clamp(body.value("frames", 120), 1, 10000);
        next.step = std::clamp(body.value("step", 1.0f / 60.0f), 0.0001f, 0.25f);
        series_ = std::move(next);
        return {{"started", series_.frames}};
    }
    if (op == "input" || op == "pointer") {
        if (!client) throw std::runtime_error("no game session yet");
        if (op == "input") {
            const std::string mode = body.value("mode", std::string("press"));
            const std::string action = body.value("action", std::string());
            if (mode == "releaseAll") {
                client->releaseSimulated();
                return {{"done", "released everything"}};
            }
            if (action.empty()) throw std::runtime_error("name the input action ('Player/Jump' or 'Jump')");
            const double seconds = body.value("seconds", mode == "press" ? 0.1 : 0.0);
            if (mode == "press") client->simulateAction(action, 1.0f, 0.0f, std::max(seconds, 0.05));
            else if (mode == "hold") client->simulateAction(action, 1.0f, 0.0f, seconds);
            else if (mode == "value") client->simulateAction(action, body.value("x", 1.0f), body.value("y", 0.0f), seconds);
            else if (mode == "release") client->releaseSimulated(action);
            else throw std::runtime_error("mode: press, hold, value, release or releaseAll");
            return {{"done", action + ": " + mode}};
        }
        using Kind = ClientHost::SimulatedStep::Kind;
        const std::string action = body.value("action", std::string("click"));
        if (action == "release") {
            client->queueSimulated({Kind::Release});
            return {{"done", "released"}};
        }
        const bool pixels = body.value("pixels", false);
        auto at = [&](const char* kx, const char* ky, float& x, float& y) {
            if (!body.contains(kx) || !body.contains(ky)) throw std::runtime_error(std::string("give ") + kx + " and " + ky);
            x = body[kx].get<float>();
            y = body[ky].get<float>();
            if (!pixels) x *= viewWidth, y *= viewHeight;
        };
        const std::string b = body.value("button", std::string("left"));
        const int button = b == "right" ? kMouseRight : b == "middle" ? kMouseMiddle : kMouseLeft;
        auto press = [&](bool down) {
            ClientHost::SimulatedStep s{Kind::Button};
            s.code = button;
            s.down = down;
            client->queueSimulated(s);
        };
        float x = 0, y = 0;
        at("x", "y", x, y);
        client->queueSimulated({Kind::Move, x, y});
        if (action == "click") press(true), press(false);
        else if (action == "down" || action == "up") press(action == "down");
        else if (action == "drag") {
            float tx = 0, ty = 0;
            at("toX", "toY", tx, ty);
            const int steps = std::clamp(body.value("steps", 8), 1, 600);
            press(true);
            for (int i = 1; i <= steps; ++i)
                client->queueSimulated({Kind::Move, x + (tx - x) * static_cast<float>(i) / static_cast<float>(steps), y + (ty - y) * static_cast<float>(i) / static_cast<float>(steps)});
            press(false);
        } else if (action == "scroll") {
            client->queueSimulated({Kind::Wheel, 0.0f, body.value("dy", -1.0f)});
        } else if (action != "move") {
            throw std::runtime_error("action: move, click, down, up, drag, scroll or release");
        }
        return {{"done", action}, {"at", {x, y}}};
    }
    if (ClientAutomationHandler handler = findClientAutomation(op)) return handler(client, body);
    throw std::runtime_error("unknown op '" + op + "'; known: status, input, pointer, screenshot, series and " + json(clientAutomationOps()).dump());
}

}  // namespace me
