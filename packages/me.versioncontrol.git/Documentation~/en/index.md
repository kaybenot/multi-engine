# Version control (git)

Git inside the editor: see what changed, commit, browse the history, switch and merge branches, push and pull, and publish a new project to GitHub - without leaving the editor. It runs the `git` installed on the machine, so the repository is an ordinary one: the command line, GitHub Desktop or an IDE work on it as well, and sign-in goes through git's own credential helper (Git Credential Manager opens a browser the first time).

New projects get a `.gitignore` that leaves out `Library/`, `Saved/` and build output, and `.gitattributes` for line endings and binary assets.

## Usage example

1. Window → **Version control** (Ctrl+0). In a project without git: **Create git repository**.
2. **Changes** lists modified, new and deleted files (the Project panel marks them too). Write what changed and why, keep the files you want checked, **Commit** - or **Commit and push**.
3. **Remote**: set the URL of an empty repository (GitHub, GitLab, a server of your own), or **Publish to GitHub**: name it, choose *Private*, done.
4. Working with others: **Fetch** to see what is new, **Pull** to apply it (fast-forward only: when both sides changed, merge on a branch), **Push** to send your commits.
5. **Branches**: create and switch (uncommitted changes go with you if they don't conflict), merge another branch into the current one. Conflicts are resolved in your code editor, then committed.
6. **History**: the commit graph; right-click a commit to copy its hash.

The status bar shows the branch and whether there is something to commit or push.

## Notes

- Scenes are saved when you commit, so a commit always contains what you see.
- Commit `Assets/`, `Scripts/`, `ProjectSettings/`, `Packages/` and the project file; never `Library/` (the editor rebuilds it) or `Saved/` (local data: the play-mode database, prefs).
- Large binary assets (textures, models) are best kept with Git LFS, set up with the git command line.
