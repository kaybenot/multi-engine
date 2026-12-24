#include "me/ui/UiSystem.h"
#include "me/core/Performance.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include <imgui.h>

#include "me/assets/AssetDatabase.h"
#include "me/assets/AssetManager.h"
#include "me/core/Input.h"
#include "me/core/Log.h"
#include "me/core/Profiler.h"
#include "me/ui/UiLocalization.h"
#include "me/replication/ClientHost.h"
#include "me/world/Builtins.h"
#include "me/world/World.h"

namespace me::ui {

namespace fs = std::filesystem;

namespace {

// UiDocument, resolved once per registry instead of by name every frame (me/world/ComponentRegistry.h).
struct UiComponents {
    UiComponents() = default;
    explicit UiComponents(const ComponentRegistry& r) : document(r, kUiDocumentName) {}
    ComponentHandle<UiDocument> document;
};
ComponentId documentId(const World& world) { return resolvedComponents<UiComponents>(world.registry()).document.id; }

bool equalsNoCase(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i)
        if (std::tolower(static_cast<unsigned char>(a[i])) != std::tolower(static_cast<unsigned char>(b[i]))) return false;
    return true;
}

template <class T>
T load(const uint8_t* p) {
    T v;
    std::memcpy(&v, p, sizeof(T));
    return v;
}

// A field's value as a binding sees it.
bool readField(const FieldDesc& f, const uint8_t* p, int axis, Value& out) {
    switch (f.kind) {
        case FieldKind::Bool: out = Value::num(*p ? 1 : 0); return true;
        case FieldKind::Int:
            switch (f.size) {
                case 1: out = Value::num(load<int8_t>(p)); return true;
                case 2: out = Value::num(load<int16_t>(p)); return true;
                case 4: out = Value::num(load<int32_t>(p)); return true;
                case 8: out = Value::num(static_cast<double>(load<int64_t>(p))); return true;
            }
            return false;
        case FieldKind::UInt:
            switch (f.size) {
                case 1: out = Value::num(load<uint8_t>(p)); return true;
                case 2: out = Value::num(load<uint16_t>(p)); return true;
                case 4: out = Value::num(load<uint32_t>(p)); return true;
                case 8: out = Value::num(static_cast<double>(load<uint64_t>(p))); return true;
            }
            return false;
        case FieldKind::Float:
            if (f.size == 4) out = Value::num(load<float>(p));
            else if (f.size == 8) out = Value::num(load<double>(p));
            else return false;
            return true;
        case FieldKind::Vec3:
            if ((f.size != 12 && !isWorldPosition(f)) || axis < 0 || axis > 2) return false;
            out = Value::num(load<float>(p + 4 * axis));
            return true;
        case FieldKind::String:
            out = Value::str(std::string(reinterpret_cast<const char*>(p), strnlen(reinterpret_cast<const char*>(p), f.size)));
            return true;
        case FieldKind::Asset:
            if (f.size != 8) return false;
            out = Value::num(static_cast<double>(load<uint64_t>(p)));
            return true;
        default: return false;
    }
}

// Writes a value (text from an action's args) into an event field. False: it does not fit the field.
// How many bytes of a UTF-8 text fit into `room`, no character cut in the middle.
size_t wholeCharacters(std::string_view text, size_t room) {
    if (text.size() <= room) return text.size();
    while (room > 0 && (static_cast<unsigned char>(text[room]) & 0xC0) == 0x80) --room;
    return room;
}

bool writeField(const FieldDesc& f, uint8_t* p, const Value& v) {
    auto put = [&](auto x) { std::memcpy(p, &x, sizeof(x)); };
    const double n = v.asNumber();
    switch (f.kind) {
        case FieldKind::Bool: *p = v.truthy() ? 1 : 0; return true;
        case FieldKind::Int:
            switch (f.size) {
                case 1: put(static_cast<int8_t>(n)); return true;
                case 2: put(static_cast<int16_t>(n)); return true;
                case 4: put(static_cast<int32_t>(n)); return true;
                case 8: put(static_cast<int64_t>(n)); return true;
            }
            return false;
        case FieldKind::UInt:
            switch (f.size) {
                case 1: put(static_cast<uint8_t>(n)); return true;
                case 2: put(static_cast<uint16_t>(n)); return true;
                case 4: put(static_cast<uint32_t>(n)); return true;
                case 8: put(static_cast<uint64_t>(n)); return true;
            }
            return false;
        case FieldKind::Float:
            if (f.size == 4) put(static_cast<float>(n));
            else if (f.size == 8) put(n);
            else return false;
            return true;
        case FieldKind::Vec3: {
            if (f.size != 12 && !isWorldPosition(f)) return false;
            float xyz[3] = {0, 0, 0};
            const std::string s = v.asText();
            std::sscanf(s.c_str(), "%f , %f , %f", &xyz[0], &xyz[1], &xyz[2]);
            std::memcpy(p, xyz, 12);
            return true;
        }
        case FieldKind::String: {
            const std::string s = v.asText();
            std::memset(p, 0, f.size);
            std::memcpy(p, s.data(), wholeCharacters(s, f.size ? f.size - 1 : 0));
            return true;
        }
        case FieldKind::Asset: {
            if (f.size != 8) return false;
            uint64_t id = 0;
            if (v.isText) {
                id = AssetDatabase::idFromString(v.text);
                if (!id) id = std::strtoull(v.text.c_str(), nullptr, 10);
            } else {
                id = static_cast<uint64_t>(n);
            }
            put(id);
            return true;
        }
        default: return false;
    }
}

const FieldDesc* findField(const ComponentDesc& layout, std::string_view name) {
    for (const FieldDesc& f : layout.fields)
        if (f.name == name) return &f;
    for (const FieldDesc& f : layout.fields)
        if (equalsNoCase(f.name, name)) return &f;
    return nullptr;
}

void copyName(char (&dst)[64], std::string_view name) {
    std::memset(dst, 0, sizeof(dst));
    std::memcpy(dst, name.data(), wholeCharacters(name, sizeof(dst) - 1));
}

// Lookups of bindings: components of the document's source entity.
class GameScope final : public ExpressionScope {
public:
    GameScope(UiWorld& ui, EntityId source) : ui_(ui), source_(source) {}
    bool lookup(std::string_view reference, Value& out) override {
        if (reference == "source") {
            out = Value::num(source_);
            return true;
        }
        return source_ != kInvalidEntity && ui_.componentValue(source_, reference, out);
    }

private:
    UiWorld& ui_;
    EntityId source_;
};

// Reactions: event.Field, then the game.
class EventScope final : public ExpressionScope {
public:
    EventScope(const ComponentDesc& layout, const uint8_t* data, ExpressionScope& outer) : layout_(layout), data_(data), outer_(outer) {}
    bool lookup(std::string_view reference, Value& out) override {
        if (reference.size() > 6 && reference.substr(0, 6) == "event.") {
            std::string_view field = reference.substr(6);
            int axis = -1;
            if (const size_t dot = field.find('.'); dot != std::string_view::npos) {
                const std::string_view a = field.substr(dot + 1);
                axis = a == "x" ? 0 : a == "y" ? 1 : a == "z" ? 2 : -1;
                field = field.substr(0, dot);
            }
            const FieldDesc* f = findField(layout_, field);
            return f && readField(*f, data_ + f->offset, axis, out);
        }
        return outer_.lookup(reference, out);
    }

private:
    const ComponentDesc& layout_;
    const uint8_t* data_;
    ExpressionScope& outer_;
};

}  // namespace

