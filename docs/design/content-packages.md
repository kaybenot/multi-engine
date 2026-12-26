# Content packages and the virtual file system

Design note and work log. Code: `core/include/me/core/ContentPackage.h` (the format, writing, reading), `core/include/me/core/VirtualFiles.h` (mounting, reading by path), `runtime/common/src/GameContent.cpp` (`packGameContent`, the last step of a build), `runtime/common/src/GameRuntime.cpp` (mounting at start). Tests: `tests/content_package_tests.cpp`, `tests/game_content_tests.cpp`.

## 1. The problem (checked in the code)

- A game build was the project's files copied into `Builds/<Platform>/<Game>/Content/`: every scene, prefab, `.meta` file, imported mesh, texture, clip, navigation tile, sound and audio event as a loose file, plus `shaders/` next to it. A middle-sized game has tens of thousands of them. Copying, zipping, installing and patching such a folder is slow, antivirus scanners open every file, and players can change content by accident.
- Nothing was compressed. JSON scenes, prefabs and `.meta` files compress to a fraction of their size; meshes and many imported formats compress well too.
- There was no single place where content is read. About 30 readers in the core and the packages opened their path themselves (`std::ifstream`, miniaudio's `ma_decoder_init_file`, ImGui's `AddFontFromFileTTF`, `fs::directory_iterator` for map cells and navigation tiles, `fs::exists` before reading). A package format therefore needs a file layer first; without one, only a self-extracting archive would have been possible.
- Audio had no "bank": sounds went into `Content/Audio/` file by file.

## 2. Decisions

1. **Our own small format, not zip.** Zip would let people open a build with any tool, but its per-file headers, deflate and 32-bit fields (without Zip64) are a poor fit, and a zip reader is as much code as our format. A `.mepak` is a header, the files, and a compressed table of contents at the end (written last, so files stream into the package while they are compressed). The table is sorted by a key (lower case, `/` separators), so a lookup is a binary search; folder listings are built once at mount time.
2. **zstd, one frame per file.** Decompression is fast at every level (about 1 GB/s on the container's CPU, §5), and the level only trades build time against size, so it is a project setting (Player → *Compression*, default 9). LZ4 would unpack faster but saves much less on JSON; deflate is slower and saves less than zstd. zstd is BSD-licensed, compiled from its sources into `me.core` (no assembly: one code path for MSVC and GCC).
3. **Files that do not pay are stored.** Formats compressed already (`.ogg`, `.mp3`, `.flac`, `.png`, `.jpg`, `.ktx2`, ...), files under 64 bytes and files that zstd shrinks by less than ~3% are stored as they are. A stored file of 4 KB or more starts on a 4096-byte boundary.
4. **Memory-mapped packages.** A package is mapped read-only (`MapViewOfFile` / `mmap`). A stored file is used where it is, without a copy: a decoder that streams music reads straight from the mapping, and the OS pages in only what is played. A compressed file is unpacked whole when it is opened (content files are read whole anyway). Reading is safe from any thread: the mapping and the table never change after mounting, and mounting happens before anything reads.
5. **The virtual file system answers for the same paths.** A package carries its mount folder ("Content", "Content/Audio", "shaders") relative to the folder it is in. `vfs::mountAll(gameDir)` mounts every `*.mepak` next to the executable, and from then on `<game>/Content/Assets/Town.scene` is found in `Content.mepak`. So the readers changed only in how they open a file, not in which path they ask for, and the editor (which mounts nothing) reads the project's loose files through the same calls. A path no package has falls through to the disk (game.json, `Saved/`, `client.json`, a build with some loose files).
6. **Patches are later packages.** Packages are mounted in name order and later ones win per file: `Content.patch1.mepak` replaces and adds files without rewriting `Content.mepak`. Deleting a file in a patch is not supported yet (§6).
7. **Audio gets its own package.** `Content/Audio/` becomes `Audio.mepak`: sound files are stored (the build has compressed what pays already: IMA ADPCM for short sounds, Ogg Vorbis for baked ones; streaming and looping sounds stay exact), events, the mixer and settings are zstd frames. miniaudio reads it through an `ma_vfs` over the virtual file system (`packages/me.audio/src/AudioFiles.cpp`), set as the engine's resource manager VFS (streamed sounds) and used by every decoder the package opens. This is the "audio bank" of the first stage: one per game; banks per map or per language are §6.
8. **Packed content is read-only.** An `AssetDatabase` whose root is in a package (`readOnly()`) never creates folders or `.meta` files and never deletes orphaned ones; an asset without a `.meta` gets an id derived from its path (stable between runs) and a warning. `AssetManager` gives packed files a constant stamp (they exist and never change), which matches a build's hot reload being off.
9. **Packing is the build's last step.** The build still assembles the loose folders exactly as before (every package's `buildContent` keeps writing files), then `packGameContent` packs each side's `Content/Audio/`, `Content/` and `shaders/` and removes them. Player → *Pack content* (on by default) turns the step off for looking into a build.

