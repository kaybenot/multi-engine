# Package registry and signed packages

ROADMAP item 10: a public package registry, signing package libraries, further render pipelines as packages. This
note covers the registry and signing; the deferred render path has its own note, [deferred-rendering.md](deferred-rendering.md).

## Decision

- **The registry is free and hosted on GitHub** (decided 2026-12-21). A repository, `kaybenot/multi-engine-packages`,
  holds only `index.json`. A package lives in its own repository; it is added to the list by a pull request; its files
  are `.tar.gz` archives in the Releases of its own repository; its manual is its `Documentation~` folder (or a page
  the entry names). Nothing costs anything: GitHub hosts the list, the checks, a page with the list (GitHub Pages)
  and every package's files.
- **Every file of a package is signed** by its publisher with an Ed25519 key. The registry lists the publisher's public
  key; the editor checks the signature when it installs a package and again before it loads the package's native
  libraries.
- The editor's Package Manager installs and updates packages per project; the hub only shows the list.

## Approaches considered

| | For | Against |
|---|---|---|
| **A registry repository with `index.json` (chosen)** | free; review by pull request; history of every change; no server; works with any static host for private registries | the index grows by hand (fine for hundreds of packages); review is human |
| A registry service (npm-like, with uploads) | uploads, search, statistics | a server to run and pay for, accounts, abuse handling |
| GitHub search by topic (`multi-engine-package`) | no list to keep | anyone appears, no review, no fixed versions, API rate limits |
| Packages as git repositories only (the 0.5 index: `git` + `tag`) | nothing to build | needs git on every machine; tags move; no hash; prebuilt libraries in git history |

Signing:

| | For | Against |
|---|---|---|
| **Ed25519 over a file list (chosen)** | Monocypher was already in the engine (me.net.enet); tiny keys; one signature covers C#, C++ sources and prebuilt libraries; checkable in Python for the registry's CI | publishers keep a key |
| Authenticode / codesign | the OS shows the signer | paid certificates, Windows/macOS only, does not cover C# sources or data |
| Only the archive's SHA-256 in the index | simple | protects the download, not the files later on disk; no proof who made a release |
| Sigstore (keyless, OIDC) | no keys to keep | a service and a large client library in the engine |

## Design

### The index (schema 1)