// ============================================================================ UiAssets

UiAssets& UiAssets::instance() {
    static UiAssets assets;
    return assets;
}

namespace {

// A file as it was read: what it says (null: unreadable) and what was wrong with it.
struct DocumentAsset {
    std::shared_ptr<const DocumentDesc> doc;
    std::vector<std::string> warnings;
};
struct StyleSheetAsset {
    std::shared_ptr<const StyleSheetDesc> sheet;
    std::vector<std::string> warnings;
};

AssetLoaderSet& uiLoaders() {
    static AssetLoaderSet set(
        [](AssetManager& manager) {
            // (a file that cannot be parsed is an asset too: its warnings say why, for the editor)
            AssetLoaderOptions document;
            document.kind = AssetType::UiDocument;
            document.checkKind = false;  // whatever file a UiDocument names is read as one
            document.label = "UI";
            manager.registerLoader<DocumentAsset>(
                [](const fs::path& file, std::string*) -> std::shared_ptr<DocumentAsset> {
                    auto asset = std::make_shared<DocumentAsset>();
                    auto d = std::make_shared<DocumentDesc>();
                    std::string error;
                    if (readDocument(file, *d, &error, &asset->warnings)) asset->doc = std::move(d);
                    else asset->warnings.push_back(error);
                    return asset;
                },
                nullptr, document);
            AssetLoaderOptions sheet = document;
            sheet.kind = AssetType::UiStyleSheet;
            manager.registerLoader<StyleSheetAsset>(
                [](const fs::path& file, std::string*) -> std::shared_ptr<StyleSheetAsset> {
                    auto asset = std::make_shared<StyleSheetAsset>();
                    auto s = std::make_shared<StyleSheetDesc>();
                    std::string error;
                    if (readStyleSheet(file, *s, &error)) asset->sheet = std::move(s);
                    else asset->warnings.push_back(error);
                    return asset;
                },
                nullptr, sheet);
        },
        [](AssetManager& manager) {
            manager.unregisterLoader<DocumentAsset>();
            manager.unregisterLoader<StyleSheetAsset>();
        });
    return set;
}

}  // namespace

void UiAssets::registerLoaders() { uiLoaders().ensure(); }
void UiAssets::unregisterLoaders() { uiLoaders().remove(); }

std::shared_ptr<const DocumentDesc> UiAssets::document(AssetId id) {
    if (!id) return nullptr;
    uiLoaders().ensure();
    const std::shared_ptr<const DocumentAsset> asset = AssetManager::instance().get<DocumentAsset>(id);
    return asset ? asset->doc : nullptr;
}

std::shared_ptr<const StyleSheetDesc> UiAssets::styleSheet(AssetId id) {
    if (!id) return nullptr;
    uiLoaders().ensure();
    const std::shared_ptr<const StyleSheetAsset> asset = AssetManager::instance().get<StyleSheetAsset>(id);
    return asset ? asset->sheet : nullptr;
}

uint64_t UiAssets::version(AssetId id) {
    const AssetManager& manager = AssetManager::instance();
    return std::max(manager.find<DocumentAsset>(id).version(), manager.find<StyleSheetAsset>(id).version());
}

void UiAssets::poll() { AssetManager::instance().pollChanges(); }

void UiAssets::invalidate(AssetId id) {
    AssetManager& manager = AssetManager::instance();
    manager.invalidate<DocumentAsset>(id);
    manager.invalidate<StyleSheetAsset>(id);
}

void UiAssets::clear() {
    AssetManager& manager = AssetManager::instance();
    manager.invalidateAll<DocumentAsset>(true);
    manager.invalidateAll<StyleSheetAsset>(true);
}

std::vector<std::string> UiAssets::warnings(AssetId id) const {
    const AssetManager& manager = AssetManager::instance();
    if (const auto doc = manager.find<DocumentAsset>(id).get()) return doc->warnings;
    if (const auto sheet = manager.find<StyleSheetAsset>(id).get()) return sheet->warnings;
    return {};
}

// ============================================================================ localization

void refreshLocalization(bool force) {
    using Clock = std::chrono::steady_clock;
    static Clock::time_point last{};
    static const AssetDatabase* lastDb = nullptr;
    static std::vector<std::pair<fs::path, fs::file_time_type>> stamps;
    static bool chosen = false;
    const AssetDatabase* db = activeAssets();
    const Clock::time_point now = Clock::now();
    if (!force && db == lastDb && now - last < std::chrono::seconds(1)) return;
    last = now;
    std::vector<std::pair<fs::path, fs::file_time_type>> files;
    if (db)
        for (const AssetInfo* a : db->list(AssetType::Text, "Assets/Localization")) {
            if (a->path.extension() != ".json") continue;
            std::error_code ec;
            files.emplace_back(a->path, fs::last_write_time(a->path, ec));
        }
    if (!force && db == lastDb && files == stamps) return;
    lastDb = db;
    stamps = files;
    std::vector<StringTable> tables;
    for (const auto& [path, stamp] : files) {
        StringTable t;
        std::string error;
        if (readStringTable(path, t, &error)) tables.push_back(std::move(t));
        else logWarn("UI: {}", error);
    }
    Localization& loc = Localization::instance();
    loc.setTables(std::move(tables));
    if (!chosen && !loc.tables().empty()) {  // the player's language, unless the game already picked one
        chosen = true;
        if (loc.language().empty()) loc.setLanguage(Localization::systemLanguage());
    }
}

// ============================================================================ WorldResources

