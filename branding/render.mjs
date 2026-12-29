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
const outlines = [];
for (const [, fill, d] of svg("made-with-on-dark").matchAll(/<path fill="#(\w{6})" d="([^"]+)"/g)) {
    let points = [], x = 0, y = 0;
    for (const [, command, rest] of d.matchAll(/([A-Za-z])([^A-Za-z]*)/g)) {
        const values = (rest.match(/-?[\d.]+/g) ?? []).map(Number);
        if (command === "Z") {
            // drawn clockwise: a shape; the other way round: a hole in the shape before it
            const area = points.reduce((sum, [ax, ay], i) => { const [bx, by] = points[(i + 1) % points.length]; return sum + ax * by - bx * ay; }, 0);
            points = points.filter(([ax, ay], i) => { const [bx, by] = points[(i + 1) % points.length]; return ax !== bx || ay !== by; });
            if (area < 0) points.reverse();
            outlines.push({ fill, hole: area < 0, points });
            points = [];
        } else if (command === "H") for (x of values) points.push([x, y]);
        else if (command === "V") for (y of values) points.push([x, y]);
        else if (command === "M" || command === "L") for (let i = 0; i < values.length; i += 2) points.push([x = values[i], y = values[i + 1]]);
        else throw new Error("made-with-on-dark.svg: " + command + " is not a straight line");
    }
}
const number = (v) => (Number.isInteger(v) ? v + ".0f" : +v.toFixed(2) + "f");
const lines = ["// Made by branding/render.mjs from branding/made-with-on-dark.svg: do not edit.", "constexpr float kLogoWidth = 470.0f, kLogoHeight = 112.0f;",
               "constexpr float kLogoPoints[][2] = {"];
for (const o of outlines) lines.push("    " + o.points.map(([a, b]) => `{${number(a)}, ${number(b)}}`).join(", ") + ",");
lines.push("};", "struct LogoShape {", "    uint32_t color;  // 0xRRGGBB", "    bool hole;       // in the shape before it", "    int points;", "};",
           "constexpr LogoShape kLogoShapes[] = {");
for (const o of outlines) lines.push(`    {0x${o.fill}, ${o.hole}, ${o.points.length}},`);
lines.push("};", "");
writeFileSync(join(here, "../packages/me.render.universal/src/EngineLogo.inl"), lines.join("\n"));