`core/include/me/packages/PackageRegistry.h`: `PackageRegistryIndex::parse` reads it, `validatePackageRegistry`
holds the rules (also `me-package check-index` and the registry's Python check).

```jsonc
{ "schema": 1, "name": "Multi Engine packages",
  "packages": [ {
      "id": "com.example.inventory",          // lowercase, dots between parts; "me." is reserved for engine packages
      "displayName": "Inventory", "description": "...", "author": "...", "license": "MIT",
      "category": "Gameplay", "keywords": ["items"],
      "repository": "https://github.com/example/me-inventory",
      "documentation": "https://github.com/example/me-inventory/tree/main/Documentation~/en",
      "publicKey": "ed25519:<64 hex digits>",
      "versions": [ { "version": "1.2.0", "engine": "^0.5.0",
                      "url": "https://github.com/example/me-inventory/releases/download/v1.2.0/com.example.inventory-1.2.0.tar.gz",
                      "sha256": "<64 hex digits>" } ] } ] }
```

- `engine` uses the engine's version ranges (`versionMatches`): `^0.5.0` means 0.5.x, because a 0.x minor version
  may change the package ABI. The editor offers the newest version whose range fits; older ones stay installable.
- A release URL must be a release file of the package's own repository (`<repository>/releases/download/...`).
- Published versions never change (the registry's check refuses a changed `url` or `sha256`), and only the registry's
  maintainer changes a package's `publicKey`.
- Engine 0.5's flat entries (`git` + `tag`) are still read: one version, installed with `git clone`.

### Signatures

`core/include/me/packages/PackageSigning.h`. `signature.json` beside `package.json`:

```jsonc
{ "schema": 1, "id": "com.example.inventory", "version": "1.2.0", "key": "ed25519:<hex>",
  "files": { "package.json": "<sha256>", "Plugins/windows-x64/com.example.inventory.dll": "<sha256>", ... },
  "signature": "<128 hex digits>" }
```

The signed message is text, so another language can rebuild it byte for byte:

```text
multi-engine package signature 1
id <id>
version <version>
<sha256> <path>          one line per file, paths with '/', sorted by their UTF-8 bytes
```

A package is valid when the signature matches the key, every listed file has its hash and every file in the folder
is listed, except `signature.json`, the `.meta` files the editor writes next to assets and the files of the repository the
package is developed in (`.git/`, `.github/`, `.gitignore`, `.gitattributes`, `*.key`). Links are never
followed. Ed25519 is RFC 8032 (SHA-512), from Monocypher's optional `monocypher-ed25519.c`, linked into me.core;
`package_registry_tests` checks a signature against one made by Python's `cryptography` for the same files and key.

### Trust in the engine

`PackageCatalog` checks a project package's signature (cached per package until the project is scanned again) before
it loads one of its libraries:

- an **invalid** signature always stops its native libraries;
- a package installed from the registry remembers the key in `Packages.json` (`PackageRef::publicKey`): unsigned or
  signed with another key, its libraries do not load, and the editor refuses an update whose registry entry lists
  another key;
- `requireSigned` (Project Settings → Packages) stops native libraries of every unsigned project package.

Engine packages and game builds are not checked: they come with the engine or are the game itself.

### Revoked keys

A leaked secret key lets someone else sign packages. The registry then lists the public key at the top level of its index:

```jsonc
"revokedKeys": [ { "key": "ed25519:<hex>", "date": "2026-12-23", "reason": "The secret key leaked." } ]
```

- **The key is revoked, not a package or a version**: one publisher signs many packages with one key, and whoever has the
  key can sign any id. All signatures of the key count as untrusted, older ones too: a signature carries no time that could
  be trusted, so "signed before the leak" cannot be checked.
- The index stays schema 1: older editors and hubs ignore the list (and go on trusting the key).
- `verifyPackageSignature` takes the list and answers `Revoked` before it looks at any file. Keys are compared as bytes, not
  as text. `PackageCatalog::setRevokedKeys` applies it to project packages: no native library of theirs is loaded, not even
  one that is in the process already.
- C# of such a package still compiles with the game, as with an invalid signature: without it the project's own scripts
  would stop compiling. The editor reports the package in the console and in the Package Manager.
- **When the editor learns about it**: `<user folder>/revoked-keys.json` holds the last list of each registry and is used
  before the packages of a project load, also offline. If the project has signed packages, the index is downloaded in the
  background after the project opened; a key revoked meanwhile switches the package's native code off at once (packages
  are loaded again) without a restart. Projects without signed packages cause no request.
- **A new key**: normally an update signed with another key than the installed one is refused. When the installed key is
  revoked, the registry's new `publicKey` is accepted: this is the way out for projects that have the package.
- **The registry's check**: revoking is one added line and passes. A new version with a revoked key fails. A changed
  `publicKey`, or a key taken off the list, needs the label `key-change`, which only people with write access can set; the
  check then downloads and verifies the versions with the new key. Versions signed with the old key leave the list, as
  they would not verify.
- Built games are not checked, as before.

Considered: a list of revoked `package@version` (does not cover what the thief signs next); a signed list with its own root
key (one more secret to lose; the index is already the root of trust, over HTTPS with reviewed changes); keys that expire
(every publisher would have to sign again regularly).

### Installing (editor)

`editor/src/PackageManager.cpp`, in the background: download the archive (`curl`) into
`Library/PackageDownloads/<id>-<version>`, compare the SHA-256 with the index, list the archive and refuse links
(`tar` itself refuses absolute paths and `..`), unpack, find `package.json` (at the root or in one top folder), check id
and version, check the signature with the registry's key. Then on the main thread: the old version goes to the recycle
bin, the new folder moves into `Packages/<id>`, `Packages.json` records `registry:<id>@<version>` and the key, and the
package's C++ and C# build as for any other package. MCP: `packages_registry`, `packages_install`; `packages_list`
shows signatures.

### Publishing

- `me-package` (tools/me-package, installed into `bin/` and the SDK): `keygen`, `sign`, `verify`, `pack` (a `.tar.gz`
  without the repository's files plus the version's index entry), `check-index`, `hash`. The secret key is a 64-hex-digit file or the
  `ME_PACKAGE_SIGNING_KEY` environment variable.
- `templates/package`: a package repository whose `v*` tags are signed, packed and released by a workflow (Python, so
  it needs no engine build).
- `tools/package-registry`: the registry repository's files. `scripts/validate.py` applies the rules and, for every new
  or changed version, downloads the archive, compares the hash, unpacks it safely and checks `package.json` and the
  signature (`scripts/package_signature.py`, the same format). Workflows: **Check** on pull requests and pushes,
  **Page** publishes `site/index.html` (search, categories, versions, links) with `index.json` on GitHub Pages.

### The hub

The hub's Packages page (hub repository, `src/core/Packages.*`) reads the same index: search, categories, the newest
version for the installed engines, signed packages, links to the manual and the repository. Installing stays in the
editor, which knows the project.

## Stages

1. Core: index, validation, SHA-256, Ed25519 signing and checking, trust in `PackageCatalog`, project settings, tests. Done.
2. `me-package`, the package template, the registry repository's files (check, page). Done.
3. Package Manager: the registry by default, install / update from Releases with hash and signature, signature status, MCP tools. Done.
4. The hub's Packages page. Done (hub repository).
5. Create the registry repository and turn on GitHub Pages (needs the repository owner), then publish a first package (e.g. a sample
   moved out of the engine) to try the whole path.
6. Later: per-package documentation inside the editor's docs site (today: the package's own `Documentation~` or its
   link), install from the hub straight into a project, download counts
   (GitHub's release asset counters).
7. Revoked keys: core, editor, `me-package verify --index`, the registry's check and page, the hub. Done.

## What changed during implementation

- The plan said "signing package libraries"; the signature covers every file of the package instead, because C#
  scripts and C++ sources compile into code too and one file list is as simple as a list of libraries.
- `.meta` files are left out of the signature: the editor's asset database writes them into package folders.
- The registry check refuses a changed `publicKey` in a pull request: a stolen GitHub account could otherwise publish
  a new key and a malicious version in one step.
- Archives are `.tar.gz`, not `.zip`: the system `tar` reads them on Windows 10+, Linux and macOS, so neither the
  editor nor the hub needs an unzip library.

- Trying the whole path with a first package (*Day and Night*, engine 0.6.0, a registry on localhost) found:
  - `me-package pack . out` with the key in the package folder, as the registry's README said, packed the **secret key**.
    Keys are never packed now, a key under another name stops `sign`, and an output folder inside the package is refused;
  - the template's `.gitignore` went into the package and kept `signature.json` out of the repository of the game that
    installed it: on the next computer the package was unsigned and its C++ refused;
  - git on Windows (`autocrlf`) changed line endings and so broke signatures: installing writes `Packages/.gitattributes`;
  - `^0.6.0` for every package hid C# packages from engine 0.7: packages without compiled code get `>=`;
  - `packages_registry` and `packages_install` failed without their optional arguments;
  - on Linux and macOS, MSBuild's background processes inherited the port of the editor's MCP server and kept it
    after the editor was closed.

- Trying revoked keys in the editor (a throwaway key, a registry on localhost, a package with C++) found that **an update from
  the registry kept running the old C++ library**: the files of an archive keep the dates of their release, older than the
  library built from the previous version, so nothing looked changed. After a leak that would have left the library compiled
  from the thief's sources in use, under a valid new signature. Installing now deletes what was built from the previous
  version. A library that is in memory when its key is revoked is not used again either, until the editor restarts.

## Open

- Signing covers what a package is, not what it does: review in the registry stays a human's job.
- Native libraries in `Plugins/` must match the engine's ABI (`kPackageAbiVersion`); a registry version's `engine`
  range should be narrow (`^0.5.0`) for packages with C++.