Vec2 WorldResources::measureText(AssetId font, float size, std::string_view text, float wrapWidth) {
    if (fonts) return fonts->measureText(font, size, text, wrapWidth);
    // no fonts here (nothing draws yet): about half an em per character
    float w = 0.0f, line = 0.0f;
    int lines = 1;
    for (char c : text) {
        if (c == '\n') {
            ++lines;
            line = 0.0f;
            continue;
        }
        if ((static_cast<unsigned char>(c) & 0xC0) == 0x80) continue;
        line += size * 0.5f;
        if (wrapWidth > 0 && line > wrapWidth) {
            ++lines;
            line = size * 0.5f;
        }
        w = std::max(w, line);
    }
    return {w, static_cast<float>(lines) * size * 1.2f};
}

void WorldResources::wrapLines(AssetId font, float size, std::string_view text, float wrapWidth, std::vector<std::string_view>& out) {
    if (fonts) fonts->wrapLines(font, size, text, wrapWidth, out);
    else UiResources::wrapLines(font, size, text, wrapWidth, out);
}

float WorldResources::lineHeight(AssetId font, float size) { return fonts ? fonts->lineHeight(font, size) : size * 1.2f; }

float WorldResources::ascent(AssetId font, float size) { return fonts ? fonts->ascent(font, size) : size * 0.8f; }

bool WorldResources::imageSize(AssetId image, Vec2& out) { return fonts && fonts->imageSize(image, out); }

std::shared_ptr<const DocumentDesc> WorldResources::document(AssetId id) {
    if (record && std::find(record->begin(), record->end(), id) == record->end()) record->push_back(id);
    return UiAssets::instance().document(id);
}

std::shared_ptr<const StyleSheetDesc> WorldResources::styleSheet(AssetId id) {
    if (record && std::find(record->begin(), record->end(), id) == record->end()) record->push_back(id);
    return UiAssets::instance().styleSheet(id);
}

// ============================================================================ documents

// What a document's emit / close actions and signals do: events on the world's bus.
class DocHost final : public UiHost {
public:
    DocHost(UiWorld& world, EntityId entity) : world_(world), entity_(entity) {}

    void emit(UiInstance& ui, int node, const ActionDesc& action, ExpressionScope* scope) override {
        if (!world_.interactive()) return;
        EventBus& bus = world_.world().events();
        const int32_t type = bus.find(action.value);
        if (type < 0) {
            world_.warnOnce("UI: event " + action.value + " is not registered yet: nothing handles or reads it (a [Handler] or Events.Read makes it known)");
            return;
        }
        const ComponentDesc& layout = bus.type(static_cast<uint32_t>(type)).layout;
        std::vector<uint8_t> data(layout.size, 0);
        if (layout.defaults.size() == layout.size) data = layout.defaults;
        UiWorld::Doc* doc = world_.find(entity_);
        for (const auto& [key, text] : action.args) {
            const FieldDesc* f = findField(layout, key);
            if (!f) {
                world_.warnOnce("UI: event " + action.value + " has no field " + key);
                continue;
            }
            Value v;
            if (text == "$document") v = Value::num(entity_);
            else if (text == "$source") v = Value::num(doc ? world_.sourceOf(*doc) : 0);
            else if (text == "$element") v = Value::num(ui.idOf(node));
            else if (text == "$value") v = Value::num(ui.node(node).value);
            else if (text == "$checked") v = Value::num(ui.node(node).checked ? 1 : 0);
            else if (text == "$text") v = Value::str(ui.node(node).text);
            else if (text == "$tag") v = Value::num(static_cast<double>(ui.tagOf(node)));
            else if (!text.empty() && text[0] == '=') {  // an expression: "=$slot + 1"
                Expression e;
                UiInstance::Scope s(ui, node, scope);
                if (e.parse(std::string_view(text).substr(1))) v = e.evaluate(s);
            } else {
                char* end = nullptr;
                const double d = std::strtod(text.c_str(), &end);
                v = (!text.empty() && end && *end == 0) ? Value::num(d) : text == "true" ? Value::num(1) : text == "false" ? Value::num(0) : Value::str(text);
            }
            if (!writeField(*f, data.data() + f->offset, v)) world_.warnOnce("UI: cannot write " + action.value + "." + key);
        }
        bus.emit(static_cast<uint32_t>(type), data.data(), "UI");
    }

    void close(UiInstance& ui) override {
        World& w = world_.world();
        const ComponentId id = documentId(w);
        if (auto* c = static_cast<UiDocument*>(w.get(id, entity_))) c->flags |= kUiHidden;
        if (UiWorld::Doc* doc = world_.find(entity_); doc && !(doc->flags & kUiHidden)) {
            doc->flags |= kUiHidden;
            ui.resetPointer();
            ui.focus(-1);
            ui.setVisible(ui.root(), false);  // the root's hide animation plays before it goes
            doc->closing = ui.node(ui.root()).hiding;
        }
    }

    void signal(UiInstance& /*ui*/, SignalKind kind, int node) override {
        if (UiWorld::Doc* doc = world_.find(entity_)) world_.emitSignal(*doc, kind, node);
    }

    void pointer(UiInstance& /*ui*/, const UiPointerEvent& event) override {
        if (UiWorld::Doc* doc = world_.find(entity_)) world_.emitPointer(*doc, event);
    }

    void link(UiInstance& /*ui*/, int node, const std::string& link) override {
        if (UiWorld::Doc* doc = world_.find(entity_)) world_.emitLink(*doc, node, link);
    }

private:
    UiWorld& world_;
    EntityId entity_;
};

UiWorld::UiWorld(World& world, ClientHost* client, bool interactive) : world_(world), client_(client), interactive_(interactive) {
    if (interactive_) events_ = registerUiEvents(world_);
}

UiWorld::~UiWorld() {
    if (!interactive_) return;
    for (const auto& [type, id] : subscriptions_) world_.events().unsubscribe(id);
}

void UiWorld::warnOnce(const std::string& text) {
    if (std::find(warned_.begin(), warned_.end(), text) != warned_.end()) return;
    warned_.push_back(text);
    logWarn("{}", text);
}

UiWorld::Doc* UiWorld::find(EntityId document) {
    for (Doc& d : docs_)
        if (d.entity == document) return &d;
    return nullptr;
}

UiInstance* UiWorld::instance(EntityId document) {
    Doc* d = find(document);
    return d && d->ui && d->ui->loaded() ? d->ui.get() : nullptr;
}

EntityId UiWorld::sourceOf(const Doc& doc) const {
    const auto* c = static_cast<const UiDocument*>(world_.get(documentId(world_), doc.entity));
    if (c && c->source != 0) return c->source;
    if (doc.flags & kUiSourcePlayer) {
        if (!client_) return kInvalidEntity;
        if (const EntityId p = client_->predictedEntity(); p != kInvalidEntity) return p;
        // the first entity this client owns
        EntityId best = kInvalidEntity;
        world_.forEachEntity([&](EntityId e) {
            if (client_->owns(e) && (best == kInvalidEntity || e < best)) best = e;
        });
        return best;
    }
    return doc.entity;
}

