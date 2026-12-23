#include "me/audio/ChainGraph.h"

#include <algorithm>
#include <cmath>
#include <map>

#include "me/audio/Plugin.h"

namespace me::audio {

namespace {

int indexOf(const std::vector<EffectElement>& chain, const std::string& id) {
    for (size_t i = 0; i < chain.size(); ++i)
        if (chain[i].id == id) return static_cast<int>(i);
    return -1;
}

EffectElement chainEnd(const char* id, const char* plugin) {
    EffectElement e;
    e.id = id;
    e.plugin = plugin;
    e.wired = true;
    return e;
}

}  // namespace

bool isChainEnd(const EffectElement& e) { return e.plugin == kChainInPlugin || e.plugin == kChainOutPlugin; }

bool chainWired(const std::vector<EffectElement>& chain) {
    return std::any_of(chain.begin(), chain.end(), [](const EffectElement& e) { return e.wired; });
}

ChainPlan planChain(const std::vector<EffectElement>& chain) {
    ChainPlan p;
    const int n = static_cast<int>(chain.size());
    p.inputs.resize(chain.size());
    int first = n, last = -1;  // the graph: from the first wired element to the last
    for (int i = 0; i < n; ++i)
        if (chain[static_cast<size_t>(i)].wired) {
            first = std::min(first, i);
            last = i;
        }
    if (last < 0) {
        for (int i = 0; i < n; ++i) {
            p.order.push_back(i);
            p.inputs[static_cast<size_t>(i)] = {{i - 1}};
        }
        p.output = {{n - 1}};
        return p;
    }
    // before the graph: one after another; the graph's "in" is what they give
    const ChainPlan::Input graphIn{first - 1};
    for (int i = 0; i < first; ++i) p.inputs[static_cast<size_t>(i)] = {{i - 1}};
    for (int i = first; i <= last; ++i) {
        const EffectElement& e = chain[static_cast<size_t>(i)];
        auto& in = p.inputs[static_cast<size_t>(i)];
        if (e.plugin == kChainInPlugin) {
            in = {graphIn};
            continue;
        }
        if (!e.wired) {  // (a hand-written mix of both: after the one before it)
            in = {{i - 1}};
            continue;
        }
        for (size_t k = 0; k < e.inputs.size(); ++k) {
            const EffectLink& l = e.inputs[k];
            const int from = indexOf(chain, l.from);
            const float gain = dbToGain(l.gainDb);
            if (from >= first && from <= last && from != i) in.push_back({from, gain, static_cast<int>(k)});
            else if (l.from == kChainInId) in.push_back({graphIn.from, gain, static_cast<int>(k)});
        }
    }
    // the order: an element after everything it takes; what is left when nothing is ready closes a loop, and loses the
    // links that are not ready
    std::vector<char> done(chain.size(), 0);
    for (int i = 0; i < first; ++i) p.order.push_back(i), done[static_cast<size_t>(i)] = 1;
    int left = last - first + 1;
    while (left > 0) {
        int next = -1;
        for (int i = first; i <= last && next < 0; ++i) {
            if (done[static_cast<size_t>(i)]) continue;
            const auto& in = p.inputs[static_cast<size_t>(i)];
            if (std::all_of(in.begin(), in.end(), [&](const ChainPlan::Input& l) { return l.from < first || done[static_cast<size_t>(l.from)]; })) next = i;
        }
        if (next < 0) {
            for (int i = first; i <= last && next < 0; ++i)
                if (!done[static_cast<size_t>(i)]) next = i;
            std::erase_if(p.inputs[static_cast<size_t>(next)], [&](const ChainPlan::Input& l) { return l.from >= first && !done[static_cast<size_t>(l.from)]; });
        }
        done[static_cast<size_t>(next)] = 1;
        p.order.push_back(next);
        --left;
    }
    // what the graph gives
    std::vector<ChainPlan::Input> graphOut;
    for (int i = first; i <= last && graphOut.empty(); ++i)
        if (chain[static_cast<size_t>(i)].plugin == kChainOutPlugin) graphOut = {{i}};
    if (graphOut.empty())
        for (int i = first; i <= last; ++i) {
            bool taken = false;
            for (int k = first; k <= last; ++k)
                for (const auto& l : p.inputs[static_cast<size_t>(k)]) taken = taken || l.from == i;
            if (!taken) graphOut.push_back({i});
        }
    for (int i = last + 1; i < n; ++i) {
        p.inputs[static_cast<size_t>(i)] = i == last + 1 ? graphOut : std::vector<ChainPlan::Input>{{i - 1}};
        p.order.push_back(i);
    }
    p.output = last + 1 < n ? std::vector<ChainPlan::Input>{{n - 1}} : graphOut;
    auto single = [](const std::vector<ChainPlan::Input>& in, int from) { return in.size() == 1 && in[0].from == from && in[0].gain == 1.0f; };
    p.linear = single(p.output, n - 1);
    for (int i = 0; i < n && p.linear; ++i) p.linear = p.order[static_cast<size_t>(i)] == i && single(p.inputs[static_cast<size_t>(i)], i - 1);
    return p;
}

bool chainReaches(const std::vector<EffectElement>& chain, const std::string& from, const std::string& to) {
    if (from == to) return true;
    std::vector<std::string> open{from}, seen{from};
    while (!open.empty()) {
        const std::string at = open.back();
        open.pop_back();
        for (const EffectElement& e : chain)
            for (const EffectLink& l : e.inputs) {
                if (l.from != at) continue;
                if (e.id == to) return true;
                if (std::find(seen.begin(), seen.end(), e.id) == seen.end()) seen.push_back(e.id), open.push_back(e.id);
            }
    }
    return false;
}

void wireChain(std::vector<EffectElement>& chain) {
    const bool whole = !chain.empty() && std::all_of(chain.begin(), chain.end(), [](const EffectElement& e) { return e.wired; }) &&
                       std::any_of(chain.begin(), chain.end(), [](const EffectElement& e) { return e.plugin == kChainInPlugin; }) &&
                       std::any_of(chain.begin(), chain.end(), [](const EffectElement& e) { return e.plugin == kChainOutPlugin; });
    if (whole) return;
    const ChainPlan plan = planChain(chain);
    auto links = [&](const std::vector<ChainPlan::Input>& in) {
        std::vector<EffectLink> out;
        for (const auto& l : in) out.push_back({l.from < 0 ? std::string(kChainInId) : chain[static_cast<size_t>(l.from)].id, l.gain == 1.0f ? 0.0f : 20.0f * std::log10(std::max(l.gain, 1e-6f))});
        return out;
    };
    std::vector<std::vector<EffectLink>> wired;
    for (size_t i = 0; i < chain.size(); ++i) wired.push_back(links(plan.inputs[i]));
    const std::vector<EffectLink> output = links(plan.output);
    bool haveIn = false, haveOut = false;
    for (size_t i = 0; i < chain.size(); ++i) {
        chain[i].wired = true;
        chain[i].inputs = chain[i].plugin == kChainInPlugin ? std::vector<EffectLink>{} : wired[i];
        haveIn = haveIn || chain[i].plugin == kChainInPlugin;
        haveOut = haveOut || chain[i].plugin == kChainOutPlugin;
    }
    if (!haveOut) {
        chain.push_back(chainEnd(kChainOutId, kChainOutPlugin));
        chain.back().inputs = output;
    }
    if (!haveIn) chain.insert(chain.begin(), chainEnd(kChainInId, kChainInPlugin));
    if (std::none_of(chain.begin(), chain.end(), [](const EffectElement& e) { return e.x != 0.0f || e.y != 0.0f; })) layoutChain(chain);
}

int addToChain(std::vector<EffectElement>& chain, std::string_view plugin) {
    EffectElement e;
    e.plugin = std::string(plugin);
    e.wired = chainWired(chain);
    for (int n = 1; e.id.empty() || indexOf(chain, e.id) >= 0; ++n) e.id = "fx" + std::to_string(n);
    chain.push_back(std::move(e));
    return static_cast<int>(chain.size()) - 1;
}

bool chainPlain(const std::vector<EffectElement>& chain) {
    return std::all_of(chain.begin(), chain.end(), isChainEnd) && planChain(chain).linear;
}

void removeFromChain(std::vector<EffectElement>& chain, const std::string& id) {
    const int at = indexOf(chain, id);
    if (at < 0) return;
    const std::vector<EffectLink> inputs = chain[static_cast<size_t>(at)].inputs;
    for (EffectElement& e : chain) {
        if (e.id == id) continue;
        for (size_t i = 0; i < e.inputs.size();) {
            if (e.inputs[i].from != id) {
                ++i;
                continue;
            }
            const float gain = e.inputs[i].gainDb;
            e.inputs.erase(e.inputs.begin() + static_cast<std::ptrdiff_t>(i));
            for (const EffectLink& l : inputs)
                if (std::none_of(e.inputs.begin(), e.inputs.end(), [&](const EffectLink& o) { return o.from == l.from; })) e.inputs.insert(e.inputs.begin() + static_cast<std::ptrdiff_t>(i++), {l.from, l.gainDb + gain});
        }
    }
    chain.erase(chain.begin() + at);
}

bool linkChain(std::vector<EffectElement>& chain, const std::string& from, const std::string& to) {
    const int a = indexOf(chain, from), b = indexOf(chain, to);
    if (b < 0 || (a < 0 && from != kChainInId)) return false;
    EffectElement& target = chain[static_cast<size_t>(b)];
    if (target.plugin == kChainInPlugin || (a >= 0 && chain[static_cast<size_t>(a)].plugin == kChainOutPlugin)) return false;
    if (std::any_of(target.inputs.begin(), target.inputs.end(), [&](const EffectLink& l) { return l.from == from; })) return false;
    if (chainReaches(chain, to, from)) return false;
    target.wired = true;
    target.inputs.push_back({from, 0.0f});
    return true;
}

bool unlinkChain(std::vector<EffectElement>& chain, const std::string& from, const std::string& to) {
    const int b = indexOf(chain, to);
    return b >= 0 && std::erase_if(chain[static_cast<size_t>(b)].inputs, [&](const EffectLink& l) { return l.from == from; }) > 0;
}

size_t chainEffects(const std::vector<EffectElement>& chain) {
    return static_cast<size_t>(std::count_if(chain.begin(), chain.end(), [](const EffectElement& e) {
        const PluginFactory* f = findPlugin(e.plugin);
        return !isChainEnd(e) && !(f && (f->info->flags & kPluginSpatial));
    }));
}

void layoutChain(std::vector<EffectElement>& chain, float columnWidth, float rowHeight) {
    const ChainPlan plan = planChain(chain);
    std::vector<int> column(chain.size(), 0);
    int deepest = 0;
    for (int i : plan.order) {
        for (const auto& l : plan.inputs[static_cast<size_t>(i)])
            if (l.from >= 0) column[static_cast<size_t>(i)] = std::max(column[static_cast<size_t>(i)], column[static_cast<size_t>(l.from)] + 1);
        deepest = std::max(deepest, column[static_cast<size_t>(i)]);
    }
    for (size_t i = 0; i < chain.size(); ++i)
        if (chain[i].plugin == kChainOutPlugin) column[i] = deepest;
    std::map<int, int> rows;
    for (int i : plan.order) {
        EffectElement& e = chain[static_cast<size_t>(i)];
        e.x = 40.0f + static_cast<float>(column[static_cast<size_t>(i)]) * columnWidth;
        e.y = 40.0f + static_cast<float>(rows[column[static_cast<size_t>(i)]]++) * rowHeight;
    }
}

}  // namespace me::audio
