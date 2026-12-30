// Renders the logo's SVG files into the bitmaps the editor, GitHub and Discord need:
//   node branding/render.mjs        (needs the npm package "playwright" with Chromium)
import { createRequire } from "node:module";
import { readFileSync, writeFileSync, mkdirSync } from "node:fs";
import { dirname, join } from "node:path";
import { fileURLToPath } from "node:url";

const { chromium } = createRequire(import.meta.url)("playwright");
const here = dirname(fileURLToPath(import.meta.url));
const svg = (name) => readFileSync(join(here, name + ".svg"), "utf8");

const browser = await chromium.launch();
const page = await browser.newPage();

// An SVG drawn at width x height: the PNG file and the raw RGBA pixels.
async function draw(source, width, height = width) {
    const { png, rgba } = await page.evaluate(async ([source, width, height]) => {
        const image = new Image();
        image.src = "data:image/svg+xml," + encodeURIComponent(source);
        await image.decode();
        const canvas = new OffscreenCanvas(width, height);
        const context = canvas.getContext("2d");
        context.drawImage(image, 0, 0, width, height);
        const base64 = (bytes) => { let s = ""; for (const b of bytes) s += String.fromCharCode(b); return btoa(s); };
        return {
            png: base64(new Uint8Array(await (await canvas.convertToBlob({ type: "image/png" })).arrayBuffer())),
            rgba: base64(context.getImageData(0, 0, width, height).data),
        };
    }, [source, width, height]);
    return { width, height, png: Buffer.from(png, "base64"), rgba: Buffer.from(rgba, "base64") };
}

// 16 and 20 px have their own drawing on the pixel grid; larger sizes come from the full one.
const icon = (name, size) => draw(svg(size <= 20 ? name + "-16" : name), size);

// One size inside an .ico as a 32-bit bitmap (rows bottom up, BGRA, then an empty mask).
function icoBitmap({ width, height, rgba }) {
    const header = Buffer.alloc(40);
    header.writeUInt32LE(40, 0);
    header.writeInt32LE(width, 4);
    header.writeInt32LE(height * 2, 8);  // the colours and the mask
    header.writeUInt16LE(1, 12);
    header.writeUInt16LE(32, 14);
    const pixels = Buffer.alloc(width * height * 4);
    for (let y = 0; y < height; ++y)
        for (let x = 0; x < width; ++x) {
            const from = ((height - 1 - y) * width + x) * 4, to = (y * width + x) * 4;
            pixels[to] = rgba[from + 2];
            pixels[to + 1] = rgba[from + 1];
            pixels[to + 2] = rgba[from];
            pixels[to + 3] = rgba[from + 3];
        }
    return Buffer.concat([header, pixels, Buffer.alloc(Math.ceil(width / 32) * 4 * height)]);
}

async function ico(name) {
    const images = [];
    for (const size of [16, 20, 24, 32, 40, 48, 64, 256]) images.push(await icon(name, size));
    const data = images.map((i) => (i.width === 256 ? i.png : icoBitmap(i)));
    const header = Buffer.alloc(6 + 16 * images.length);
    header.writeUInt16LE(1, 2);
    header.writeUInt16LE(images.length, 4);
    let offset = header.length;
    images.forEach((image, i) => {
        const at = 6 + 16 * i;
        header[at] = header[at + 1] = image.width % 256;  // 0 = 256
        header.writeUInt16LE(1, at + 4);
        header.writeUInt16LE(32, at + 6);
        header.writeUInt32LE(data[i].length, at + 8);
        header.writeUInt32LE(offset, at + 12);
        offset += data[i].length;
    });
    return Buffer.concat([header, ...data]);
}

