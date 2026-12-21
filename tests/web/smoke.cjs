// Plays the published web smoke game (run-smoke.sh) in headless Chromium with a software WebGPU adapter (SwiftShader):
// passes when the client's C# logs the angle the server's C# sets (it reached the client through replication).
// CommonJS so that a Playwright installed globally (NODE_PATH) is found too.
const { createServer } = require('node:http');
const { readFile } = require('node:fs/promises');
const { extname, join } = require('node:path');
const { chromium } = require('playwright');

const root = process.argv[2];
const types = { '.html': 'text/html', '.js': 'text/javascript', '.mjs': 'text/javascript', '.wasm': 'application/wasm', '.json': 'application/json' };
const server = createServer(async (req, res) => {
  try {
    const file = join(root, decodeURIComponent(new URL(req.url, 'http://x').pathname));
    const body = await readFile(file);
    res.writeHead(200, { 'Content-Type': types[extname(file)] ?? 'application/octet-stream' });
    res.end(body);
  } catch { res.writeHead(404); res.end(); }
});

async function main() {
  await new Promise((r) => server.listen(0, r));
  const port = server.address().port;
  const browser = await chromium.launch({ args: ['--enable-unsafe-webgpu', '--enable-unsafe-swiftshader', '--use-angle=vulkan',
    '--enable-features=Vulkan', '--disable-gpu-sandbox', '--no-sandbox'] });
  const page = await browser.newPage({ viewport: { width: 640, height: 360 } });
  const errors = [];
  let passed = false;
  const done = new Promise((resolve) => {
    page.on('console', (m) => {
      const text = m.text();
      console.log(text);
      if (/\[ERROR\]|could not start/.test(text)) errors.push(text);
      const spin = /web smoke: client frame \d+, spin (-?[\d.]+)/.exec(text);
      if (spin && Number(spin[1]) > 0) { passed = true; resolve(); }
    });
    page.on('pageerror', (e) => { errors.push(e.message); resolve(); });
  });
  await page.goto(`http://localhost:${port}/index.html?cpu`);
  await Promise.race([done, new Promise((r) => setTimeout(r, 180000))]);
  await browser.close();
  server.close();
  if (!passed || errors.length) {
    console.error(`web smoke test FAILED${errors.length ? ': ' + errors.join('; ') : ': no replicated angle in 180 s'}`);
    process.exit(1);
  }
  console.log('web smoke test passed');
}
main().catch((e) => { console.error(e); process.exit(1); });
