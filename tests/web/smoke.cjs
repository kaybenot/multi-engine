// Plays the published web smoke game (run-smoke.sh) in headless Chromium with a software WebGPU adapter (SwiftShader).
// Passes when
//  - the client's C# logs the angle the server's C# sets (it reached the client through replication);
//  - the page is silent until the first key, as browsers want it, and then plays the game's streamed music without a
//    gap and its beeps one at a time (not all those the game asked for before the key at once);
//  - the map Arena's package is downloaded when the player goes there and not before, the game waits for it, and then
//    its mesh is seen and its sound heard;
//  - the runtime is downloaded compressed although this server compresses nothing;
//  - a second visit downloads no content package.
// CommonJS so that a Playwright installed globally (NODE_PATH) is found too.
const { createServer } = require('node:http');
const { readFile } = require('node:fs/promises');
const { extname, join } = require('node:path');
const { chromium } = require('playwright');

// smoke.cjs <site> [--threads]: with the headers that let the page use the engine's build with threads
const root = process.argv[2], isolated = process.argv.includes('--threads');
const kBeep = 440, kMusic = 1000, kHum = 2500;  // Hz (make_game.py)
const kListen = 8;                 // seconds: longer than what a stream reads ahead, and past the music's loop
const types = { '.html': 'text/html', '.js': 'text/javascript', '.mjs': 'text/javascript', '.wasm': 'application/wasm', '.json': 'application/json' };
const requests = [];              // paths asked for
const kArenaDelay = 3000;         // ms: how long the map's package takes, so that the game has to wait for it
const server = createServer(async (req, res) => {
  requests.push(decodeURIComponent(new URL(req.url, 'http://x').pathname));
  if (req.url.includes('Map.Arena')) await new Promise((r) => setTimeout(r, kArenaDelay));
  try {
    const file = join(root, decodeURIComponent(new URL(req.url, 'http://x').pathname));
    const body = await readFile(file);
    res.writeHead(200, { 'Content-Type': types[extname(file)] ?? 'application/octet-stream', ...(isolated ? {
      'Cross-Origin-Opener-Policy': 'same-origin', 'Cross-Origin-Embedder-Policy': 'require-corp' } : {}) });
    res.end(body);
  } catch { res.writeHead(404); res.end(); }
});

// In the page, before its scripts: whatever is connected to the speakers also goes to a recorder.
function tapSpeakers() {
  const taps = (window.meTaps = []);
  const connect = AudioNode.prototype.connect;
  AudioNode.prototype.connect = function (to, ...rest) {
    if (to instanceof AudioDestinationNode && !this.meTap) {
      const context = this.context;
      const tap = { context, blocks: [] };
      taps.push(tap);
      const code = `registerProcessor('me-tap', class extends AudioWorkletProcessor {
        process(inputs) { const c = inputs[0][0]; this.port.postMessage(c ? c.slice() : new Float32Array(128)); return true; } });`;
      const url = URL.createObjectURL(new Blob([code], { type: 'text/javascript' }));
      context.audioWorklet.addModule(url).then(() => {
        const node = new AudioWorkletNode(context, 'me-tap', { numberOfOutputs: 0 });
        node.port.onmessage = (e) => tap.blocks.push(e.data);
        connect.call(this, node);
      });
      this.meTap = true;
    }
    return connect.call(this, to, ...rest);
  };
}

// What was heard since the last call: seconds of sound, the longest silence, the loudest sample, and the level of the
// two tones (their amplitude in each tenth of a second).
function heard([beep, music]) {
  const tap = window.meTaps.at(-1);
  if (!tap) return { state: 'no output' };
  const rate = tap.context.sampleRate;
  const samples = new Float32Array(tap.blocks.length * 128);
  tap.blocks.forEach((b, i) => samples.set(b, i * 128));
  tap.blocks = [];
  let peak = 0, quiet = 0, longestQuiet = 0, first = -1;
  for (let i = 0; i < samples.length; ++i) {
    const a = Math.abs(samples[i]);
    peak = Math.max(peak, a);
    if (a > 1e-4) {
      if (first < 0) first = i;
      else longestQuiet = Math.max(longestQuiet, quiet);
      quiet = 0;
    } else ++quiet;
  }
  if (first >= 0) longestQuiet = Math.max(longestQuiet, quiet);
  const window_ = Math.round(rate / 10);
  const level = (hz, from) => {
    let re = 0, im = 0;
    for (let i = 0; i < window_; ++i) {
      const p = 2 * Math.PI * hz * i / rate;
      re += samples[from + i] * Math.cos(p);
      im += samples[from + i] * Math.sin(p);
    }
    return 2 * Math.hypot(re, im) / window_;
  };
  const beeps = [], musics = [];
  for (let from = Math.max(first, 0); from + window_ <= samples.length; from += window_) {
    beeps.push(level(beep, from));
    musics.push(level(music, from));
  }
  return { state: tap.context.state, rate, seconds: samples.length / rate, started: first / rate, peak, longestQuietMs: 1000 * longestQuiet / rate, beeps, musics };
}

