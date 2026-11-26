#include "Waveforms.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>

#include "me/audio/SoundFile.h"
#include "me/editor/EditorContext.h"
#include "me/runtime/Project.h"

namespace me::editor {
namespace fs = std::filesystem;

namespace {

constexpr char kMagic[8] = {'M', 'E', 'P', 'E', 'A', 'K', 'S', 1};
constexpr uint32_t kFramesPerPeak = 256;

struct Header {
    char magic[8];
    int64_t stamp;         // the sound file's time when the peaks were made
    uint64_t fileSize;
    uint32_t framesPerPeak;
    uint32_t sampleRate;
    uint32_t channels;
    uint32_t count;
    float seconds;
};

int64_t stampOf(const fs::path& file) {
    std::error_code ec;
    const auto t = fs::last_write_time(file, ec);
    return ec ? 0 : static_cast<int64_t>(t.time_since_epoch().count());
}

std::shared_ptr<Waveform> readPeaks(const fs::path& cacheFile, const fs::path& sound) {
    std::ifstream in(cacheFile, std::ios::binary);
    Header h{};
    if (!in.read(reinterpret_cast<char*>(&h), sizeof(h)) || std::memcmp(h.magic, kMagic, sizeof(kMagic)) != 0) return nullptr;
    std::error_code ec;
    if (h.stamp != stampOf(sound) || h.fileSize != fs::file_size(sound, ec) || h.count > (1u << 26)) return nullptr;  // the sound changed
    auto wave = std::make_shared<Waveform>();
    wave->framesPerPeak = h.framesPerPeak;
    wave->sampleRate = h.sampleRate;
    wave->channels = h.channels;
    wave->seconds = h.seconds;
    wave->peaks.resize(static_cast<size_t>(h.count) * 2);
    if (h.count && !in.read(reinterpret_cast<char*>(wave->peaks.data()), static_cast<std::streamsize>(wave->peaks.size() * sizeof(float)))) return nullptr;
    return wave;
}

void writePeaks(const fs::path& cacheFile, const fs::path& sound, const Waveform& wave) {
    std::error_code ec;
    fs::create_directories(cacheFile.parent_path(), ec);
    std::ofstream out(cacheFile, std::ios::binary | std::ios::trunc);
    Header h{};
    std::memcpy(h.magic, kMagic, sizeof(kMagic));
    h.stamp = stampOf(sound);
    h.fileSize = fs::file_size(sound, ec);
    h.framesPerPeak = wave.framesPerPeak;
    h.sampleRate = wave.sampleRate;
    h.channels = wave.channels;
    h.count = static_cast<uint32_t>(wave.count());
    h.seconds = wave.seconds;
    out.write(reinterpret_cast<const char*>(&h), sizeof(h));
    out.write(reinterpret_cast<const char*>(wave.peaks.data()), static_cast<std::streamsize>(wave.peaks.size() * sizeof(float)));
}

}  // namespace

WaveformCache::~WaveformCache() {
    if (!worker_.joinable()) return;
    {
        std::lock_guard lock(mutex_);
        quit_ = true;
    }
    wake_.notify_all();
    worker_.join();
}

void WaveformCache::workerMain() {
    for (;;) {
        Job job;
        uint64_t generation = 0;
        {
            std::unique_lock lock(mutex_);
            wake_.wait(lock, [this] { return quit_ || !jobs_.empty(); });
            if (quit_) return;
            job = std::move(jobs_.front());
            jobs_.pop_front();
            generation = jobGeneration_;
        }
        std::shared_ptr<Waveform> wave = readPeaks(job.cacheFile, job.file);
        if (!wave) {
            if (const auto sound = audio::decodeSoundFile(job.file, 0)) {
                wave = std::make_shared<Waveform>();
                wave->framesPerPeak = kFramesPerPeak;
                wave->sampleRate = sound->sampleRate;
                wave->channels = sound->channels;
                wave->seconds = static_cast<float>(static_cast<double>(sound->frames) / sound->sampleRate);
                wave->peaks = audio::soundPeaks(*sound, kFramesPerPeak);
                writePeaks(job.cacheFile, job.file, *wave);
            }
        }
        std::lock_guard lock(mutex_);
        if (generation == jobGeneration_) results_.emplace_back(job.id, std::move(wave));
    }
}

const Waveform* WaveformCache::get(EditorContext& context, AssetId sound) {
    {  // what the worker finished
        std::lock_guard lock(mutex_);
        for (auto& [id, wave] : results_) {
            Entry& e = entries_[id];
            e.failed = !wave;
            e.wave = std::move(wave);
        }
        results_.clear();
    }
    const auto [it, added] = entries_.try_emplace(sound);
    if (!added) return it->second.wave.get();
    const AssetInfo* info = context.assets().find(sound);
    if (!info || info->type != AssetType::Audio) {
        it->second.failed = true;
        return nullptr;
    }
    Job job{sound, info->path, context.project().libraryDir() / "AudioPeaks" / (AssetDatabase::idToString(sound) + ".peaks")};
    {
        std::lock_guard lock(mutex_);
        jobs_.push_back(std::move(job));
    }
    if (!worker_.joinable()) worker_ = std::thread([this] { workerMain(); });
    wake_.notify_one();
    return nullptr;
}

void WaveformCache::clear() {
    std::lock_guard lock(mutex_);
    jobs_.clear();
    results_.clear();
    ++jobGeneration_;
    entries_.clear();
}

void WaveformCache::draw(ImDrawList* dl, const Waveform& wave, ImVec2 min, ImVec2 max, float from, float to, ImU32 color, float gain) {
    if (wave.peaks.empty() || to <= from || max.x <= min.x) return;
    const ImVec2 clipMin = dl->GetClipRectMin(), clipMax = dl->GetClipRectMax();
    const float x0 = std::max(min.x, clipMin.x), x1 = std::min(max.x, clipMax.x);
    if (x1 <= x0) return;
    const float centre = (min.y + max.y) * 0.5f, half = (max.y - min.y) * 0.5f;
    const double peaksPerSecond = static_cast<double>(wave.sampleRate) / wave.framesPerPeak;
    const double secondsPerPixel = static_cast<double>(to - from) / static_cast<double>(max.x - min.x);
    const size_t count = wave.count();
    for (float x = std::floor(x0); x < x1; x += 1.0f) {
        const double t0 = from + static_cast<double>(x - min.x) * secondsPerPixel, t1 = t0 + secondsPerPixel;
        if (t1 < 0.0 || t0 > wave.seconds) continue;
        size_t a = static_cast<size_t>(std::max(0.0, t0 * peaksPerSecond));
        size_t b = static_cast<size_t>(std::max(0.0, t1 * peaksPerSecond)) + 1;
        if (a >= count) break;
        b = std::min(b, count);
        float lo = 0.0f, hi = 0.0f;
        // a stretch of many peaks under one pixel: every one counts (a click in a long sound stays visible)
        for (size_t i = a; i < b; ++i) {
            lo = std::min(lo, wave.peaks[i * 2]);
            hi = std::max(hi, wave.peaks[i * 2 + 1]);
        }
        lo = std::clamp(lo * gain, -1.0f, 1.0f);
        hi = std::clamp(hi * gain, -1.0f, 1.0f);
        const float y0 = centre - hi * half, y1 = centre - lo * half;
        dl->AddLine(ImVec2(x + 0.5f, std::min(y0, centre - 0.5f)), ImVec2(x + 0.5f, std::max(y1, centre + 0.5f)), color);
    }
}

}  // namespace me::editor
