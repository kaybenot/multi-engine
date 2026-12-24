#include "WebOutput.h"

#include <algorithm>
#include <chrono>

#include <emscripten/em_js.h>
#include <emscripten/eventloop.h>

#include "me/core/JobSystem.h"  // kThreads
#include "me/core/WebPage.h"

namespace me::audio {
namespace {

constexpr double kTimer = 0.010;     // seconds between feeds when the page's thread is free
constexpr double kLeadDecay = 0.05;  // the lead shrinks by this share a second when the page got faster

// The processor on the browser's audio thread: plays the blocks it is sent in order and tells the page how far it is.
// When it runs out of sound the last sample fades (no click).
constexpr const char* kProcessor = R"js(
registerProcessor('me-output', class extends AudioWorkletProcessor {
  constructor() {
    super();
    this.blocks = [];  // interleaved stereo
    this.at = 0;       // in blocks[0]
    this.played = this.missed = this.calls = this.left = this.right = 0;
    this.port.onmessage = (e) => { if (e.data) this.blocks.push(e.data); else this.closed = true; };
  }
  process(_, outputs) {
    const [left, right] = outputs[0];
    let i = 0;
    while (i < left.length && this.blocks.length) {
      const block = this.blocks[0];
      while (i < left.length && this.at < block.length) {
        left[i] = block[this.at++];
        right[i++] = block[this.at++];
      }
      if (this.at >= block.length) {
        this.blocks.shift();
        this.at = 0;
      }
    }
    if (i) {
      this.left = left[i - 1];
      this.right = right[i - 1];
      this.played += i;
    }
    if (i < left.length) {
      if (this.played) this.missed += left.length - i;
      for (; i < left.length; ++i) {
        left[i] = this.left *= 0.98;
        right[i] = this.right *= 0.98;
      }
    }
    if (++this.calls % 4 === 0) this.port.postMessage([this.played, (currentFrame + left.length) / sampleRate, this.missed]);
    return !this.closed;
  }
});
)js";

}  // namespace

// The page's side: one output (globalThis.meAudioOutput).
EM_JS(int, meWebAudioOpen, (int rate, const char* processor), {
    const Context = globalThis.AudioContext || globalThis.webkitAudioContext;
    if (!Context || typeof document === 'undefined') return 0;
    let context;
    try {
        context = new Context({ sampleRate: rate, latencyHint: 'interactive' });
    } catch (e) {
        console.warn('audio: ' + e.message);
        return 0;
    }
    if (!context.audioWorklet) {
        context.close();
        return 0;
    }
    const out = { context, node: null, paused: false, written: 0, played: 0, reported: 0, missed: 0 };
    out.wake = () => {
        if (!out.paused && !document.hidden && context.state !== 'running') context.resume().catch(() => {});
    };
    out.visibility = () => { if (document.hidden) context.suspend(); else out.wake(); };
    out.events = ['keydown', 'mousedown', 'pointerup', 'touchend', 'click'];
    for (const type of out.events) window.addEventListener(type, out.wake, true);
    document.addEventListener('visibilitychange', out.visibility);
    const url = URL.createObjectURL(new Blob([UTF8ToString(processor)], { type: 'text/javascript' }));
    context.audioWorklet.addModule(url).then(() => {
        if (context.state === 'closed') return;
        const node = new AudioWorkletNode(context, 'me-output', { numberOfInputs: 0, outputChannelCount: [2] });
        node.port.onmessage = (e) => { [out.played, out.reported, out.missed] = e.data; };
        node.connect(context.destination);
        out.reported = context.currentTime;
        out.node = node;
        out.wake();
    }).catch((e) => console.error('audio: the page stays silent: ' + e.message)).finally(() => URL.revokeObjectURL(url));
    globalThis.meAudioOutput = out;
    return context.sampleRate;
});

EM_JS(void, meWebAudioClose, (), {
    const out = globalThis.meAudioOutput;
    if (!out) return;
    for (const type of out.events) window.removeEventListener(type, out.wake, true);
    document.removeEventListener('visibilitychange', out.visibility);
    if (out.node) {
        out.node.port.postMessage(null);
        out.node.disconnect();
    }
    out.context.close();
    globalThis.meAudioOutput = undefined;
});

// 0 locked, 1 playing, 2 stopped
EM_JS(int, meWebAudioState, (), {
    const out = globalThis.meAudioOutput;
    if (out.paused || document.hidden) return 2;
    return out.node && out.context.state === 'running' ? 1 : 0;
});

