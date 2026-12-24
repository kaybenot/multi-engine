// Starts the web game: the game's files and the .NET runtime side by side, then the runtime's Main (Program.cs) starts
// the engine. Address parameters: ?cpu also takes a WebGPU adapter drawing on the processor (tests in a headless
// browser); ?arg=... adds a client argument (several allowed).
//
// The game's files are listed in game/files.json (WebRuntime.targets): [{path, size, hash, late}]. Content packages
// (.mepak) go to the engine's memory (runtime/client/WebMaps.cpp takes them from globalThis.meContent) and stay in the
// browser's cache until the game has other ones; the late ones belong to single maps and are downloaded when the engine
// asks for them. The other files (game.json, client.json) are put into the page's file system under /game.
//
// A site may have a second build of the engine, with threads (threads/_framework). Browsers allow threads (shared memory)
// only on pages sent with the headers
//   Cross-Origin-Opener-Policy: same-origin
//   Cross-Origin-Embedder-Policy: require-corp
// Then the page takes that one, everywhere else the one without; the game is the same. ?threads=0 turns them off.
const wantThreads = globalThis.crossOriginIsolated && new URLSearchParams(location.search).get('threads') !== '0';
const threads = wantThreads && await fetch('threads/_framework/dotnet.js', { method: 'HEAD' }).then((r) => r.ok, () => false);
const { dotnet } = await import(threads ? './threads/_framework/dotnet.js' : './_framework/dotnet.js');

const status = document.getElementById('status');
const show = (text) => { status.textContent = text; status.style.display = text ? 'flex' : 'none'; };
const wait = (ms) => new Promise((resolve) => setTimeout(resolve, ms));

if (!navigator.gpu) {
  show('This browser has no WebGPU. Use a current Chrome, Edge or Firefox, or Safari 26.');
  throw new Error('no WebGPU');
}

// ---- downloading

// The bytes of a response; progress(bytes so far) while they come.
async function readAll(response, progress) {
  const chunks = [];
  let size = 0;
  const reader = response.body.getReader();
  for (;;) {
    const { done, value } = await reader.read();
    if (done) break;
    chunks.push(value);
    size += value.length;
    progress(size);
  }
  const bytes = new Uint8Array(size);
  let at = 0;
  for (const chunk of chunks) { bytes.set(chunk, at); at += chunk.length; }
  return bytes;
}

const isPackage = (file) => file.path.endsWith('.mepak');
// A package's address changes with its content, so a copy kept by the browser is never out of date.
const address = (file) => 'game/' + file.path.split('/').map(encodeURIComponent).join('/') + (isPackage(file) ? '?v=' + file.hash.slice(0, 16) : '');
// The packages kept between visits (none where the browser does not offer it: a private window, http).
const cache = globalThis.caches?.open('multi-engine ' + new URL('.', location.href).pathname).catch(() => null) ?? Promise.resolve(null);

async function download(file, progress) {
  const url = address(file);
  const kept = isPackage(file) ? await cache : null;
  const found = await kept?.match(url).catch(() => undefined);
  if (found) {
    const bytes = new Uint8Array(await found.arrayBuffer());
    if (bytes.length === file.size) { progress(bytes.length); return bytes; }
  }
  // (client.json may be edited on the server: asked for again every time)
  const response = await fetch(url, { cache: isPackage(file) ? 'default' : 'no-cache' });
  if (!response.ok) throw new Error(`${url}: ${response.status}`);
  const bytes = await readAll(response, progress);
  if (isPackage(file) && bytes.length !== file.size) throw new Error(`${url}: ${bytes.length} bytes instead of ${file.size}`);
  kept?.put(url, new Response(bytes)).catch(() => {});  // (the browser may have no room for it)
  return bytes;
}

// Tries again when the connection breaks, less and less often.
async function downloadSurely(file, progress, tries) {
  for (let n = 1; ; ++n) {
    try {
      return await download(file, progress);
    } catch (e) {
      if (n >= tries) throw e;
      console.warn(`${e?.message ?? e}: trying again`);
      progress(0);
      await wait(Math.min(1000 * 2 ** (n - 1), 30000));
    }
  }
}

// The content packages, for the engine.
const packages = new Map();  // path -> { file, loaded, bytes, asked }
globalThis.meContent = {
  arrived: () => [...packages.keys()].filter((path) => packages.get(path).bytes).sort(),
  size: (path) => packages.get(path)?.file.size ?? 0,
  progress: (path) => { const p = packages.get(path); return p ? Math.min(p.loaded / Math.max(p.file.size, 1), 1) : 0; },
  ready: (path) => !!packages.get(path)?.bytes,
  request(path) {
    const p = packages.get(path);
    if (!p) return console.error(`${path} is not one of the game's files`);
    if (p.asked) return;
    p.asked = true;
    downloadSurely(p.file, (n) => { p.loaded = n; }, Infinity).then((bytes) => { p.bytes = bytes; });
  },
  // Gives the bytes away: the engine keeps them now.
  take(path) { const p = packages.get(path), bytes = p.bytes; p.bytes = null; return bytes; },
};

