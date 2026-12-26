#pragma once
// Textures whose sharp levels come and go (docs/design/texture-streaming.md). A streamed texture is an image with its levels
// from some `first` one to the smallest; another sharpness is another image, which gets the levels both have from the old one
// on the GPU and the others from the file: read (and unpacked) by a background job straight into memory the GPU copies from,
// then copied a few megabytes per frame. The image in use changes only when the new one is whole.
//
// planTextureLevels() decides who gets which level within the memory limit; it is a function of numbers alone. What the
// picture needs is worked out by the renderer (TextureWants.cpp).
#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <unordered_map>
#include <vector>

#include "me/assets/TextureFile.h"
#include "me/core/JobSystem.h"
#include "me/rhi/CommandList.h"
#include "me/rhi/Rhi.h"

namespace me::render {

struct TexturePlan {
    // what is known
    const uint64_t* bytesFrom = nullptr;  // per level: bytes of an image that starts with it
    uint32_t canStart = ~0u;              // a bit per level an image may start with (always the tail's)
    uint8_t tail = 0;                     // the least sharp level it can start with
    uint8_t current = 0;                  // it starts with now
    uint8_t most = 0xFF;                  // it must have this level, whatever the limit (0xFF: nothing asked)
    float want = 0.0f;                    // the level the picture needs (0: the sharpest; at tail or above: none)
    float give = 1.0f;                    // how many levels it loses for each level the others lose to stay within the limit
    uint64_t used = 0;                    // when it was needed last (any clock)
    // the answer
    uint8_t target = 0;
};
struct TexturePlanResult {
    uint64_t bytes = 0;   // of all targets
    uint64_t wanted = 0;  // without the limit
    float loss = 0.0f;    // levels lost to stay within it
};
/// `limit`: bytes (0: none). `loss`: of the last plan (a limit that binds does not make textures jump to and fro).
TexturePlanResult planTextureLevels(std::span<TexturePlan> textures, uint64_t limit, float loss);

class TextureStreamer {
public:
    explicit TextureStreamer(rhi::Device& device) : device_(device) {}
    ~TextureStreamer();  // waits for the jobs
    TextureStreamer(const TextureStreamer&) = delete;
    TextureStreamer& operator=(const TextureStreamer&) = delete;

    struct Settings {
        uint64_t memory = 0;                        // bytes of all textures (0: no limit)
        uint64_t uploadPerFrame = uint64_t{8} << 20;  // copied to the GPU in a frame (at least one row of blocks)
        uint64_t inFlight = uint64_t{64} << 20;       // read ahead of the copies (one texture always fits)
        bool operator==(const Settings&) const = default;
    };
    Settings settings;

    /// A texture whose image now holds the tail of `file`.
    void add(uint64_t asset, std::shared_ptr<const TextureFile> file, rhi::Texture image);
    void remove(uint64_t asset);
    void clear();
    bool contains(uint64_t asset) const { return streams_.contains(asset); }
    size_t size() const { return streams_.size(); }
    /// The level its image starts with.
    uint32_t firstLevel(uint64_t asset) const;
    const TextureFile* file(uint64_t asset) const;

    /// It must have a side of at least `side` texels (or all it has) as long as this is asked for. True: it has.
    /// `keep`: from now on, not only while it is asked for.
    bool require(uint64_t asset, uint32_t side, bool keep = false);
    /// All of its levels are in `image` from now on (loaded by the caller): it is no longer streamed.
    void replaceWhole(uint64_t asset) { remove(asset); }

    /// What the picture needs, for plan(): between beginWants() and plan(), for every texture that is shown.
    void beginWants();
    void want(uint64_t asset, float level, bool inView);
    /// Decides who gets which level. `otherBytes`: textures that are not streamed; `freeBytes`: what the graphics card can
    /// still take, negative when it has too much already (INT64_MAX: not known).
    void plan(uint64_t otherBytes, int64_t freeBytes);

    /// Once a frame while recording, before anything draws: goes on with the loads. `swapped` gets every image that takes the
    /// place of an earlier one (which stays valid for this frame's commands and is the caller's to destroy).
    using Swapped = std::function<void(uint64_t asset, rhi::Texture image, uint32_t first, bool sharper)>;
    void update(rhi::CommandList& cmd, const Swapped& swapped);

    struct Stats {
        uint32_t textures = 0, waiting = 0;  // waiting: get sharper levels now, or soon
        uint64_t bytes = 0;                  // of the streamed ones' images
        uint64_t wanted = 0;
        uint64_t uploaded = 0;               // bytes copied so far
        float loss = 0.0f;
    };
    Stats stats() const;

private:
    // Reads levels into the staging buffer; shared with the job that does it.
    struct Reader {
        std::shared_ptr<const TextureFile> file;
        uint8_t* to = nullptr;
        uint32_t first = 0;
        std::vector<uint64_t> offsets;  // of the levels first.. in the staging buffer
        uint32_t level = 0, row = 0;    // the next to read, counted from `first`
        std::atomic<int> state{0};      // 0: being read, 1: there, -1: could not be read, or given up
        void read(uint64_t bytes);      // about as many of the file, or all that is left
    };
    struct Load {
        rhi::Texture image;
        uint32_t first = 0;
        rhi::Buffer staging;
        uint64_t bytes = 0;  // of the staging buffer
        std::shared_ptr<Reader> reader;
        JobSystem::Handle job;
        bool begun = false;
        uint32_t level = 0, row = 0;  // the next to copy (row: of blocks)
    };
    struct Stream {
        std::shared_ptr<const TextureFile> file;
        std::array<uint64_t, TextureFile::kMaxLevels> bytesFrom{};
        uint32_t canStart = 0;
        rhi::Texture image;
        uint8_t first = 0, target = 0;
        uint8_t kept = 0xFF, asked = 0xFF;  // require()
        uint64_t askedAt = 0;               // plan
        float want = 0.0f;
        bool wanted = false, inView = false;
        uint64_t used = 0;
        bool broken = false;                // a level could not be read: it stays as it is
        std::unique_ptr<Load> load;
    };
    uint8_t levelFor(const Stream& s, uint32_t side) const;
    rhi::Texture createImage(const TextureFile& file, uint32_t first);
    bool start(Stream& s);
    // Copies what both images have and makes the new one ready to be sampled.
    void finish(rhi::CommandList& cmd, Stream& s, rhi::Texture image, uint32_t first, bool fresh);
    uint64_t copyRows(rhi::CommandList& cmd, const Stream& s, Load& load, uint64_t budget);
    void drop(std::unique_ptr<Load> load);
    void sweepDropped(bool wait);

    rhi::Device& device_;
    std::unordered_map<uint64_t, Stream> streams_;
    std::vector<uint64_t> order_;                 // who is loaded next, the most missed first
    std::vector<std::unique_ptr<Load>> dropped_;  // given up while their jobs run
    uint64_t planned_ = 0, wantedBytes_ = 0, uploaded_ = 0;
    uint64_t frame_ = UINT64_MAX, leftThisFrame_ = 0;
    float loss_ = 0.0f;
};

}  // namespace me::render