void UiWorld::load(Doc& doc, const UiDocument& component) {
    doc.asset = component.document;
    doc.dependencies.clear();
    doc.drawn = false;
    if (!doc.ui) doc.ui = std::make_unique<UiInstance>();
    if (!doc.host) doc.host = std::make_unique<DocHost>(*this, doc.entity);
    doc.ui->setHost(doc.host.get());
    auto desc = UiAssets::instance().document(doc.asset);
    resources_.record = &doc.dependencies;
    if (desc) doc.dependencies.push_back(doc.asset);
    doc.ui->load(desc, resources_);
    resources_.record = nullptr;
    if (!desc) doc.dependencies.push_back(doc.asset);  // reloads once it appears
    doc.stamp = 0;
    for (AssetId id : doc.dependencies) doc.stamp = doc.stamp * 31 + UiAssets::instance().version(id);
    if (!desc && doc.asset) warnOnce("UI: document " + AssetDatabase::idToString(doc.asset) + " not found (UiDocument of entity " + std::to_string(doc.entity) + ")");
    for (const std::string& p : doc.ui->problems()) warnOnce("UI: " + p);
}

void UiWorld::sync() {
    UiAssets::instance().poll();
    refreshLocalization();
    const ComponentId id = documentId(world_);
    for (Doc& d : docs_) d.seen = false;
    if (id != kInvalidComponent) {
        for (EntityId e : world_.entitiesWith(id)) {
            const auto* c = static_cast<const UiDocument*>(world_.get(id, e));
            if (!c) continue;
            Doc* doc = find(e);
            if (!doc) {
                docs_.push_back({});
                doc = &docs_.back();
                doc->entity = e;
                doc->asset = ~c->document;  // loads below
            }
            doc->seen = true;
            const bool wasHidden = (doc->flags & kUiHidden) != 0;
            doc->flags = c->flags;
            if (interactive_ && (doc->flags & kUiTouchOnly) && !touchUsed_) doc->flags |= kUiHidden;
            doc->order = c->order;
            doc->player = c->player;
            uint64_t stamp = 0;
            for (AssetId dep : doc->dependencies) stamp = stamp * 31 + UiAssets::instance().version(dep);
            if (doc->asset != c->document || stamp != doc->stamp) load(*doc, *c);
            UiInstance* ui = doc->ui && doc->ui->loaded() ? doc->ui.get() : nullptr;
            if (!wasHidden && (doc->flags & kUiHidden) && ui) {
                ui->resetPointer();
                ui->focus(-1);
                ui->setVisible(ui->root(), false);  // plays the root's hide animation, if it has one
                doc->closing = ui->node(ui->root()).hiding;
            } else if (wasHidden && !(doc->flags & kUiHidden) && ui) {
                doc->closing = false;
                const UiInstance::Node& root = ui->node(ui->root());
                if (!root.visible || root.hiding) ui->setVisible(ui->root(), true);  // plays its show animation
                else if (!root.desc.showAnimation.empty()) ui->play(ui->root(), root.desc.showAnimation);
            }
            if (doc->closing && (!ui || !ui->node(ui->root()).hiding)) doc->closing = false;
        }
    }
    docs_.erase(std::remove_if(docs_.begin(), docs_.end(), [](const Doc& d) { return !d.seen; }), docs_.end());
    // drawing order: lower first (the last one is on top)
    std::stable_sort(docs_.begin(), docs_.end(), [](const Doc& a, const Doc& b) { return a.order < b.order; });
}

const UiWorld::FieldRef& UiWorld::resolveReference(std::string_view reference) {
    const ComponentRegistry& reg = world_.registry();
    if (referencesSchema_ != reg.count()) {  // components changed (scripts reloaded)
        references_.clear();
        referencesSchema_ = reg.count();
    }
    auto it = references_.find(std::string(reference));
    if (it != references_.end()) return it->second;
    FieldRef ref;
    // "Health.current", "Game.Health.current", "Transform.position.y": try every split point
    std::vector<std::string_view> parts;
    for (size_t start = 0;;) {
        const size_t dot = reference.find('.', start);
        parts.push_back(reference.substr(start, dot == std::string_view::npos ? std::string_view::npos : dot - start));
        if (dot == std::string_view::npos) break;
        start = dot + 1;
    }
    for (size_t k = 1; k < parts.size() && !ref.valid; ++k) {
        const std::string_view first = parts[0];
        const std::string comp(reference.substr(0, static_cast<size_t>(parts[k - 1].data() + parts[k - 1].size() - first.data())));
        const ComponentDesc* desc = reg.find(comp);
        if (!desc) {
            for (size_t c = 0; c < reg.count() && !desc; ++c) {
                const ComponentDesc& d = reg.get(static_cast<ComponentId>(c));
                const std::string& n = d.name;
                if (n.size() > comp.size() && n[n.size() - comp.size() - 1] == '.' && n.compare(n.size() - comp.size(), comp.size(), comp) == 0)
                    desc = &d;
            }
        }
        if (!desc) continue;
        const FieldDesc* f = findField(*desc, parts[k]);
        if (!f) continue;
        int axis = -1;
        if (k + 1 < parts.size()) {
            if (k + 2 != parts.size() || f->kind != FieldKind::Vec3) continue;
            const std::string_view a = parts[k + 1];
            axis = a == "x" ? 0 : a == "y" ? 1 : a == "z" ? 2 : -1;
            if (axis < 0) continue;
        }
        ref = {desc->id, f, axis, true};
    }
    return references_.emplace(std::string(reference), ref).first->second;
}

bool UiWorld::componentValue(EntityId entity, std::string_view reference, Value& out) {
    const FieldRef& ref = resolveReference(reference);
    if (!ref.valid) return false;
    const auto* data = static_cast<const uint8_t*>(world_.get(ref.component, entity));
    return data && readField(*ref.field, data + ref.field->offset, ref.axis, out);
}