// The files of _framework are published compressed as well (.br, .gz). A web server that knows sends those by itself;
// one that does not (many simple hosts) sends a runtime three times as large: then the page asks for the compressed file
// and unpacks it. Found out with the first file.
const unpacks = (format) => { try { new DecompressionStream(format); return true; } catch { return false; } };
const packed = unpacks('brotli') ? ['.br', 'brotli'] : unpacks('gzip') ? ['.gz', 'gzip'] : null;
let plainServer = null;  // a promise: true when the server sends files as they are
async function fetchPacked(uri) {
  const response = await fetch(uri + packed[0]);
  if (!response.ok) return null;
  if (response.headers.get('Content-Encoding')) return response;  // (it says what it is: the browser unpacks it)
  return new Response(response.body.pipeThrough(new DecompressionStream(packed[1])));
}
async function fetchRuntimeFile(uri) {
  let first = null;
  plainServer ??= (first = fetch(uri)).then((r) => r.ok && !r.headers.get('Content-Encoding') && packed !== null);
  let response = null;
  if (await plainServer) {
    response = await fetchPacked(uri).catch(() => null);
    if (response && first) (await first).body?.cancel().catch(() => {});
  }
  response ??= await (first ?? fetch(uri));
  if (!response.ok) throw new Error(`${uri}: ${response.status}`);
  return new Response(response.body, { headers: { 'Content-Type': uri.split('?')[0].endsWith('.wasm') ? 'application/wasm' : 'application/octet-stream' } });
}

// ---- the start

try {
  show('Loading...');
  const query = new URLSearchParams(location.search);
  const args = query.getAll('arg');
  if (query.has('cpu')) args.push('--webgpu-cpu');

  // what is there of the game's files (bytes) and of the runtime (files)
  let gameBytes = 0, gameSize = 0, runtimeDone = 0, runtimeAll = 1;
  const kRuntimeShare = 8e6;  // about what the runtime's files weigh
  const progress = () => {
    const share = (gameBytes + kRuntimeShare * runtimeDone / runtimeAll) / (gameSize + kRuntimeShare);
    show(`Loading... ${Math.floor(100 * Math.min(share, 1))}%`);
  };

  const game = (async () => {
    const files = await (await fetch('game/files.json', { cache: 'no-cache' })).json();
    for (const file of files) if (isPackage(file)) packages.set(file.path, { file, loaded: 0, bytes: null, asked: !file.late });
    const early = files.filter((file) => !file.late);
    gameSize = early.reduce((sum, file) => sum + file.size, 0);
    const loose = await Promise.all(early.map(async (file) => {
      let counted = 0;
      const bytes = await downloadSurely(file, (n) => { gameBytes += n - counted; counted = n; progress(); }, 5);
      if (!isPackage(file)) return [file.path, bytes];
      packages.get(file.path).bytes = bytes;
      return null;
    }));
    // packages of an older version of the game
    const kept = await cache, current = new Set(files.map((file) => new URL(address(file), location.href).href));
    kept?.keys().then((keys) => { for (const key of keys) if (!current.has(key.url)) kept.delete(key); }).catch(() => {});
    return loose.filter((file) => file);
  })();
  // workers for the threads the engine starts (its jobs: one per core, physics: up to 8, the sound's mixer, streamed
  // music) and .NET's own: a thread that finds no worker waits for ever
  const cores = navigator.hardwareConcurrency ?? 4;
  if (threads) dotnet.withConfig({ pthreadPoolInitialSize: 16 + cores + Math.min(cores, 8), pthreadPoolUnusedSize: 4 });
  const engine = dotnet
    .withApplicationArguments(...args)
    .withResourceLoader((type, name, uri) => type === 'dotnetjs' ? uri : fetchRuntimeFile(uri))
    .withModuleConfig({ onDownloadResourceProgress: (done, all) => { runtimeDone = done; runtimeAll = Math.max(all, 1); progress(); } })
    .create();
  const [files, runtime] = await Promise.all([game, engine]);
  const fs = runtime.Module.FS;
  fs.mkdirTree('/game');
  for (const [path, bytes] of files) {
    const full = '/game/' + path;
    fs.mkdirTree(full.substring(0, full.lastIndexOf('/')));
    fs.writeFile(full, bytes);
  }
  show('');
  document.getElementById('canvas').focus();
  const code = await runtime.runMain();  // ends only if the game could not start
  show(`The game could not start (${code}). See the browser's console.`);
} catch (e) {
  console.error(e);
  show('The game could not start: ' + (e?.message ?? e));
}