async function listen(page, errors) {
  const before = await page.evaluate(heard, [kBeep, kMusic]);
  console.log(`sound before the first key: ${before.state}, peak ${before.peak}`);
  if (before.peak > 0) errors.push('sound before the first key');
  await page.keyboard.press('KeyW');
  await new Promise((r) => setTimeout(r, kListen * 1000));
  const s = await page.evaluate(heard, [kBeep, kMusic]);
  if (s.state !== 'running' || !s.peak) return errors.push(`no sound after a key (audio: ${s.state})`);
  const inOrder = [...s.musics].sort((a, b) => a - b);
  const beeps = s.beeps.filter((v, i) => v > 0.1 && !(s.beeps[i - 1] > 0.1)).length;
  console.log(`sound: ${s.seconds.toFixed(1)} s at ${s.rate} Hz, from ${s.started.toFixed(2)} s, peak ${s.peak.toFixed(3)}, longest silence ` +
    `${s.longestQuietMs.toFixed(1)} ms, music ${inOrder[0].toFixed(3)} .. ${inOrder.at(-1).toFixed(3)}, ${beeps} beeps`);
  if (s.seconds < kListen / 2) errors.push(`only ${s.seconds} s of sound in ${kListen} s`);
  if (inOrder[Math.floor(inOrder.length / 20)] < 0.15) errors.push('the music breaks off');
  if (s.longestQuietMs > 50) errors.push(`${s.longestQuietMs} ms of silence in the music`);
  if (beeps < 3) errors.push(`${beeps} beeps`);
  if (s.peak > 0.7) errors.push(`peak ${s.peak}: sounds from before the key were played at once`);
}

// The color in the middle of the page.
async function middle(page) {
  // (it waits for the page's next frames: with the wall over the whole page that is up to 30 s on SwiftShader, Playwright's own limit)
  const png = (await page.screenshot({ timeout: 120000 })).toString('base64');
  return page.evaluate(async (data) => {
    const picture = await createImageBitmap(await (await fetch('data:image/png;base64,' + data)).blob());
    const canvas = new OffscreenCanvas(picture.width, picture.height), context = canvas.getContext('2d');
    context.drawImage(picture, 0, 0);
    return [...context.getImageData(picture.width / 2, picture.height / 2, 1, 1).data].slice(0, 3);
  }, png);
}

const askedFor = (text) => requests.filter((path) => path.includes(text)).length;

async function travel(page, errors, seen) {
  if (askedFor('Map.Arena')) errors.push('the map Arena was downloaded before the player went there');
  const before = await middle(page);
  if (before[0] > before[1]) errors.push(`the map Main is not green: ${before}`);
  const start = Date.now();
  const sees = seen(/web smoke: the player sees Arena/, 180000);  // the loading screen went: the wall was drawn behind it
  await page.keyboard.press('KeyT', { delay: 200 });
  if (!(await seen(/web smoke: in the map Arena/, 60000))) return errors.push('the player did not get to the map Arena');
  const waited = Date.now() - start;
  console.log(`the map Arena after ${waited} ms, ${askedFor('Map.Arena')} download(s)`);
  if (askedFor('Map.Arena') !== 1) errors.push(`${askedFor('Map.Arena')} downloads of the map Arena`);
  if (waited < kArenaDelay) errors.push('the player was in the map Arena before its files');
  if (!(await sees)) return errors.push('the loading screen of the map Arena did not go');
  // The angle is logged every 30 frames, and the wall over the whole page takes SwiftShader up to 1.2 s a frame on a slow runner.
  if (!(await seen(/web smoke: client frame \d+, spin [\d.]+/, 120000))) errors.push('no replicated angle in the map Arena');
  // The map's sound starts with a frame after the loading screen, and a single frame can take many seconds here: listen until it is
  // there. It has to be heard in most of the four seconds, not only for a moment.
  let level = 0;
  for (const until = Date.now() + 60000; !(level > 0.05) && Date.now() < until;) {
    await page.evaluate(heard, [kHum, kMusic]);  // (what was heard so far)
    await new Promise((r) => setTimeout(r, 4000));
    const hum = [...((await page.evaluate(heard, [kHum, kMusic])).beeps ?? [])].sort((a, b) => a - b);
    level = hum[Math.floor(hum.length / 2)] ?? 0;
  }
  const after = await middle(page);
  console.log(`the map Arena: the color in the middle ${after}, its sound ${level.toFixed(3)}`);
  if (!(after[0] > 2 * after[1])) errors.push(`the wall of the map Arena is not seen: ${after}`);
  if (!(level > 0.05)) errors.push(`the sound of the map Arena is not heard: ${level}`);
}