## 3. The format (version 1)

All numbers little endian.

| Offset | Size | Field |
|---|---|---|
| 0 | 8 | magic `MEPAK\r\n\x1a` (the `\r\n` catches text-mode transfers, `\x1a` stops `type` on Windows) |
| 8 | 4 | format version (1) |
| 12 | 4 | flags (0) |
| 16 | 4 | number of files |
| 20 | 4 | reserved |
| 24 | 8 | offset of the table of contents |
| 32 | 8 | its size in the package (zstd frame) |
| 40 | 8 | its size unpacked |
| 48 | 16 | mount folder, UTF-8, zero-padded |

The table of contents, unpacked: one 40-byte record per file (offset, size in the package, size, XXH64 of the content, offset and length of the path in the path block, method: 0 stored / 1 zstd, a reserved byte), then the paths (UTF-8, `/` separators, as the build wrote them). Opening a package checks the magic, the version, that the table and every file lie inside the file and that stored files have equal sizes; `ContentPackage::verify()` also unpacks every file and compares its hash.

## 4. What reads through the virtual file system

Core: `AssetDatabase` (scanning, `.meta` files, `readText`), `AssetManager` (stamps), `scene::readJson` (scenes, prefabs, maps, cells, everything JSON), collision meshes, height fields. Packages: meshes, materials and textures, volume profiles, compiled VFX, shaders (`readSpirv` of the renderer, post-processing, VFX, texture previews), pipeline keys and spawned prefabs of the warm-up, animation files (`BinaryIO`), BVH, actions, map cells and the asset scan of a map, navigation tiles, layers and the hierarchy, terrain data, heightmaps and terrain materials, UI documents and fonts (`AddFontFromMemoryTTF`), audio events, the mixer, audio settings, MIDI, sounds (decoders and streamed sounds through `ma_vfs`), the Steam Audio HRTF file.

Left on the disk on purpose: files a running game writes or a person edits (`Saved/`, saved games, prefs, `client.json` / `server.json`, the pipeline cache, crash reports, profiler captures) and the C# assemblies in `Managed/` (.NET loads them itself).

## 5. Measurements

Synthetic content on the cloud container (4 threads, Linux, page cache warm): 6640 files, 249 MB (3000 scenes with their `.meta` files, 400 meshes, 200 texture-like files with a noisy payload, 40 sounds of noise, stored).

| Level | Pack time | Package | Read every file through the VFS |
|---|---|---|---|
| 3 | 0.35 s | 96.4 MB (39%) | 0.21 s (1.2 GB/s) |
| 9 (default) | 1.2 s | 96.0 MB (39%) | 0.26 s (1.0 GB/s) |
| 19 | 14.8 s | 88.2 MB (35%) | 0.30 s (0.8 GB/s) |

Reading the same loose files from the warm page cache took 0.06 s: with everything cached, unpacking costs more than opening files. The packages win where it matters for players and for shipping: 61% fewer bytes to download and read from a cold disk, one file instead of thousands to open, scan and copy. Measurements with real projects and cold disks on Windows are still to do.

## 6. Stages and open issues

Done (stage 1): the format, the virtual file system, every content reader moved to it, packing in the build with a setting, audio and shaders in packages of their own, patches by mount order, tests.

Next:

1. **Chunks per map** (Web builds have them since 2026-12-24: [web-builds.md](web-builds.md) §3.7; desktop builds do not, their content is on the disk anyway). One `Content.mepak` per game is simple but a client downloads and maps everything. Packages per map (from the asset set a map needs, which `preloadSet` and the warm-up already compute) would allow optional downloads and per-map audio banks.
2. **Deleting files in a patch.** A tombstone record (method 2) that hides a file of an earlier package.
3. **Seekable compressed files.** Done for textures: files over 256 KB are packed in parts of 256 KB, each a zstd frame of its own, after a skippable frame with their sizes, so [texture streaming](texture-streaming.md) reads single levels. Old readers see one file of several frames. Other large files (big terrains, long cutscenes) are still unpacked whole when opened.
4. **A command line tool** (`mepak list | extract | verify`) for looking into builds; today only the API and the tests read packages.
5. **Signing.** A hash of the table of contents signed at build time would let a client refuse modified packages (anti-cheat for competitive games); the per-file XXH64 is only for damage.
6. **The editor's "Run build"** reads nothing from builds, so it needs no change; tools that look into a build folder (none yet) must go through `vfs::mountAll`.
