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
await browser.close();