void UiWorld::emitSignal(Doc& doc, SignalKind kind, int node) {
    if (!interactive_ || !doc.ui) return;
    UiInstance& ui = *doc.ui;
    EventBus& bus = world_.events();
    const std::string name = node >= 0 && ui.isAlive(node) ? ui.node(node).desc.name : std::string();
    signalLog_.push_back({++signalSeq_, doc.entity, name, kind});  // what happened, for tools (ui_interact)
    while (signalLog_.size() > 64) signalLog_.pop_front();
    const uint32_t element = node >= 0 ? ui.idOf(node) : 0;
    const int64_t tag = node >= 0 ? ui.tagOf(node) : 0;
    switch (kind) {
        case SignalKind::Click: {
            if (events_.clicked < 0) return;
            UiClicked e;
            e.asset = doc.asset;
            e.tag = tag;
            e.document = doc.entity;
            e.element = element;
            copyName(e.name, name);
            if (bus.type(static_cast<uint32_t>(events_.clicked)).layout.size == sizeof(e)) bus.emit(static_cast<uint32_t>(events_.clicked), &e, "UI");
            break;
        }
        case SignalKind::Change: {
            if (events_.changed < 0) return;
            const UiInstance::Node& n = ui.node(node);
            UiValueChanged e;
            e.asset = doc.asset;
            e.tag = tag;
            e.document = doc.entity;
            e.element = element;
            switch (n.desc.type) {
                case ElementType::Toggle: e.value = n.checked ? 1.0f : 0.0f; e.index = n.checked ? 1 : 0; break;
                case ElementType::Dropdown: e.value = n.value; e.index = static_cast<int32_t>(std::lround(n.value)); break;
                case ElementType::InputField: e.value = static_cast<float>(n.text.size()); break;
                default: e.value = n.value; break;
            }
            copyName(e.name, name);
            if (bus.type(static_cast<uint32_t>(events_.changed)).layout.size == sizeof(e)) bus.emit(static_cast<uint32_t>(events_.changed), &e, "UI");
            break;
        }
        case SignalKind::Submit: {
            if (events_.submitted < 0) return;
            UiSubmitted e;
            e.asset = doc.asset;
            e.tag = tag;
            e.document = doc.entity;
            e.element = element;
            copyName(e.name, name);
            copyName(e.text, ui.node(node).text);
            if (bus.type(static_cast<uint32_t>(events_.submitted)).layout.size == sizeof(e)) bus.emit(static_cast<uint32_t>(events_.submitted), &e, "UI");
            break;
        }
        case SignalKind::Cancel: {
            if (events_.canceled < 0) return;
            UiCanceled e;
            e.asset = doc.asset;
            e.document = doc.entity;
            e.element = element;
            if (bus.type(static_cast<uint32_t>(events_.canceled)).layout.size == sizeof(e)) bus.emit(static_cast<uint32_t>(events_.canceled), &e, "UI");
            break;
        }
    }
}

// Pointer events of a document for game code (UiPointerEntered / Exited / Pressed / Released).
void UiWorld::emitLink(Doc& doc, int node, const std::string& link) {
    if (!interactive_ || !doc.ui || events_.linkClicked < 0 || !doc.ui->isAlive(node)) return;
    UiInstance& ui = *doc.ui;
    UiLinkClicked e;
    e.asset = doc.asset;
    e.tag = ui.tagOf(node);
    e.document = doc.entity;
    e.element = ui.idOf(node);
    copyName(e.name, ui.node(node).desc.name);
    copyName(e.link, link);
    EventBus& bus = world_.events();
    if (bus.type(static_cast<uint32_t>(events_.linkClicked)).layout.size == sizeof(e)) bus.emit(static_cast<uint32_t>(events_.linkClicked), &e, "UI");
}

void UiWorld::emitPointer(Doc& doc, const UiPointerEvent& event) {
    if (!interactive_ || !doc.ui) return;
    UiInstance& ui = *doc.ui;
    EventBus& bus = world_.events();
    auto send = [&](int32_t type, const void* data, size_t size) {
        if (type >= 0 && bus.type(static_cast<uint32_t>(type)).layout.size == size) bus.emit(static_cast<uint32_t>(type), data, "UI");
    };
    const bool has = event.node >= 0 && ui.isAlive(event.node);
    switch (event.kind) {
        case PointerKind::Enter:
        case PointerKind::Exit: {
            if (!has) return;
            UiPointerEntered e;
            e.asset = doc.asset;
            e.tag = ui.tagOf(event.node);
            e.document = doc.entity;
            e.element = ui.idOf(event.node);
            send(event.kind == PointerKind::Enter ? events_.pointerEntered : events_.pointerExited, &e, sizeof(e));
            break;
        }
        case PointerKind::Down: {
            if (!has) return;
            UiPointerPressed e;
            e.asset = doc.asset;
            e.tag = ui.tagOf(event.node);
            e.document = doc.entity;
            e.element = ui.idOf(event.node);
            e.button = event.button;
            e.x = event.position.x;
            e.y = event.position.y;
            send(events_.pointerPressed, &e, sizeof(e));
            break;
        }
        case PointerKind::Up: {
            const bool began = event.pressed >= 0 && ui.isAlive(event.pressed);
            UiPointerReleased e;
            e.asset = doc.asset;
            e.document = doc.entity;
            if (has) {
                e.tag = ui.tagOf(event.node);
                e.element = ui.idOf(event.node);
                e.over = 1;
            }
            if (began) {
                e.pressedTag = ui.tagOf(event.pressed);
                e.pressedElement = ui.idOf(event.pressed);
                e.began = 1;
            }
            e.button = event.button;
            e.x = event.position.x;
            e.y = event.position.y;
            send(events_.pointerReleased, &e, sizeof(e));
            break;
        }
    }
}

void UiWorld::subscribeReactions() {
    if (!interactive_) return;
    EventBus& bus = world_.events();
    for (Doc& d : docs_) {
        if (!d.ui || !d.ui->loaded()) continue;
        for (const UiInstance::Reaction& r : d.ui->reactions()) {
            if (!d.ui->isAlive(r.node)) continue;
            const std::string& name = d.ui->reaction(r).event;
            auto it = reactionTypes_.find(name);
            int32_t type = it == reactionTypes_.end() ? -1 : it->second;
            if (type < 0) {
                type = bus.find(name);  // known once game code registered it
                if (type < 0) continue;
                reactionTypes_[name] = type;
            }
            if (subscriptions_.count(type)) continue;
            subscriptions_[type] = bus.subscribe(static_cast<uint32_t>(type), [this, type](const void* data) { onEvent(type, data); }, "UI reactions");
        }
    }
}