// macOS: the tile on Apple's grid (824 of 1024 px, the rest is a transparent margin).
async function icns(name) {
    const inner = svg(name).replace("<svg ", '<svg x="100" y="100" ').replace('width="100" height="100"', 'width="824" height="824"');
    const source = `<svg xmlns="http://www.w3.org/2000/svg" width="1024" height="1024">${inner}</svg>`;
    const chunks = [];
    for (const [type, size] of [["ic11", 32], ["ic12", 64], ["ic07", 128], ["ic08", 256], ["ic13", 256], ["ic09", 512], ["ic14", 512], ["ic10", 1024]]) {
        const { png } = await draw(source, size);
        const head = Buffer.alloc(8);
        head.write(type, 0, "latin1");
        head.writeUInt32BE(png.length + 8, 4);
        chunks.push(head, png);
    }
    const body = Buffer.concat(chunks);
    const head = Buffer.alloc(8);
    head.write("icns", 0, "latin1");
    head.writeUInt32BE(body.length + 8, 4);
    return Buffer.concat([head, body]);
}

mkdirSync(join(here, "generated"), { recursive: true });
const save = (name, data) => writeFileSync(join(here, "generated", name), data);
save("editor.ico", await ico("icon"));
save("editor.png", (await icon("icon", 128)).png);
save("hub.ico", await ico("icon-dark"));
save("hub.png", (await icon("icon-dark", 128)).png);
save("hub.icns", await icns("icon-dark"));
save("icon-512.png", (await icon("icon", 512)).png);
save("avatar-512.png", (await draw(svg("avatar"), 512)).png);
save("social-preview.png", (await draw(svg("social-preview"), 1280, 640)).png);
// for the menus of games, twice the drawing's size: sharp on large screens
for (const name of ["made-with-on-dark", "made-with-on-light"]) {
    const { png } = await draw(svg(name), 470 * 2, 112 * 2);
    save(name + ".png", png);
    writeFileSync(join(here, "../packages/me.ui/Samples~/EngineLogo", name + ".png"), png);
}
await browser.close();

// The start screen of games draws the logo from its outlines (sharp in every size, no picture file next to the game):
// packages/me.render.universal/src/EngineLogo.inl. The drawing uses only straight lines: M, L, H, V, Z.
const area = (points) => points.reduce((sum, [ax, ay], i) => { const [bx, by] = points[(i + 1) % points.length]; return sum + ax * by - bx * ay; }, 0) / 2;

// The shapes of an SVG: { fill, outline, hole }, the outline clockwise and the hole in it (or null) the other way round.
function shapes(name) {
    const out = [];
    for (const [, fill, d] of svg(name).matchAll(/<path fill="#(\w{6})" d="([^"]+)"/g)) {
        let points = [], x = 0, y = 0;
        for (const [, command, rest] of d.matchAll(/([A-Za-z])([^A-Za-z]*)/g)) {
            const values = (rest.match(/-?[\d.]+/g) ?? []).map(Number);
            if (command === "Z") {
                points = points.filter(([ax, ay], i) => { const [bx, by] = points[(i + 1) % points.length]; return ax !== bx || ay !== by; });
                if (area(points) > 0) out.push({ fill, outline: points, hole: null });
                else if (!out.at(-1).hole) out.at(-1).hole = points;
                else throw new Error(name + ".svg: a shape with two holes");
                points = [];
            } else if (command === "H") for (x of values) points.push([x, y]);
            else if (command === "V") for (y of values) points.push([x, y]);
            else if (command === "M" || command === "L") for (let i = 0; i < values.length; i += 2) points.push([x = values[i], y = values[i + 1]]);
            else throw new Error(name + ".svg: " + command + " is not a straight line");
        }
    }
    return out;
}

