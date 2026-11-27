#include "SelectionService.h"

#include <algorithm>

#include "me/world/World.h"

namespace me::editor {

bool SelectionService::contains(EntityId e) const {
    if (showsFile_ || e == kInvalidEntity) return false;
    if (e == primary_) return true;
    return std::find(list_.begin(), list_.end(), e) != list_.end();
}

std::vector<EntityId> SelectionService::entities() const {
    if (showsFile_ || primary_ == kInvalidEntity) return {};
    if (list_.empty()) return {primary_};
    return list_;
}

void SelectionService::select(EntityId e) {
    primary_ = e;
    showsFile_ = false;
}

void SelectionService::selectAll(const std::vector<EntityId>& entities) {
    list_ = entities;
    primary_ = entities.empty() ? kInvalidEntity : entities.back();
    showsFile_ = false;
}

void SelectionService::click(EntityId e, bool ctrl, bool shift, const std::vector<EntityId>* order) {
    showsFile_ = false;
    if (e == kInvalidEntity) {
        clearEntities();
        return;
    }
    if (shift && order && anchor_ != kInvalidEntity) {
        auto a = std::find(order->begin(), order->end(), anchor_);
        auto b = std::find(order->begin(), order->end(), e);
        if (a != order->end() && b != order->end()) {
            if (a > b) std::swap(a, b);
            if (!ctrl) list_.clear();
            for (auto it = a; it <= b; ++it)
                if (std::find(list_.begin(), list_.end(), *it) == list_.end()) list_.push_back(*it);
            primary_ = e;
            return;  // the anchor stays: the next Shift+click selects from the same entity
        }
    }
    if (ctrl) {
        auto it = std::find(list_.begin(), list_.end(), e);
        if (it != list_.end()) {
            list_.erase(it);
            if (primary_ == e) primary_ = list_.empty() ? kInvalidEntity : list_.back();
        } else {
            list_.push_back(e);
            primary_ = e;
        }
    } else {
        list_ = {e};
        primary_ = e;
    }
    anchor_ = e;
}

void SelectionService::clearEntities() {
    primary_ = kInvalidEntity;
    list_.clear();
}

void SelectionService::forget(EntityId e) {
    std::erase(list_, e);
    if (primary_ == e) primary_ = kInvalidEntity;
}

void SelectionService::dropDead(const World& world) {
    if (primary_ != kInvalidEntity && !world.alive(primary_)) primary_ = kInvalidEntity;
    std::erase_if(list_, [&](EntityId e) { return !world.alive(e); });
}

void SelectionService::sync(const World& world, bool playing) {
    if (playing) {
        list_.clear();
        return;
    }
    std::erase_if(list_, [&](EntityId e) { return !world.alive(e); });
    if (primary_ == kInvalidEntity || showsFile_ || !world.alive(primary_)) {
        list_.clear();
        return;
    }
    if (std::find(list_.begin(), list_.end(), primary_) == list_.end()) list_ = {primary_};
}

void SelectionService::selectFile(const std::filesystem::path& path) {
    file_ = path;
    showsFile_ = !path.empty();
}

void SelectionService::fileMoved(const std::filesystem::path& from, const std::filesystem::path& to) {
    if (file_ == from) file_ = to;
}

void SelectionService::reset() {
    primary_ = kInvalidEntity;
    list_.clear();
    anchor_ = kInvalidEntity;
    file_.clear();
    showsFile_ = false;
}

}  // namespace me::editor