void UiWorld::onEvent(int32_t type, const void* data) {
    const ComponentDesc& layout = world_.events().type(static_cast<uint32_t>(type)).layout;
    const auto* bytes = static_cast<const uint8_t*>(data);
    for (Doc& d : docs_) {
        if (!d.ui || !d.ui->loaded()) continue;
        UiInstance& ui = *d.ui;
        GameScope game(*this, sourceOf(d));
        EventScope scope(layout, bytes, game);
        const auto reactions = ui.reactions();  // a reaction may add elements (and reactions)
        for (const UiInstance::Reaction& r : reactions) {
            if (!ui.isAlive(r.node)) continue;
            const ReactionDesc& rd = ui.reaction(r);
            if (rd.event != layout.name) continue;
            bool match = true;
            for (const auto& [field, want] : rd.where) {
                const FieldDesc* f = findField(layout, field);
                Value have;
                if (!f || !readField(*f, bytes + f->offset, -1, have)) {
                    match = false;
                    break;
                }
                Value expected;
                if (want == "$source") expected = Value::num(sourceOf(d));
                else if (want == "$document") expected = Value::num(d.entity);
                else if (want == "$tag") expected = Value::num(static_cast<double>(ui.tagOf(r.node)));
                else if (!want.empty() && want[0] == '$') {
                    if (!ui.var(std::string_view(want).substr(1), expected)) expected = Value::num(0);
                } else {
                    char* end = nullptr;
                    const double v = std::strtod(want.c_str(), &end);
                    expected = (!want.empty() && end && *end == 0) ? Value::num(v) : Value::str(want);
                }
                const bool equal = have.isText || expected.isText ? have.asText() == expected.asText() : have.number == expected.number;
                if (!equal) {
                    match = false;
                    break;
                }
            }
            if (match) ui.runActions(r.node, rd.actions, &scope);
        }
    }
}

namespace {
// SDL scancodes of the keys the UI uses (me/core/Input.h: keys are SDL scancodes)
constexpr int kKeyA = 4, kKeyC = 6, kKeyV = 25, kKeyX = 27, kKeyReturn = 40, kKeyEscape = 41, kKeyBackspace = 42, kKeyTab = 43,
              kKeySpace = 44, kKeyHome = 74, kKeyPageUp = 75, kKeyDelete = 76, kKeyEnd = 77, kKeyPageDown = 78, kKeyRight = 79, kKeyLeft = 80, kKeyDown = 81, kKeyUp = 82,
              kKeyPadEnter = 88, kKeyLCtrl = 224, kKeyLShift = 225, kKeyLAlt = 226, kKeyRCtrl = 228, kKeyRShift = 229, kKeyRAlt = 230;
}  // namespace

bool UiWorld::toDocument(const Doc& doc, float px, float py, Vec2& local) {
    if (doc.surface.valid) {  // in a render texture: where the pointer's ray hits a mesh that shows it
        local = {-1e6f, -1e6f};  // (a drag that leaves the surface goes on far outside it)
        return surfacePoint(doc.surface, px, py, local);
    }
    local = {(px - doc.origin.x) / doc.scale, (py - doc.origin.y) / doc.scale};
    return true;
}

bool UiWorld::inDocument(const Doc& doc, float px, float py, Vec2& local) {
    return toDocument(doc, px, py, local) && doc.drawn &&
           (doc.surface.valid || (local.x >= 0 && local.y >= 0 && local.x < doc.drawnSize.x && local.y < doc.drawnSize.y));
}

const UiWorld::Doc* UiWorld::frontSurface(float px, float py, UiSurfaceHit& hit) const {
    const Doc* front = nullptr;
    for (const Doc& d : docs_) {
        UiSurfaceHit h;
        if (!d.visible() || !d.drawn || !surfaceHit(d.surface, px, py, h)) continue;
        if (front && h.depth >= hit.depth) continue;
        front = &d;
        hit = h;
    }
    if (!front) return nullptr;
    // documents over the screen are drawn over the world, whatever their order
    for (const Doc& d : docs_) {
        Vec2 local;
        if (!d.surface.valid && d.visible() && !(d.flags & kUiPassThrough) && inDocument(d, px, py, local) && d.ui->takesPointer(local)) return nullptr;
    }
    // (a guessed rectangle may lie in the wall its decal is on)
    if (!(front->flags & kUiThroughObjects) && !front->surface.guessed && surfaceBlocked(world_, client_, hit)) return nullptr;
    return front;
}

// Fingers on a world's documents.
class DocTouches final : public UiTouchTarget {
public:
    explicit DocTouches(UiWorld& world) : world_(world) {}

    UiTouchLanding land(uint32_t finger, Vec2 p) override {
        const Vec2 at = view(p);
        UiSurfaceHit hit;
        const UiWorld::Doc* front = world_.frontSurface(at.x, at.y, hit);
        for (auto it = world_.docs_.rbegin(); it != world_.docs_.rend(); ++it) {  // top first
            UiWorld::Doc& d = *it;
            Vec2 local;
            if (!d.visible() || (d.surface.valid && &d != front)) continue;
            if (UiWorld::inDocument(d, at.x, at.y, local)) {
                if (const int control = d.ui->controlAt(local); control >= 0) {
                    d.ui->holdControl(control, finger, local);
                    world_.controlFingers_.push_back({finger, d.entity, at, d.surface.valid ? holdSurface(d.surface, hit) : UiSurfaceHold{}});
                    return UiTouchOwner::Control;
                }
                if (d.ui->takesPointer(local)) return (d.flags & kUiPassThrough) ? UiTouchLanding(UiTouchOwner::Game) : UiTouchLanding(UiTouchOwner::Pointer, d.entity);
            }
            if (d.flags & kUiModal) break;
        }
        return UiTouchOwner::Game;
    }
    void move(uint32_t finger, Vec2 p) override {
        Vec2 local;
        UiWorld::ControlFinger* f = find(finger);
        if (!f) return;
        f->position = view(p);
        if (UiWorld::Doc* d = documentOf(*f)) {
            on(*f, *d, local);
            d->ui->moveControl(finger, local);
        }
    }
    void lift(uint32_t finger, Vec2 p, bool canceled) override {
        UiWorld::ControlFinger* f = find(finger);
        if (!f) return;
        if (UiWorld::Doc* d = documentOf(*f)) {
            Vec2 local;
            f->position = view(p);
            const bool over = on(*f, *d, local);
            d->ui->releaseControl(finger, over ? local : Vec2{-1e6f, -1e6f}, canceled);
        }
        std::erase_if(world_.controlFingers_, [&](const auto& c) { return c.finger == finger; });
    }
    // Fingers that rest while the screen under them moves (the other thumb turns the camera).
    void follow() {
        for (UiWorld::ControlFinger& f : world_.controlFingers_) {
            Vec2 local;
            UiWorld::Doc* d = f.hold.held ? documentOf(f) : nullptr;
            if (!d) continue;
            on(f, *d, local);
            d->ui->moveControl(f.finger, local);
        }
    }

private:
    Vec2 view(Vec2 p) const { return {p.x / world_.inputScale_, p.y / world_.inputScale_}; }
    // The finger's point of the document, and whether it is on it.
    bool on(UiWorld::ControlFinger& f, const UiWorld::Doc& d, Vec2& local) const {
        if (f.hold.held) return heldPoint(d.surface, f.position.x, f.position.y, f.hold, local);
        return UiWorld::inDocument(d, f.position.x, f.position.y, local);
    }
    UiWorld::ControlFinger* find(uint32_t finger) {
        for (UiWorld::ControlFinger& f : world_.controlFingers_)
            if (f.finger == finger) return &f;
        return nullptr;
    }
    UiWorld::Doc* documentOf(const UiWorld::ControlFinger& f) {
        UiWorld::Doc* d = world_.find(f.document);
        return d && d->ui && d->ui->loaded() ? d : nullptr;
    }
    UiWorld& world_;
};

