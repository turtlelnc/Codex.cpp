# MiniGit repository tools

MiniGit is a C++17 library for discovering worktrees and bare repositories. It follows `.git` files and linked worktree `commondir` files, resolves symbolic `HEAD` and detached `HEAD`, and reads loose and packed refs. The API reports object IDs recorded in the refs and supports their SHA-1 and SHA-256 forms. An unborn `HEAD` has a symbolic name and no object ID.

## Standalone build

From the project root, use GNU Make, a C++17 compiler, pkg-config, OpenSSL Crypto and zlib development files. Building the library and CLI requires no Git, CMake or network access.

```sh
make -C minigit -j2 test
build-native/minigit/minigit ls-files .
build-native/minigit/minigit ls-tree . src/agent
build-native/minigit/minigit show . README.md
build-native/minigit/minigit status .
build-native/minigit/minigit log . HEAD~1
build-native/minigit/minigit diff .
make -C minigit interop  # optional comparison with Git, requires Python 3 and Git 2.29+
```

The CLI takes a repository root or Git directory. Listings are binary, matching `git ls-files --stage -z` and `git ls-tree -z HEAD:<directory>`. Directory names are relative to the chosen tree. `show` writes raw committed file bytes, ignoring staged and working-copy changes. Paths are repository-relative with slash separators. Traversal never follows symbolic links or enters submodules. Use `libminigit.a` with the public headers for direct C++ access.

## Working tree and history

- `status` prints decimal flags from `status.h`, a tab, and the path, terminated by NUL. It compares HEAD, the index and the worktree without rename detection. Untracked scanning reads local `.git/info/exclude` and per-directory `.gitignore` files. Global exclusions, filters and all platform-specific Git pattern options are not supported. Submodule status uses the nested HEAD only.
- `log` prints up to 100 NUL-terminated ID and summary pairs separated by a tab. Use full IDs, branch or tag names, and common parent selectors such as `HEAD^2`. Abbreviated IDs, reflogs and shallow history boundaries are unsupported.
- `diff` compares HEAD with the final contents of tracked regular files. It rejects linked and unmerged entries, detects binary data by content and does not run custom drivers. The CLI refuses truncated patches. Agent responses report truncation at the 80,000-byte output limit or when internal processing limits are reached.

## Experimental local writes

The standalone CLI supports `init`, `init-bare`, `add`, `commit` and `branch` on Windows, Linux and macOS. Checkout and merge require POSIX. Windows uses BCrypt and zlib. Offline initialization does not grant sandbox access to the Agent or team service.

Use a disposable directory to try the standalone CLI.

```sh
repo=$(mktemp -d)
mini=build-native/minigit/minigit
"$mini" init "$repo"             # optional final argument sha1 or sha256
printf 'hello\n' > "$repo/hello.txt"
"$mini" add "$repo" hello.txt
GIT_AUTHOR_NAME=Example GIT_AUTHOR_EMAIL=example@example.org "$mini" commit "$repo" "First commit"
"$mini" log "$repo"
```

`init-bare REPO [BRANCH]` initializes an existing empty directory with SHA-1 for hosted compatibility. It defaults to `main`. It refuses an invalid branch name or a nonempty destination.

`init` requires an existing directory without a .git entry. It creates main and refuses reinitialization. `add` takes explicit repository-relative file names, including tracked deletions. It stores regular files, executable bits and symlink targets. It rewrites a full v2 index without optional extensions. Unmerged entries, special index flags, hardlinked files and submodules are unsupported. Local ignore rules apply to new files. No attributes, clean filters, line-ending conversion or global exclusions are applied.

`commit` uses the staged blobs and the supplied author identity for both author and committer. It supports an unborn or attached local branch with at most one parent. It does not run hooks, sign commits or update reflogs. Only use these commands in ordinary local worktrees where those features are unnecessary.

`branch REPO NAME` creates a local branch at HEAD. `checkout REPO NAME` switches a clean tracked worktree and refuses untracked collisions. `merge REPO NAME` fast-forwards when possible. Agent and hosted merges preserve two parents. Three-way merges require one merge base. Overlapping text edits, competing binary changes and delete/modify conflicts return paths without publishing the merge. Rename detection, linked trees, file/directory transitions and checkout across multiple worktree mounts are unsupported.

The writer locks the index and publishes it by rename. Commit creation locks the index, HEAD and branch before publishing a loose ref. Failure may leave unreachable objects, or a partially initialized directory during init. This does not provide crash recovery or a sandbox against concurrent filesystem changes.

## Alternative CMake build

```sh
cmake -S minigit -B build/minigit
cmake --build build/minigit
ctest --test-dir build/minigit --output-on-failure
```

The standalone library uses OpenSSL Crypto and zlib. The fixture tests run without Git. With Git 2.29 or newer, CTest compares repository metadata and index entries against Git-created repositories in both object formats.

The library supports Git's files ref backend, full worktree indexes (versions 2–4), loose objects and packs with v1 (SHA-1) or v2 indexes. Packed object reconstruction supports bounded offset deltas and reference deltas within the same pack. Reftable, split indexes and sparse indexes are outside its scope. The configuration reader handles the local settings used to interpret repository metadata. It does not expand configuration includes or apply environment overrides.

Only open metadata you are authorized to read. A `.git` file or `commondir` can point outside the worktree. The reader rejects symlinks in loose ref paths and does not provide a filesystem sandbox. Metadata reads do not acquire Git locks or establish a snapshot. Concurrent changes can become visible between reads.

## Remote compatibility

MiniGit defaults to SHA-256 for new standalone repositories. Open existing repositories in their configured format and use the format negotiated with the remote when cloning. Keep SHA-1 interoperability for repositories and servers that use it.
For example, the Codex.cpp GitHub remote advertised `object-format=sha1` during a Git protocol v2 reference lookup.

Hosted transfers are limited to local repositories. Network clone, fetch, push, pull and remote management remain future work. Verify smart HTTP(S) against GitHub, GitLab, and Gitea with the same object history, refs, and working files as standard Git. Keep a local reference server in CI for deterministic protocol, cancellation, and interrupted-transfer tests. Exercise public clones and authenticated access separately. Run write tests against temporary repositories.

Remote support depends on pack and delta handling, object validation, and transactional ref updates. Verify the received pack and required objects before publishing refs. Keep credentials in the host's credential layer and require the existing authorization and sandbox checks for network operations. GitHub pull requests, issues, and Actions use GitHub service APIs and have their own authorization and compatibility tests.
