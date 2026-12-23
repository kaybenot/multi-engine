#include "TextureTable.h"

#include <algorithm>
#include <unordered_map>

#include "me/core/Log.h"

namespace me::render {

namespace {
constexpr uint32_t kFirstCapacity = 1024;

rhi::ResourceWrite writeOf(uint32_t place, const TextureTable::Entry& e) {
    rhi::ResourceWrite w = rhi::textureWrite(0, rhi::ResourceType::CombinedTextureSampler, e.view, rhi::Layout::ShaderReadOnly, e.sampler);
    w.arrayElement = place;
    return w;
}
}  // namespace

struct TextureTable::State {
    struct Place {
        Entry entry;
        uint32_t uses = 0;
    };
    rhi::Device* device = nullptr;  // null: the table is gone
    rhi::ResourceSetLayout layout;
    rhi::ResourceSet set;
    uint32_t capacity = 0;
    std::vector<Place> places;
    std::vector<uint32_t> free;
    std::unordered_map<uint64_t, std::vector<uint32_t>> byTexture;  // serial -> its places, one per sampler
    bool fullSaid = false;

    // Room for one more place: a bigger set with the same content (frames being recorded or drawn keep the old one).
    bool grow() {
        const uint32_t most = device->caps().resourceTables;
        const uint32_t wanted = std::min(most, std::max(kFirstCapacity, capacity > most / 2 ? most : capacity * 2));
        if (wanted <= capacity) return false;
        const rhi::ResourceSet bigger = device->createTable(layout, wanted);
        if (!bigger) return false;
        std::vector<rhi::ResourceWrite> writes;
        writes.reserve(places.size());
        for (uint32_t i = 0; i < places.size(); ++i) writes.push_back(writeOf(i, places[i].uses ? places[i].entry : places[0].entry));
        device->updateSet(bigger, writes);
        device->destroyTable(set);
        set = bigger;
        capacity = wanted;
        return true;
    }
    void drop(uint32_t place) {
        const auto it = byTexture.find(places[place].entry.serial);
        if (it == byTexture.end()) return;
        std::erase(it->second, place);
        if (it->second.empty()) byTexture.erase(it);
    }
    void write(uint32_t place, const Entry& entry) {
        const rhi::ResourceWrite w = writeOf(place, entry);
        device->updateSet(set, std::span<const rhi::ResourceWrite>(&w, 1));
    }
};

TextureTable::TextureTable(rhi::Device& device, rhi::ResourceSetLayout layout) : state_(std::make_shared<State>()) {
    state_->device = &device;
    state_->layout = layout;
}

TextureTable::~TextureTable() {
    state_->device->destroyTable(state_->set);
    state_->device = nullptr;
}

bool TextureTable::setFallback(const Entry& entry) {
    State& s = *state_;
    if (s.places.empty()) {
        s.places.push_back({entry, 1});
        return s.grow();
    }
    return false;
}

uint32_t TextureTable::acquire(const Entry& entry) {
    State& s = *state_;
    if (!entry.view || s.places.empty()) return 0;
    if (const auto it = s.byTexture.find(entry.serial); it != s.byTexture.end())
        for (const uint32_t place : it->second)
            if (s.places[place].entry.sampler == entry.sampler) {
                ++s.places[place].uses;
                return place;
            }
    uint32_t place = 0;
    if (!s.free.empty()) {
        place = s.free.back();
        s.free.pop_back();
    } else if (s.places.size() < s.capacity || s.grow()) {
        place = static_cast<uint32_t>(s.places.size());
        s.places.emplace_back();
    } else {
        if (!s.fullSaid) logError("the graphics card has no room for more than {} material textures at once: the rest is drawn white", s.capacity);
        s.fullSaid = true;
        return 0;
    }
    s.byTexture[entry.serial].push_back(place);
    s.places[place] = {entry, 1};
    s.write(place, entry);
    return place;
}

void TextureTable::release(uint32_t place) {
    State& s = *state_;
    if (place == 0 || place >= s.places.size() || s.places[place].uses == 0 || --s.places[place].uses > 0) return;
    s.drop(place);
    s.device->defer([state = state_, place] {
        if (!state->device) return;
        // (its texture may be gone soon: nothing may point at it by then)
        state->write(place, state->places[0].entry);
        state->free.push_back(place);
    });
}

void TextureTable::forget(uint64_t serial) {
    State& s = *state_;
    const auto it = s.byTexture.find(serial);
    if (it == s.byTexture.end()) return;
    const std::vector<uint32_t> places = std::move(it->second);
    s.byTexture.erase(it);
    for (const uint32_t place : places) s.places[place].entry = s.places[0].entry;
    s.device->defer([state = state_, places] {
        if (state->device)
            for (const uint32_t place : places) state->write(place, state->places[0].entry);
    });
}

rhi::ResourceSet TextureTable::set() const { return state_->set; }

TextureTable::Stats TextureTable::stats() const {
    return {static_cast<uint32_t>(state_->places.size() - state_->free.size()), state_->capacity};
}

}  // namespace me::render
