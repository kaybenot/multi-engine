#include "TextureStreamer.h"

#include <algorithm>
#include <bit>
#include <cmath>

#include "me/core/Log.h"
#include "me/core/Profiler.h"
#include "me/render/TextureUpload.h"

namespace me::render {

// ================================================================================== who gets which level

namespace {
constexpr float kSlack = 0.1f;      // levels: a texture is not loaded sharper for less than this
constexpr float kLossSlack = 0.25f;  // levels: a limit that gives way by less than this changes nothing
constexpr float kMostLoss = 16.0f;

// The sharpest level at or below `level` an image may start with.
uint8_t startAt(const TexturePlan& t, int level) {
    for (int l = std::clamp(level, 0, static_cast<int>(t.tail)); l > 0; --l)
        if (t.canStart >> l & 1u) return static_cast<uint8_t>(l);
    return 0;
}

uint8_t levelWith(const TexturePlan& t, float loss) {
    const float need = t.want + loss * t.give;
    int level = need >= static_cast<float>(t.tail) ? t.tail : static_cast<int>(std::floor(std::max(need, 0.0f)));
    if (level < t.current && need > static_cast<float>(t.current) - kSlack) level = t.current;
    return startAt(t, std::min<int>(level, t.most));
}
}  // namespace

TexturePlanResult planTextureLevels(std::span<TexturePlan> textures, uint64_t limit, float loss) {
    TexturePlanResult r;
    const auto bytesAt = [&](float lost) {
        uint64_t total = 0;
        for (const TexturePlan& t : textures) total += t.bytesFrom[levelWith(t, lost)];
        return total;
    };
    r.wanted = bytesAt(0.0f);
    if (limit == 0) limit = UINT64_MAX;
    if (r.wanted > limit) {
        float low = 0.0f, high = kMostLoss;  // (high: fits, or nothing does)
        for (int i = 0; i < 12; ++i) {
            const float middle = (low + high) * 0.5f;
            (bytesAt(middle) <= limit ? high : low) = middle;
        }
        r.loss = high;
        if (loss > high && loss - high < kLossSlack) r.loss = loss;
    }
    std::vector<TexturePlan*> sharper;  // than they need to be
    for (TexturePlan& t : textures) {
        t.target = levelWith(t, r.loss);
        r.bytes += t.bytesFrom[t.target];
        if (t.current < t.target) sharper.push_back(&t);
    }
    // what is there stays while there is room, the longest unused goes first
    std::sort(sharper.begin(), sharper.end(), [](const TexturePlan* a, const TexturePlan* b) { return a->used > b->used; });
    for (TexturePlan* t : sharper)
        for (uint8_t l = t->current; l < t->target; ++l) {
            if (!(t->canStart >> l & 1u)) continue;
            const uint64_t more = t->bytesFrom[l] - t->bytesFrom[t->target];
            if (more > limit || r.bytes > limit - more) continue;
            t->target = l;
            r.bytes += more;
            break;
        }
    return r;
}

// ================================================================================== the textures

namespace {
constexpr uint64_t kAskedPlans = 20;  // require() without `keep` holds this many plans (about two seconds)
constexpr uint32_t kDropsPerFrame = 8;
constexpr uint64_t kReadPerFrame = uint64_t{1} << 20;  // without threads
constexpr rhi::Stages kReaders = rhi::stage::FragmentShader | rhi::stage::VertexShader | rhi::stage::ComputeShader;

void move(rhi::CommandList& cmd, rhi::Texture texture, rhi::Layout from, rhi::Layout to) {
    const auto stages = [](rhi::Layout l) { return l == rhi::Layout::Undefined ? rhi::stage::None : l == rhi::Layout::ShaderReadOnly ? kReaders : rhi::stage::AllTransfer; };
    const auto access = [](rhi::Layout l) -> rhi::Access {
        return l == rhi::Layout::Undefined       ? rhi::access::None
               : l == rhi::Layout::ShaderReadOnly ? rhi::access::ShaderSampledRead
               : l == rhi::Layout::TransferSrc    ? rhi::access::TransferRead
                                                  : rhi::access::TransferWrite;
    };
    // (what was only read needs no access to be made visible)
    const bool written = from == rhi::Layout::TransferDst;
    rhi::imageBarrier(cmd, texture, rhi::aspect::Color, from, to, stages(from), written ? access(from) : rhi::access::None, stages(to), access(to));
}
}  // namespace

void TextureStreamer::Reader::read(uint64_t bytes) {
    if (state.load(std::memory_order_acquire) != 0) return;
    ME_PROFILE_SCOPE("Textures: read levels");
    constexpr uint64_t kStep = uint64_t{4} << 20;  // (between steps it notices that nobody waits for it any more)
    std::string error;
    int result = 0;
    while (result == 0 && bytes > 0 && state.load(std::memory_order_relaxed) == 0) {
        const uint32_t l = first + level, rows = file->levelRows(l);
        const uint64_t rowBytes = textureLevelBytes(file->stored, file->levelWidth(l), 1);
        const uint32_t some = static_cast<uint32_t>(std::clamp<uint64_t>(std::min(bytes, kStep) / rowBytes, 1, rows - row));
        if (!readTextureRows(*file, l, row, some, to + offsets[level], &error)) {
            logWarn("texture: a sharper level cannot be read ({})", error);
            result = -1;
            break;
        }
        bytes -= std::min(bytes, rowBytes * some);
        row += some;
        if (row < rows) continue;
        row = 0;
        if (++level == offsets.size()) result = 1;
    }
    int reading = 0;
    if (result != 0) state.compare_exchange_strong(reading, result, std::memory_order_acq_rel);
}

TextureStreamer::~TextureStreamer() { clear(); }

void TextureStreamer::clear() {
    for (auto& [asset, s] : streams_) drop(std::move(s.load));
    streams_.clear();
    order_.clear();
    sweepDropped(true);
}

void TextureStreamer::add(uint64_t asset, std::shared_ptr<const TextureFile> file, rhi::Texture image) {
    remove(asset);
    Stream s;
    for (uint32_t l = 0; l < file->levels; ++l) {
        s.bytesFrom[l] = file->bytesFrom(l);
        if (file->canStart(l)) s.canStart |= 1u << l;
    }
    s.first = s.target = static_cast<uint8_t>(file->tailLevel);
    s.want = static_cast<float>(file->tailLevel);
    s.image = image;
    s.file = std::move(file);
    streams_.emplace(asset, std::move(s));
}

void TextureStreamer::remove(uint64_t asset) {
    const auto it = streams_.find(asset);
    if (it == streams_.end()) return;
    drop(std::move(it->second.load));
    streams_.erase(it);
}

uint32_t TextureStreamer::firstLevel(uint64_t asset) const {
    const auto it = streams_.find(asset);
    return it != streams_.end() ? it->second.first : 0;
}

const TextureFile* TextureStreamer::file(uint64_t asset) const {
    const auto it = streams_.find(asset);
    return it != streams_.end() ? it->second.file.get() : nullptr;
}

uint8_t TextureStreamer::levelFor(const Stream& s, uint32_t side) const {
    uint32_t level = 0;
    while (level < s.file->tailLevel && std::max(s.file->levelWidth(level + 1), s.file->levelHeight(level + 1)) >= side) ++level;
    while (level > 0 && !(s.canStart >> level & 1u)) --level;
    return static_cast<uint8_t>(level);
}

bool TextureStreamer::require(uint64_t asset, uint32_t side, bool keep) {
    const auto it = streams_.find(asset);
    if (it == streams_.end()) return true;
    Stream& s = it->second;
    const uint8_t level = levelFor(s, side);
    if (keep) s.kept = std::min(s.kept, level);
    if (s.asked == 0xFF || level <= s.asked || planned_ - s.askedAt > 1) {
        s.asked = level;
        s.askedAt = planned_;
    }
    if (s.first <= level || s.broken) return true;
    s.target = std::min(s.target, level);  // (now, not at the next plan)
    if (std::find(order_.begin(), order_.end(), asset) == order_.end()) order_.insert(order_.begin(), asset);
    return false;
}

void TextureStreamer::beginWants() {
    for (auto& [asset, s] : streams_) {
        s.want = static_cast<float>(s.file->tailLevel);
        s.wanted = s.inView = false;
    }
}

void TextureStreamer::want(uint64_t asset, float level, bool inView) {
    const auto it = streams_.find(asset);
    if (it == streams_.end()) return;
    Stream& s = it->second;
    s.want = std::min(s.want, std::max(level, 0.0f));
    s.wanted = true;
    s.inView |= inView;
}

void TextureStreamer::plan(uint64_t otherBytes, int64_t freeBytes) {
    ++planned_;
    if (streams_.empty()) return;
    ME_PROFILE_SCOPE("Textures: who gets which level");
    std::vector<TexturePlan> plans;
    std::vector<std::pair<uint64_t, Stream*>> owners;
    plans.reserve(streams_.size());
    owners.reserve(streams_.size());
    uint64_t bytes = 0;
    for (auto& [asset, s] : streams_) {
        if (s.wanted) s.used = planned_;
        if (s.asked != 0xFF && planned_ - s.askedAt > kAskedPlans) s.asked = 0xFF;
        TexturePlan t;
        t.bytesFrom = s.bytesFrom.data();
        t.canStart = s.canStart;
        t.tail = static_cast<uint8_t>(s.file->tailLevel);
        t.current = s.load ? static_cast<uint8_t>(s.load->first) : s.first;
        t.most = std::min(s.kept, s.asked);
        if (s.broken) t.most = 0xFF, t.tail = std::max(t.tail, s.first);
        t.want = s.broken ? static_cast<float>(s.first) : s.want;
        t.give = s.inView ? 1.0f : 2.0f;
        t.used = s.used;
        plans.push_back(t);
        owners.emplace_back(asset, &s);
        bytes += s.bytesFrom[s.first] + (s.load ? s.bytesFrom[s.load->first] : 0);
    }
    // the project's limit, and the graphics card's: what is there and what is still free
    uint64_t limit = settings.memory ? std::max<uint64_t>(settings.memory > otherBytes ? settings.memory - otherBytes : 0, 1) : 0;
    if (freeBytes != INT64_MAX) limit = std::min(limit ? limit : UINT64_MAX, static_cast<uint64_t>(std::max<int64_t>(static_cast<int64_t>(bytes) + freeBytes, 1)));
    const TexturePlanResult r = planTextureLevels(plans, limit, loss_);
    loss_ = r.loss;
    wantedBytes_ = r.wanted;

    std::vector<std::pair<float, uint64_t>> sharper;
    for (size_t i = 0; i < plans.size(); ++i) {
        Stream& s = *owners[i].second;
        s.target = plans[i].target;
        if (s.broken && s.target < s.first) s.target = s.first;
        if (s.load && s.target > s.load->first) drop(std::move(s.load));  // (nobody needs it any more)
        if (s.target >= s.first) continue;
        // what is asked for by name first, then what is furthest from what it should be, seen before unseen
        const float missing = static_cast<float>(s.first) - std::max(s.want, static_cast<float>(s.target)) - (s.inView ? 0.0f : 4.0f) +
                              (std::min(s.kept, s.asked) < s.first ? 32.0f : 0.0f);
        sharper.emplace_back(-missing, owners[i].first);
    }
    std::sort(sharper.begin(), sharper.end());
    order_.clear();
    for (const auto& [missing, asset] : sharper) order_.push_back(asset);
}

rhi::Texture TextureStreamer::createImage(const TextureFile& file, uint32_t first) {
    rhi::TextureDesc td;
    td.format = gpuTextureFormat(file.format, file.srgb);
    td.width = file.levelWidth(first);
    td.height = file.levelHeight(first);
    td.mips = file.levels - first;
    td.usage = rhi::texture_usage::Sampled | rhi::texture_usage::TransferDst | rhi::texture_usage::TransferSrc;
    td.name = "Texture";
    return device_.createTexture(td);
}

bool TextureStreamer::start(Stream& s) {
    auto load = std::make_unique<Load>();
    load->reader = std::make_shared<Reader>();
    load->reader->file = s.file;
    load->reader->first = load->first = load->level = s.target;
    for (uint32_t l = s.target; l < s.first; ++l) {
        load->reader->offsets.push_back(load->bytes);
        load->bytes += (s.file->levelBytes(l) + 255) / 256 * 256;
    }
    load->staging = device_.createBuffer({load->bytes, rhi::buffer_usage::TransferSrc, rhi::Memory::Upload, "Texture streaming"});
    auto* mapped = load->staging ? static_cast<uint8_t*>(device_.mapped(load->staging)) : nullptr;
    if (mapped) load->image = createImage(*s.file, s.target);
    if (!load->image) {  // no memory left: another try when the next plan still wants it
        if (load->staging) device_.destroyBuffer(load->staging);
        s.target = s.first;
        return false;
    }
    load->reader->to = mapped;
    if (kThreads) load->job = JobSystem::instance().run([reader = load->reader] { reader->read(UINT64_MAX); }, JobSystem::Priority::Background);
    s.load = std::move(load);
    return true;
}

void TextureStreamer::drop(std::unique_ptr<Load> load) {
    if (!load) return;
    load->reader->state.store(-1, std::memory_order_release);
    dropped_.push_back(std::move(load));
}

void TextureStreamer::sweepDropped(bool wait) {
    std::erase_if(dropped_, [&](const std::unique_ptr<Load>& load) {
        if (load->job.valid() && !load->job.done()) {
            if (!wait) return false;
            JobSystem::instance().wait(load->job);
        }
        device_.destroyBuffer(load->staging);
        device_.destroyTexture(load->image);
        return true;
    });
}

// Rows of blocks of the levels that were read, up to `budget` bytes (at least one row).
uint64_t TextureStreamer::copyRows(rhi::CommandList& cmd, const Stream& s, Load& load, uint64_t budget) {
    const TextureFile& f = *s.file;
    const uint32_t block = isCompressed(f.format) ? 4 : 1;
    std::vector<rhi::BufferTextureCopy> copies;
    uint64_t copied = 0;
    if (!load.begun) {
        load.begun = true;
        move(cmd, load.image, rhi::Layout::Undefined, rhi::Layout::TransferDst);
    }
    while (load.level < load.first + load.reader->offsets.size() && (copied == 0 || copied < budget)) {
        const uint32_t w = f.levelWidth(load.level), h = f.levelHeight(load.level);
        const uint32_t rows = (h + block - 1) / block;
        const uint64_t rowBytes = textureLevelBytes(f.format, w, block == 4 ? 4 : 1);
        const uint32_t some = static_cast<uint32_t>(std::clamp<uint64_t>((budget - std::min(copied, budget)) / rowBytes, 1, rows - load.row));
        rhi::BufferTextureCopy c;
        c.bufferOffset = load.reader->offsets[load.level - load.first] + rowBytes * load.row;
        c.texture.mip = load.level - load.first;
        c.texture.y = static_cast<int32_t>(load.row * block);
        c.texture.width = w;
        c.texture.height = std::min(some * block, h - load.row * block);
        device_.flush(load.staging, c.bufferOffset, rowBytes * some);
        copies.push_back(c);
        copied += rowBytes * some;
        load.row += some;
        if (load.row == rows) {
            load.row = 0;
            ++load.level;
        }
    }
    if (!copies.empty()) cmd.copyBufferToTexture(load.staging, load.image, rhi::Layout::TransferDst, copies);
    uploaded_ += copied;
    return copied;
}

void TextureStreamer::finish(rhi::CommandList& cmd, Stream& s, rhi::Texture image, uint32_t first, bool fresh) {
    const uint32_t shared = std::max<uint32_t>(first, s.first);  // the sharpest level both have
    std::vector<rhi::TextureCopy> copies;
    for (uint32_t l = shared; l < s.file->levels; ++l) {
        rhi::TextureCopy c;
        c.src.mip = l - s.first;
        c.dst.mip = l - first;
        c.src.width = c.dst.width = s.file->levelWidth(l);
        c.src.height = c.dst.height = s.file->levelHeight(l);
        copies.push_back(c);
    }
    if (fresh) move(cmd, image, rhi::Layout::Undefined, rhi::Layout::TransferDst);
    move(cmd, s.image, rhi::Layout::ShaderReadOnly, rhi::Layout::TransferSrc);
    cmd.copyTexture(s.image, rhi::Layout::TransferSrc, image, rhi::Layout::TransferDst, copies);
    move(cmd, s.image, rhi::Layout::TransferSrc, rhi::Layout::ShaderReadOnly);  // (something of this frame may still show it)
    move(cmd, image, rhi::Layout::TransferDst, rhi::Layout::ShaderReadOnly);
    s.image = image;
    s.first = static_cast<uint8_t>(first);
}

void TextureStreamer::update(rhi::CommandList& cmd, const Swapped& swapped) {
    if (!dropped_.empty()) sweepDropped(false);
    if (streams_.empty()) return;
    if (frame_ != device_.frameNumber()) {  // (several views are drawn in a frame)
        frame_ = device_.frameNumber();
        leftThisFrame_ = std::max<uint64_t>(settings.uploadPerFrame, 1);
    }
    ME_PROFILE_SCOPE("Textures: streaming");
    // first those that get smaller: they make room
    uint32_t drops = 0;
    uint64_t inFlight = 0;
    uint32_t reading = 0;
    for (auto& [asset, s] : streams_) {
        if (s.load) {
            if (!kThreads && reading == 0) s.load->reader->read(kReadPerFrame);  // (a page without threads: a bit in every frame)
            inFlight += s.load->bytes;
            reading += s.load->reader->state.load(std::memory_order_acquire) == 0;
            continue;
        }
        if (s.target <= s.first || drops >= kDropsPerFrame) continue;
        const rhi::Texture image = createImage(*s.file, s.target);
        if (!image) continue;
        ++drops;
        finish(cmd, s, image, s.target, true);
        swapped(asset, image, s.first, false);
    }
    // what was read goes to the GPU
    for (auto& [asset, s] : streams_) {
        if (!s.load) continue;
        const int read = s.load->reader->state.load(std::memory_order_acquire);
        if (read == 0) continue;
        if (read < 0) {
            s.broken = true;
            s.target = s.first;
            drop(std::move(s.load));
            continue;
        }
        if (leftThisFrame_ == 0) continue;
        leftThisFrame_ -= std::min(leftThisFrame_, copyRows(cmd, s, *s.load, leftThisFrame_));
        if (s.load->level < s.load->first + s.load->reader->offsets.size()) continue;
        const rhi::Texture image = s.load->image;
        const uint32_t first = s.load->first;
        finish(cmd, s, image, first, false);
        inFlight -= s.load->bytes;
        device_.destroyBuffer(s.load->staging);  // (once the GPU is done with this frame)
        s.load.reset();
        swapped(asset, image, first, true);
    }
    // and the next ones are read; not too many at once, they share the job threads with the game
    const uint32_t atOnce = std::max(1u, JobSystem::instance().workers() / 2);
    size_t done = 0;
    for (; done < order_.size() && reading < atOnce; ++done) {
        const auto it = streams_.find(order_[done]);
        if (it == streams_.end()) continue;
        Stream& s = it->second;
        if (s.load || s.broken || s.target >= s.first) continue;
        const uint64_t bytes = s.bytesFrom[s.target] - s.bytesFrom[s.first];
        if (inFlight > 0 && inFlight + bytes > settings.inFlight) break;
        if (!start(s)) break;
        inFlight += bytes;
        ++reading;
    }
    order_.erase(order_.begin(), order_.begin() + static_cast<std::ptrdiff_t>(done));
}

TextureStreamer::Stats TextureStreamer::stats() const {
    Stats r;
    r.textures = static_cast<uint32_t>(streams_.size());
    for (const auto& [asset, s] : streams_) {
        r.bytes += s.bytesFrom[s.first];
        r.waiting += s.target < s.first || s.load != nullptr;
    }
    r.wanted = wantedBytes_;
    r.uploaded = uploaded_;
    r.loss = loss_;
    return r;
}

}  // namespace me::render