// Triangles that fill a shape, as indices into its outline and then its hole: ears are cut off one after another. A hole is
// joined to the outline by the shortest line between two of their points that crosses neither of them.
function triangles({ outline, hole }) {
    const points = [...outline, ...(hole ?? [])];
    const cross = (a, b, c) => (b[0] - a[0]) * (c[1] - a[1]) - (b[1] - a[1]) * (c[0] - a[0]);
    const same = (a, b) => a[0] === b[0] && a[1] === b[1];
    let ring = outline.map((_, i) => i);
    if (hole) {
        const edges = [outline, hole].flatMap((r) => r.map((p, i) => [p, r[(i + 1) % r.length]]));
        const crosses = (a, b) => edges.some(([c, d]) => cross(a, b, c) * cross(a, b, d) < 0 && cross(c, d, a) * cross(c, d, b) < 0);
        const pairs = outline.flatMap((a, i) => hole.map((b, j) => ({ i, j, length: Math.hypot(a[0] - b[0], a[1] - b[1]), clear: !crosses(a, b) })));
        const { i, j } = pairs.filter((p) => p.clear).sort((a, b) => a.length - b.length)[0];
        const inner = hole.map((_, k) => outline.length + ((j + k) % hole.length));
        ring = [...ring.slice(0, i + 1), ...inner, inner[0], ...ring.slice(i)];
    }
    const out = [];
    while (ring.length > 2) {
        const ear = ring.findIndex((_, i) => {
            const [a, b, c] = [-1, 0, 1].map((k) => points[ring[(i + k + ring.length) % ring.length]]);
            if (cross(a, b, c) <= 1e-9) return false;
            return !ring.some((r) => { const p = points[r]; return !same(p, a) && !same(p, b) && !same(p, c) && cross(a, b, p) >= 0 && cross(b, c, p) >= 0 && cross(c, a, p) >= 0; });
        });
        // (three points in a line, all that is left of a side: no triangle)
        const flat = ear >= 0 ? -1 : ring.findIndex((_, i) => Math.abs(cross(...[-1, 0, 1].map((k) => points[ring[(i + k + ring.length) % ring.length]]))) <= 1e-9);
        if (ear < 0 && flat < 0) throw new Error("a shape cannot be cut into triangles");
        const i = ear >= 0 ? ear : flat;
        if (ear >= 0) out.push([-1, 0, 1].map((k) => ring[(i + k + ring.length) % ring.length]));
        ring.splice(i, 1);
    }
    const filled = out.reduce((sum, t) => sum + area(t.map((k) => points[k])), 0), wanted = area(outline) + (hole ? area(hole) : 0);
    if (Math.abs(filled - wanted) > 0.01) throw new Error(`triangles cover ${filled} instead of ${wanted}`);
    return out;
}

const onDark = shapes("made-with-on-dark"), onLight = shapes("made-with-on-light");
if (JSON.stringify(onDark.map((s) => [s.outline, s.hole])) !== JSON.stringify(onLight.map((s) => [s.outline, s.hole]))) throw new Error("the two made-with pictures differ in more than their colors");
const number = (v) => (Number.isInteger(v) ? v + ".0f" : +v.toFixed(2) + "f");
const cut = onDark.map(triangles);
const lines = ["// Made by branding/render.mjs from branding/made-with-on-dark.svg and made-with-on-light.svg: do not edit.",
               "constexpr float kLogoWidth = 470.0f, kLogoHeight = 112.0f;",
               "// Shape by shape: the outline clockwise, then its hole the other way round.", "constexpr float kLogoPoints[][2] = {"];
for (const s of onDark) lines.push("    " + [...s.outline, ...(s.hole ?? [])].map(([a, b]) => `{${number(a)}, ${number(b)}}`).join(", ") + ",");
lines.push("};", "// Shape by shape: triangles that fill it, indices into its points.", "constexpr uint8_t kLogoTriangles[][3] = {");
for (const t of cut) lines.push("    " + t.map((k) => `{${k.join(", ")}}`).join(", ") + ",");
lines.push("};", "struct LogoShape {", "    uint32_t onDark, onLight;  // its color, 0xRRGGBB", "    int outline, hole;         // points", "    int triangles;", "};",
           "constexpr LogoShape kLogoShapes[] = {");
onDark.forEach((s, i) => lines.push(`    {0x${s.fill}, 0x${onLight[i].fill}, ${s.outline.length}, ${s.hole?.length ?? 0}, ${cut[i].length}},`));
lines.push("};", "");
writeFileSync(join(here, "../packages/me.render.universal/src/EngineLogo.inl"), lines.join("\n"));