EM_JS(void, meWebAudioPause, (int paused), {
    const out = globalThis.meAudioOutput;
    out.paused = !!paused;
    if (paused) out.context.suspend();
    else out.wake();
});

// Frames sent and not played yet: the worklet's last report, moved on by the time since then.
EM_JS(double, meWebAudioQueued, (), {
    const out = globalThis.meAudioOutput;
    const since = Math.max(0, out.context.currentTime - out.reported) * out.context.sampleRate;
    return Math.max(0, out.written - out.played - since);
});

EM_JS(int, meWebAudioMissed, (), { return globalThis.meAudioOutput.missed; });

EM_JS(void, meWebAudioWrite, (const float* stereo, int frames), {
    const out = globalThis.meAudioOutput;
    const block = HEAPF32.slice(stereo >> 2, (stereo >> 2) + frames * 2);
    out.written += frames;
    out.node.port.postMessage(block, [block.buffer]);
});

// Seconds the browser and the system hold a sample; and of those, what the browser asks for at once.
EM_JS(double, meWebAudioDeviceLatency, (), {
    const context = globalThis.meAudioOutput.context;
    return (context.baseLatency || 0) + (context.outputLatency || 0);
});
EM_JS(double, meWebAudioBurst, (), { return globalThis.meAudioOutput.context.baseLatency || 0; });

uint32_t WebOutput::open(uint32_t sampleRate, uint32_t blockFrames, float maxLeadSeconds, void (*timer)(void*), void* user) {
    close();
    rate_ = static_cast<uint32_t>(onPage([&] { return meWebAudioOpen(static_cast<int>(sampleRate), kProcessor); }));
    if (!rate_) return 0;
    minLead_ = 2.0 * blockFrames / rate_ + onPage([&] { return meWebAudioBurst(); });
    maxLead_ = std::max(minLead_, static_cast<double>(maxLeadSeconds));
    lead_ = std::min(maxLead_, minLead_ + kTimer);
    lastFeed_ = -1.0;
    missed_ = 0;
    missedFrames_ = 0;
    if constexpr (kThreads) {
        // a thread of its own, so a long frame of the game does not break the sound off
        quit_.store(false);
        feeder_ = std::thread([this, timer, user] {
            while (!quit_.load(std::memory_order_acquire)) {
                timer(user);
                std::this_thread::sleep_for(std::chrono::duration<double>(kTimer));
            }
        });
    } else {
        interval_ = emscripten_set_interval(timer, kTimer * 1000.0, user);
    }
    return rate_;
}

void WebOutput::close() {
    if (!rate_) return;
    if (feeder_.joinable()) {
        quit_.store(true, std::memory_order_release);
        feeder_.join();
    } else {
        emscripten_clear_interval(interval_);
    }
    onPage([&] { return meWebAudioClose(); });
    rate_ = 0;
}

WebOutput::State WebOutput::state() const {
    if (!rate_) return State::Locked;
    const int s = onPage([&] { return meWebAudioState(); });
    return s == 1 ? State::Playing : s == 2 ? State::Stopped : State::Locked;
}

void WebOutput::pause(bool paused) {
    if (rate_) onPage([&] { return meWebAudioPause(paused ? 1 : 0); });
}

uint32_t WebOutput::wanted(double now) {
    const double gap = lastFeed_ < 0.0 ? 0.0 : now - lastFeed_;
    lastFeed_ = now;
    lead_ = std::max(minLead_, lead_ - lead_ * kLeadDecay * gap);
    // a gap no lead covers (loading a map) says nothing about the next ones
    if (gap < maxLead_) lead_ = std::max(lead_, minLead_ + 1.25 * gap);
    if (const int missed = onPage([&] { return meWebAudioMissed(); }); missed != missedFrames_) {
        missedFrames_ = missed;
        ++missed_;
        if (gap < maxLead_) lead_ *= 1.25;
    }
    lead_ = std::min(lead_, maxLead_);
    const double want = lead_ * rate_ - onPage([&] { return meWebAudioQueued(); });
    return want > 0.0 ? static_cast<uint32_t>(want) : 0;
}

void WebOutput::write(const float* stereo, uint32_t frames) { onPage([&] { return meWebAudioWrite(stereo, static_cast<int>(frames)); }); }

double WebOutput::latency() const { return rate_ ? onPage([&] { return meWebAudioQueued(); }) / rate_ + onPage([&] { return meWebAudioDeviceLatency(); }) : 0.0; }

}  // namespace me::audio