void UiWorld::processInput(InputState& in, float dt) {
    if (!interactive_) return;
    touchUsed_ = in.lastDevice == kDeviceTouch;
    in.onScreenCount = 0;
    sync();
    const bool focused = in.focused != 0;
    // a tool playing the mouse / keyboard (the editor's play_pointer, ui_interact) counts without focus
    const bool pointerIn = focused || (in.simulatedDevices & kSimulatedPointer) != 0;
    const bool keysIn = focused || (in.simulatedDevices & kSimulatedKeyboard) != 0;
    // Fingers: the controls that play actions take theirs, one of the others is the pointer. The mouse, which follows the
    // first finger, is not asked then (a tool's simulated one is).
    UiTouches::Pointer touch;
    if (!(in.simulatedDevices & kSimulatedPointer)) {
        DocTouches target(*this);
        touch = touches_.update(in, target);
        target.follow();
    }
    // The mouse stays where the last finger was lifted: nothing is under it there, until it moves.
    if (touch.touching) {
        mouseRests_ = true;
        restingMouse_ = {in.mouseX, in.mouseY};
    } else if (mouseRests_ && (restingMouse_ != Vec2{in.mouseX, in.mouseY} || in.mousePressed || (in.simulatedDevices & kSimulatedPointer))) {
        mouseRests_ = false;
    }
    const float px = (touch.touching ? touch.position.x : in.mouseX) / inputScale_, py = (touch.touching ? touch.position.y : in.mouseY) / inputScale_;
    // (a locked cursor hides the mouse; a finger still presses what it touches)
    const bool pointing = pointerIn && (touch.touching ? touch.present : in.cursorMode != kCursorLocked && !mouseRests_);
    const auto inView = [&](float x, float y) { return x >= 0 && y >= 0 && x < viewWidth_ && y < viewHeight_; };
    bool pointerFree = pointing && inView(px, py);
    const bool pressed = touch.touching ? touch.pressed : (in.mousePressed & (1u << kMouseLeft)) != 0;
    const bool released = touch.touching ? touch.released : (in.mouseReleased & (1u << kMouseLeft)) != 0;
    if (!pointerIn || touch.touching) pointerHold_ = {};
    const bool down = touch.touching ? touch.down : pointerHold_.down((in.mouseButtons & (1u << kMouseLeft)) != 0, pressed, released);

    // menu navigation: the keyboard and every gamepad, or one local player's gamepad (UiSplitScreen.h)
    navigation_.read(in, dt, keysIn);
    auto key = [&](int sc) { return in.pressedOrRepeated(sc); };

    UiInputFrame base;
    base.down = down;
    base.pressed = pressed;
    base.released = released;
    // the right and middle buttons: pointer events only (UiPointerPressed / Released), as bits 1 and 2
    base.otherPressed = pointerIn ? (in.mousePressed & ((1u << kMouseRight) | (1u << kMouseMiddle))) : 0u;
    base.otherReleased = pointerIn ? (in.mouseReleased & ((1u << kMouseRight) | (1u << kMouseMiddle))) : 0u;
    base.wheel = {in.wheelX, in.wheel};
    base.dt = dt;
    if (keysIn) {
        base.typed = std::string_view(in.text, in.textLength);
        base.backspace = key(kKeyBackspace);
        base.del = key(kKeyDelete);
        base.left = key(kKeyLeft);
        base.right = key(kKeyRight);
        base.home = key(kKeyHome);
        base.end = key(kKeyEnd);
        base.lineUp = key(kKeyUp);
        base.lineDown = key(kKeyDown);
        base.pageUp = key(kKeyPageUp);
        base.pageDown = key(kKeyPageDown);
        base.enter = in.pressed[kKeyReturn] || in.pressed[kKeyPadEnter];
        base.escape = in.pressed[kKeyEscape] != 0;
        base.tab = key(kKeyTab);
        base.shift = in.keys[kKeyLShift] || in.keys[kKeyRShift];
        base.ctrl = in.keys[kKeyLCtrl] || in.keys[kKeyRCtrl];
        base.alt = in.keys[kKeyLAlt] || in.keys[kKeyRAlt];
        if (base.ctrl && !base.alt) {  // AltGr comes as Ctrl+Alt: it types, no shortcuts
            base.selectAll = key(kKeyA);
            base.copy = key(kKeyC);
            base.cut = key(kKeyX);
            base.paste = key(kKeyV);
        }
    }
    // the clipboard is ImGui's (the editor and tests swap in a private one: AppWindow::setPrivateClipboard)
    std::string clipboard;
    if (base.paste && ImGui::GetCurrentContext()) {
        if (const char* text = ImGui::GetClipboardText()) clipboard = text;
        base.clipboard = clipboard;
    }

    bool overUi = false, captured = false, keyboard = false, wantsText = false, modal = false;

    UiSurfaceHit frontHit;
    const Doc* front = pointerFree ? frontSurface(px, py, frontHit) : nullptr;

    // top first: the last document is drawn on top
    for (auto it = docs_.rbegin(); it != docs_.rend(); ++it) {
        Doc& d = *it;
        if (!d.visible()) continue;
        UiInputFrame f = base;
        // its pointer: the finger that came down on it, else the one all documents share
        const UiTouches::Pointer* own = touch.touching ? touches_.pointerOf(d.entity) : nullptr;
        const bool ownFinger = own && !own->shared;
        const float x = ownFinger ? own->position.x / inputScale_ : px, y = ownFinger ? own->position.y / inputScale_ : py;
        const bool here = ownFinger ? pointerIn && inView(x, y) : pointerFree;
        if (ownFinger) {
            f.down = own->down;
            f.pressed = own->pressed;
            f.released = own->released;
        }
        UiSurfaceHit hit;
        if (d.surface.valid && d.hold.held) {
            // a press goes on past the mesh's edge and behind whatever comes in between; lifted out there it is no click
            const bool on = heldPoint(d.surface, x, y, d.hold, f.pointer);
            f.hasPointer = (ownFinger ? pointerIn : pointing) && (on || !f.released);
        } else if (d.surface.valid) {
            if (ownFinger) f.hasPointer = here && frontSurface(x, y, hit) == &d;
            else if ((f.hasPointer = here && front == &d)) hit = frontHit;
            f.pointer = f.hasPointer ? hit.point : Vec2{-1e6f, -1e6f};
        } else {
            f.hasPointer = inDocument(d, x, y, f.pointer) && here;
        }
        if (keyboard) {  // one text field types
            f.typed = {};
            f.backspace = f.del = f.left = f.right = f.home = f.end = f.enter = f.escape = f.tab = false;
            f.lineUp = f.lineDown = f.pageUp = f.pageDown = false;
            f.selectAll = f.copy = f.cut = f.paste = false;
            f.clipboard = {};
        }
        // navigation: once a document above used a source, the documents below do not get it
        const UiNavigation::Nav nav = navigation_.forPlayer(d.player);
        f.navUp = nav.up;
        f.navDown = nav.down;
        f.navLeft = nav.left;
        f.navRight = nav.right;
        f.submit = nav.submit;
        f.cancel = nav.cancel;
        if (modal) f.navUp = f.navDown = f.navLeft = f.navRight = f.submit = f.cancel = false;
        if (modal) f.hasPointer = false;
        const UiInputResult r = d.ui->processInput(f);
        // the actions its sticks and buttons play, for the game code of this frame
        if (modal) d.ui->releaseControls();
        d.ui->controlValues(controlValues_);
        for (const UiInstance::ControlValue& v : controlValues_) {
            const std::string& action = d.ui->node(v.node).desc.action;
            in.holdOnScreen(inputActionHash(action.data(), action.size()), d.player, v.value.x, v.value.y);
        }
        if (r.copied && ImGui::GetCurrentContext()) ImGui::SetClipboardText(r.copied->c_str());
        const bool passThrough = (d.flags & kUiPassThrough) != 0;
        if ((r.pointerOver || r.pointerCaptured) && f.hasPointer) {
            if (!ownFinger) pointerFree = false;  // documents below do not get it
            if (!passThrough) overUi = true;
        }
        captured |= r.pointerCaptured && !passThrough;
        if (!r.pointerCaptured) d.hold = {};
        else if (d.surface.valid && f.pressed && f.hasPointer) d.hold = holdSurface(d.surface, hit);
        keyboard |= r.keyboardCaptured;
        if (r.navigationUsed) navigation_.used(d.player);
        wantsText |= r.wantsText;
        // in use: its texture is drawn every frame, and a moment longer for the transitions back
        constexpr float kUsedSeconds = 0.5f;
        if (!passThrough && (f.hasPointer || r.pointerCaptured || r.keyboardCaptured || r.wantsText || r.navigationUsed || !controlValues_.empty())) d.used = kUsedSeconds;
        else d.used = std::max(d.used - dt, 0.0f);
        if (d.flags & kUiModal) modal = true;
    }
    pointerOverUi_ = overUi || captured;

    // what the UI used, the game does not see
    if (touch.touching) {
        if (touch.ownsMouse) {  // (the fingers themselves: UiTouches)
            in.mouseButtons = in.mousePressed = in.mouseReleased = 0;
            in.mouseDeltaX = in.mouseDeltaY = 0.0f;
        }
    } else if (overUi || captured) {
        in.mousePressed = 0;
        in.mouseReleased = 0;
        in.wheel = in.wheelX = 0.0f;
    }
    if (!touch.touching && captured && (in.mouseButtons & (1u << kMouseLeft))) {
        in.mouseButtons &= ~(1u << kMouseLeft);  // the game does not see a press the UI took...
        pointerHold_.hidden();                   // ...but the UI keeps it until the release
    }
    if (keyboard) {
        std::memset(in.keys, 0, sizeof(in.keys));
        std::memset(in.pressed, 0, sizeof(in.pressed));
        in.repeatedCount = 0;
    }
    navigation_.apply(in);
    if (modal) {  // a pause menu: the game gets nothing at all
        std::memset(in.keys, 0, sizeof(in.keys));
        std::memset(in.pressed, 0, sizeof(in.pressed));
        in.mouseButtons = in.mousePressed = in.mouseReleased = 0;
        in.mouseDeltaX = in.mouseDeltaY = in.wheel = in.wheelX = 0.0f;
        in.gamepadButtons = in.gamepadPressed = 0;
        for (float& a : in.gamepadAxes) a = 0.0f;
        for (InputState::Gamepad& g : in.gamepads) {
            g.buttons = g.pressed = 0;
            for (float& a : g.axes) a = 0.0f;
        }
        in.touchCount = 0;
    }
    in.text[0] = 0;
    in.textLength = 0;
    in.textInput = wantsText ? 1 : 0;
}

