#include "ComponentTree.h"

#include <algorithm>
#include <cctype>

#include "me/editor/I18n.h"

namespace me::editor {

namespace {

bool isEngine(const ComponentDesc& d) { return d.name.rfind("MultiEngine.", 0) == 0; }

std::string shortOf(const std::string& name) {
    const size_t dot = name.rfind('.');
    return dot == std::string::npos ? name : name.substr(dot + 1);
}

std::string lower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::vector<std::string> segments(const std::string& category) {
    std::vector<std::string> out;
    std::string current;
    for (char c : category) {
        if (c == '/' || c == '\\') {
            if (!current.empty()) out.push_back(current);
            current.clear();
        } else {
            current += c;
        }
    }
    if (!current.empty()) out.push_back(current);
    // trimmed
    for (std::string& s : out) {
        while (!s.empty() && s.front() == ' ') s.erase(s.begin());
        while (!s.empty() && s.back() == ' ') s.pop_back();
    }
    std::erase_if(out, [](const std::string& s) { return s.empty(); });
    return out;
}

ComponentTreeNode& child(ComponentTreeNode& node, const std::string& name) {
    for (ComponentTreeNode& g : node.groups)
        if (g.name == name) return g;
    ComponentTreeNode g;
    g.name = name;
    g.game = node.game;
    g.key = node.key + "/" + name;
    node.groups.push_back(std::move(g));
    return node.groups.back();
}

void sortTree(ComponentTreeNode& node) {
    std::sort(node.groups.begin(), node.groups.end(), [](const ComponentTreeNode& a, const ComponentTreeNode& b) {
        if ((a.name == "Other") != (b.name == "Other")) return b.name == "Other";
        return lower(a.name) < lower(b.name);
    });
    std::sort(node.items.begin(), node.items.end(), [](const ComponentDesc* a, const ComponentDesc* b) { return lower(shortOf(a->name)) < lower(shortOf(b->name)); });
    for (ComponentTreeNode& g : node.groups) sortTree(g);
}

void collect(const ComponentTreeNode& node, const std::string& filter, std::vector<const ComponentDesc*>& out) {
    for (const ComponentTreeNode& g : node.groups) collect(g, filter, out);
    for (const ComponentDesc* d : node.items) {
        if (filter.empty() || lower(shortOf(d->name)).find(filter) != std::string::npos || lower(d->name).find(filter) != std::string::npos ||
            lower(componentGroupPath(*d, false)).find(filter) != std::string::npos || lower(componentGroupPath(*d, true)).find(filter) != std::string::npos)
            out.push_back(d);
    }
}

}  // namespace

size_t ComponentTreeNode::count() const {
    size_t n = items.size();
    for (const ComponentTreeNode& g : groups) n += g.count();
    return n;
}

ComponentTreeNode componentTree(const ComponentRegistry& registry, const std::function<bool(const ComponentDesc&)>& include) {
    ComponentTreeNode root;
    root.key = "";
    ComponentTreeNode game;
    game.name = "Game (C#)";
    game.key = "game";
    game.game = true;
    ComponentTreeNode engine;
    engine.key = "engine";
    for (size_t i = 0; i < registry.count(); ++i) {
        const ComponentDesc& d = registry.get(static_cast<ComponentId>(i));
        if (include && !include(d)) continue;
        ComponentTreeNode* node = isEngine(d) ? &engine : &game;
        std::vector<std::string> path = segments(d.category);
        if (path.empty()) path.push_back("Other");
        for (const std::string& s : path) node = &child(*node, s);
        node->items.push_back(&d);
    }
    sortTree(game);
    sortTree(engine);
    if (game.count()) root.groups.push_back(std::move(game));
    for (ComponentTreeNode& g : engine.groups) root.groups.push_back(std::move(g));
    return root;
}

std::string componentGroupPath(const ComponentDesc& desc, bool translate) {
    std::vector<std::string> path = segments(desc.category);
    if (path.empty()) path.push_back("Other");
    std::string out = isEngine(desc) ? std::string() : std::string(translate ? tr("Game (C#)") : "Game (C#)");
    for (const std::string& s : path) {
        if (!out.empty()) out += " / ";
        out += isEngine(desc) && translate ? std::string(tr(s.c_str())) : s;
    }
    return out;
}

std::string componentGroupLabel(const ComponentTreeNode& group) {
    if (group.key == "game") return tr("Game (C#)");
    return group.game ? group.name : std::string(tr(group.name.c_str()));
}

std::vector<const ComponentDesc*> searchComponentTree(const ComponentTreeNode& root, const std::string& lowerFilter) {
    std::vector<const ComponentDesc*> out;
    collect(root, lowerFilter, out);
    return out;
}

}  // namespace me::editor