async function main() {
  await new Promise((r) => server.listen(0, r));
  const port = server.address().port;
  // SwiftShader for the browser's own Vulkan and ANGLE too, not only for the page's WebGPU. Chromium 161 needs both flags:
  // without either it cannot create the canvas's image ("Could not find SharedImageBackingFactory" with DEBUG=pw:browser)
  // and the page loses its GPU device.
  // ME_CHROMIUM: another browser than the one Playwright installed.
  const browser = await chromium.launch({ executablePath: process.env.ME_CHROMIUM || undefined, args: ['--enable-unsafe-webgpu',
    '--enable-unsafe-swiftshader', '--use-angle=swiftshader', '--use-vulkan=swiftshader', '--enable-features=Vulkan',
    '--disable-gpu-sandbox', '--no-sandbox', '--autoplay-policy=document-user-activation-required'] });
  console.log(`Chromium ${browser.version()}`);
  const page = await browser.newPage({ viewport: { width: 640, height: 360 } });
  await page.addInitScript(tapSpeakers);
  const errors = [];
  let passed = false;
  const waiting = new Set();  // { pattern, resolve } of seen()
  const seen = (pattern, ms) => new Promise((resolve) => {
    const one = { pattern, resolve: (found) => { waiting.delete(one); clearTimeout(timeout); resolve(found); } };
    const timeout = setTimeout(() => one.resolve(false), ms);
    waiting.add(one);
  });
  const done = new Promise((resolve) => {
    page.on('console', (m) => {
      const text = m.text();
      console.log(text);
      if (/\[ERROR\]|could not start|is used outside of its map/.test(text)) errors.push(text);
      for (const one of [...waiting]) if (one.pattern.test(text)) one.resolve(true);
      if (/the game ended/.test(text)) { errors.push(text); resolve(); }
      const spin = /web smoke: client frame \d+, spin (-?[\d.]+)/.exec(text);
      if (spin && Number(spin[1]) > 0) { passed = true; resolve(); }
    });
    page.on('pageerror', (e) => {
      if (!errors.length) console.log(`the page's first error: ${e.stack || e.message}`);
      errors.push(e.message);
      setTimeout(resolve, 1000);  // what the page logs next often says why (a lost GPU device, say)
    });
  });
  const built = seen(/web smoke: built behind the loading screen: covered True, drawn meanwhile True, gone True/, 240000);
  await page.goto(`http://localhost:${port}/index.html?cpu`);
  let timer;
  await Promise.race([done, new Promise((r) => { timer = setTimeout(r, 180000); })]);
  clearTimeout(timer);  // it would keep Node.js running for the rest of the three minutes
  // work of the game's code behind its own loading screen, without a change of map
  if (passed && !errors.length && !(await built)) errors.push('the game did not build behind its loading screen');
  if (passed && !errors.length) await listen(page, errors);
  if (passed && !errors.length) await travel(page, errors, seen);
  if (passed && !errors.length) {
    if (askedFor('threads/_framework/dotnet.native') > 0 !== isolated) errors.push(isolated ? 'the build with threads was not used' : 'the build with threads on a page without the headers');
    if (!askedFor('dotnet.native') || requests.some((path) => /dotnet\.native.*\.wasm\.(br|gz)$/.test(path)) === false)
      errors.push('the runtime was not downloaded compressed');
    requests.length = 0;
    const again = seen(/web smoke: client frame \d+, spin [\d.]+/, 120000);
    await page.reload();
    if (!(await again)) errors.push('no replicated angle on the second visit');
    console.log(`the second visit: ${requests.length} requests, ${askedFor('.mepak')} content packages`);
    if (askedFor('.mepak')) errors.push(`content packages downloaded again: ${requests.filter((path) => path.includes('.mepak'))}`);
  }
  await browser.close();
  server.close();
  if (!passed || errors.length) {
    console.error(`web smoke test FAILED${errors.length ? ': ' + errors.join('; ') : ': no replicated angle in 180 s'}`);
    process.exit(1);
  }
  console.log('web smoke test passed');
}
main().catch((e) => { console.error(e); process.exit(1); });