bool UiWorld::pointerAt(const Doc& doc, Vec2 point, float& x, float& y) const {
    if (doc.surface.valid) {
        if (!surfaceToView(doc.surface, point, x, y)) return false;
    } else {
        x = doc.origin.x + point.x * doc.scale;
        y = doc.origin.y + point.y * doc.scale;
    }
    x *= inputScale_;
    y *= inputScale_;
    return true;
}

bool UiWorld::pointerBlocked(const Doc& doc, float x, float y) const {
    UiSurfaceHit hit;
    return doc.surface.valid && frontSurface(x / inputScale_, y / inputScale_, hit) != &doc;
}

void UiWorld::update(float dt) {
    sync();
    subscribeReactions();
    for (Doc& d : docs_) {
        if (!d.visible()) continue;
        GameScope game(*this, sourceOf(d));
        d.ui->update(dt, &game);
    }
}

// ============================================================================ UiSystem

UiSystem::UiSystem(ClientHost& client) : client_(client), ui_(client.world(), &client, true) {}

void UiSystem::preUpdate(World& /*world*/, float dt) {
    ME_PROFILE_SCOPE("UI input");
    ui_.processInput(client_.input(), dt);
}

void UiSystem::update(World& /*world*/, float dt) {
    ME_PROFILE_SCOPE("UI");
    static const perf::MetricId time = perf::metric("UI: update", perf::Unit::Milliseconds, perf::Kind::Time, "UI");
    static const perf::MetricId documents = perf::metric("UI: documents shown", perf::Unit::Count, perf::Kind::PerFrame, "UI");
    perf::Measure measure(time);
    ui_.update(dt);
    uint32_t shown = 0;
    for (const UiWorld::Doc& d : ui_.docs()) shown += d.visible() ? 1u : 0u;
    perf::add(documents, shown);
}

}  // namespace me::ui
