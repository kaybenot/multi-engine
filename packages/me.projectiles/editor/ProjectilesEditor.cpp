// Editor part of package me.projectiles: Gizmos > Show projectile paths draws, in play mode, every projectile of the
// world the Scene view shows (the server's or a client's): where it is now and its path a second ahead (to its end).
#include <algorithm>

#include "me/editor/EditorContext.h"
#include "me/editor/Colors.h"
#include "me/editor/EditorPackage.h"
#include "me/editor/I18n.h"
#include "me/projectiles/Projectiles.h"
#include "me/replication/ClientHost.h"
#include "me/replication/MapInstance.h"
#include "me/replication/ServerHost.h"
#include "me/runtime/PlaySession.h"

namespace me::editor {

using namespace me::projectiles;

namespace {

constexpr const char* kPackageId = "me.projectiles";

class ProjectilesEditor final : public EditorPackage {
public:
    void drawMenu(Menu menu) override {
        if (menu != Menu::Gizmos) return;
        bool on = showPaths();
        if (ImGui::MenuItem(tr("Show projectile paths"), nullptr, &on)) {
            context_->packageSettings(kPackageId)["showPaths"] = on;
            context_->saveEditorSettings();
        }
    }

    void drawSceneOverlay(const SceneOverlay& view) override {
        if (!view.playing || !view.world || !showPaths()) return;
        PlaySession* session = context_->playSession();
        if (!session) return;
        const ProjectilePool* pool = nullptr;
        NetTime now = 0;
        for (const auto& i : session->server().instances())
            if (&i->world() == view.world)
                if (const ProjectilesServer* s = ProjectilesServer::of(*i)) pool = &s->pool(), now = i->netNow();
        for (int i = 0; i < session->clientCount() && !pool; ++i)
            if (&session->client(i).world() == view.world)
                if (const ProjectilesClient* c = ProjectilesClient::of(session->client(i))) pool = &c->pool(), now = session->client(i).netNow();
        if (!pool) return;
        constexpr NetTime kStep = 40 * kNetMillisecond;
        for (const Projectile& p : pool->all()) {
            const NetTime from = std::max(p.segments[0].start, now);
            const NetTime to = std::min(p.end, now + kNetSecond);
            const ImU32 color = p.ended ? ui::overlayColor(ui::Hue::Gray, 0.6f) : ui::overlayColor(ui::Hue::Amber, 0.86f);
            Vec3 prev = p.position(from);
            for (NetTime t = from + kStep; t <= to; t += kStep) {
                const Vec3 next = p.position(t);
                view.line(prev, next, color, 1.5f);
                prev = next;
            }
            ImVec2 at;
            if (view.project(p.position(std::min(now, p.end)), at)) view.draw->AddCircleFilled(at, 3.5f, color);
        }
    }

private:
    bool showPaths() const {
        const auto& s = context_->packageSettings(kPackageId);
        return s.is_object() ? s.value("showPaths", true) : true;
    }
};

}  // namespace

std::unique_ptr<EditorPackage> createProjectilesEditor() { return std::make_unique<ProjectilesEditor>(); }

}  // namespace me::editor
