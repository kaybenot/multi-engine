# Multi Engine packages

The public, free package registry of [Multi Engine](https://github.com/kaybenot/multi-engine). It is only a list:
[`index.json`](index.json). Every package lives in its own repository, its files are archives in that repository's
Releases, and its manual is its own `Documentation~` folder. The editor's Package Manager and the hub read the list;
[the registry's page](https://kaybenot.github.io/multi-engine-packages/) shows it.

Nothing here costs anything: GitHub hosts the list, the page, the checks and every package's files.

## Adding a package

1. **Make a package** in its own GitHub repository: a folder with `package.json` (see
   [Packages](https://github.com/kaybenot/multi-engine/blob/main/docs/engine-guide.md#packages)) at the root of the repository.
   Give it an id of your own (`com.yourname.inventory`; ids starting with `me.` belong to the engine), a version, the engine
   version it needs (`"engine": "0.5.0"`), a license and a manual in `Documentation~/en/index.md`.
2. **Make a signing key** once, with the engine's `me-package` tool (in the engine's `bin` folder):
   ```
   me-package keygen my-packages.key
   ```
   Keep the secret key private (a repository secret, never a commit). The public key it prints goes into the registry.
3. **Release a version**: sign the package, pack it and attach the archive to a GitHub Release of your repository:
   ```
   me-package sign . ../my-packages.key
   me-package pack . ../out --url https://github.com/you/your-repo/releases/download/v1.0.0
   ```
   `pack` prints the version's entry for `index.json` (engine range, URL and SHA-256). Files of the repository itself
   (`.git`, `.github`, `.gitignore`, `.gitattributes`, `*.key`) are neither signed nor packed. The engine's
   [package template](https://github.com/kaybenot/multi-engine/tree/main/templates/package) has a workflow that does this
   for every `v*` tag, with the key in a secret named `ME_PACKAGE_SIGNING_KEY`.
4. **Open a pull request** here that adds your package to `index.json` (keep the list sorted by id):
   ```json
   {
     "id": "com.yourname.inventory",
     "displayName": "Inventory",
     "description": "Items, bags and equipment slots, replicated from the server.",
     "author": "Your Name",
     "category": "Gameplay",
     "license": "MIT",
     "keywords": ["items", "rpg"],
     "repository": "https://github.com/you/your-repo",
     "documentation": "https://github.com/you/your-repo/tree/main/Documentation~/en",
     "publicKey": "ed25519:<the public key from keygen>",
     "versions": [
       {
         "version": "1.0.0",
         "engine": "^0.5.0",
         "url": "https://github.com/you/your-repo/releases/download/v1.0.0/com.yourname.inventory-1.0.0.tar.gz",
         "sha256": "<from me-package pack>"
       }
     ]
   }
   ```
   The **Check** workflow downloads the archive, compares its SHA-256, unpacks it and checks that `package.json` has the
   same id and version and that every file is signed with your key. A maintainer looks at the package and merges.

   `"engine"` is the range of engine versions that are offered the package. Compiled code (C++, ready assemblies) needs one
   0.x version (`^0.6.0` = 0.6.x); a package of C# scripts compiles with the game, so it can say `>=0.6.0`. Unlike the
   archive the range can be changed later, when a newer engine turns out not to work.
5. **New versions**: release, then a pull request that adds an entry to `"versions"`. Published versions never change:
   fix a mistake with a new version.

## Rules

- Packages are free and open: a license that lets anyone use the package in their games, and public source.
- The archive is the package folder (`package.json` at its root, or in one top folder), a `.tar.gz` from the package
  repository's Releases. Native code comes as source (`Native/`, built by the editor against the engine's SDK) and/or
  prebuilt libraries (`Plugins/<platform>/`).
- Every file is signed (`signature.json`). The editor refuses native libraries of a package whose files do not match
  the signature, and remembers the key a package was installed with: an update signed with another key is refused.
- A lost or leaked key: open an issue. Only a maintainer changes a package's `publicKey` (the check fails on such a change
  in a pull request).

## For maintainers

- `python scripts/validate.py index.json` checks the rules (the same as `me-package check-index` and the engine's
  `validatePackageRegistry`); `--download --base <old index.json>` also checks new releases.
- `python scripts/package_signature.py verify <folder> [ed25519:<key>]` checks a package folder.
- The page is `site/index.html`, published with `index.json` by the **Page** workflow (Settings > Pages > Source: GitHub Actions).
- The **Discord** workflow posts new packages and versions, and failed runs on `main`, to the project's Discord server
  ([setup](https://github.com/kaybenot/multi-engine/blob/main/docs/design/discord.md)).
- These files come from the engine repository (`tools/package-registry`); change them there first.
