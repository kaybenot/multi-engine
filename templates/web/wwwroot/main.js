// Starts the web game: the game's files into the page's file system (/game), then the .NET runtime, whose Main
// (Program.cs) starts the engine. Address parameters: ?cpu also takes a WebGPU adapter drawing on the processor
// (tests in a headless browser); ?arg=... adds a client argument (several allowed).
import { dotnet } from './_framework/dotnet.js';

const status = document.getElementById('status');
const show = (text) => { status.textContent = text; status.style.display = text ? 'flex' : 'none'; };

if (!navigator.gpu) {
  show('This browser has no WebGPU. Use a current Chrome, Edge or Firefox, or Safari 26.');
  throw new Error('no WebGPU');
}

try {
  show('Loading...');
  const list = await (await fetch('game/files.json')).json();
  const files = await Promise.all(list.map(async (path) => {
    const response = await fetch('game/' + path.split('/').map(encodeURIComponent).join('/'));
    if (!response.ok) throw new Error(`game/${path}: ${response.status}`);
    return [path, new Uint8Array(await response.arrayBuffer())];
  }));

  const query = new URLSearchParams(location.search);
  const args = query.getAll('arg');
  if (query.has('cpu')) args.push('--webgpu-cpu');
  const runtime = await dotnet.withApplicationArguments(...args).create();
  const fs = runtime.Module.FS;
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
