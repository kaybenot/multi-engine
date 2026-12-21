# A Multi Engine package

A template for a package published in the [Multi Engine package registry](https://github.com/kaybenot/multi-engine-packages).
Copy this folder into a new GitHub repository, then:

1. Rename the package in `package.json` (`id`: lowercase, `com.yourname.something`; `me.` belongs to the engine) and fill in
   the rest. C# goes into `Scripts/Shared|Server|Client/`, C++ into `Native/` (built by the editor against the engine's SDK)
   and/or prebuilt libraries into `Plugins/<platform>/`, the manual into `Documentation~/en/`, examples into `Samples~/`.
   See [Packages](https://github.com/kaybenot/multi-engine/blob/main/docs/engine-guide.md#packages).
2. Add a `LICENSE` that lets anyone use the package in their games.
3. Make a signing key once: `me-package keygen my-packages.key` (the tool is in the engine's `bin` folder). Put the secret
   key (the file's 64 hex digits) into the repository secret `ME_PACKAGE_SIGNING_KEY`; keep the public key for the registry.
4. Raise `version` in `package.json`, commit, and push a tag `v<version>`: the **Release** workflow signs the package, packs it
   into `<id>-<version>.tar.gz`, attaches it to a GitHub Release and writes the registry entry into the release notes.
5. Open a pull request in the registry that adds the entry (the first time with the whole package entry, see its README).

Try the package before you publish it: Window > Package Manager > + Add > Package from folder.
