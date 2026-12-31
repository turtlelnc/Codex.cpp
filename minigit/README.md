# MiniGit read-only repository tools

MiniGit is a read-only C++17 library for discovering worktrees and bare repositories. It follows `.git` files and linked worktree `commondir` files, resolves symbolic `HEAD` and detached `HEAD`, and reads loose and packed refs. The API reports object IDs recorded in the refs and supports their SHA-1 and SHA-256 forms. An unborn `HEAD` has a symbolic name and no object ID.

## Standalone build

From the project root, use GNU Make, a C++17 compiler, pkg-config, OpenSSL Crypto and zlib development files. Building the library and CLI requires no Git, libgit2, CMake or network access.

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

## Alternative CMake build

```sh
cmake -S minigit -B build/minigit
cmake --build build/minigit
ctest --test-dir build/minigit --output-on-failure
```

The standalone library uses OpenSSL Crypto and zlib. The fixture tests run without Git. With Git 2.29 or newer, CTest compares repository metadata and index entries against Git-created repositories in both object formats.

The library supports Git's files ref backend, full worktree indexes (versions 2–4), loose objects and packs with v1 (SHA-1) or v2 indexes. Packed object reconstruction supports bounded offset deltas and reference deltas within the same pack. Reftable, split and sparse indexes, object or index writes, and worktree writes are outside its scope. The configuration reader handles the local settings used to interpret repository metadata. It does not expand configuration includes or apply environment overrides.

Only open metadata you are authorized to read. A `.git` file or `commondir` can point outside the worktree. The reader rejects symlinks in loose ref paths and does not provide a filesystem sandbox. Metadata reads do not acquire Git locks or establish a snapshot. Concurrent changes can become visible between reads.

## Remote compatibility

When MiniGit adds initialization, use SHA-256 as the default for new standalone repositories. Open existing repositories in their configured format and use the format negotiated with the remote when cloning. Keep SHA-1 interoperability for repositories and servers that use it.
For example, the Codex.cpp GitHub remote advertised `object-format=sha1` during a Git protocol v2 reference lookup.

Replacing the application Git backend requires interoperable clone, fetch, push, pull, and remote management. Verify smart HTTP(S) against GitHub, GitLab, and Gitea with the same object history, refs, and working files as standard Git. Keep a local reference server in CI for deterministic protocol, cancellation, and interrupted-transfer tests. Exercise public clones and authenticated access separately. Run write tests against temporary repositories.

Remote support depends on pack and delta handling, object validation, and transactional ref updates. Verify the received pack and required objects before publishing refs. Keep credentials in the host's credential layer and require the existing authorization and sandbox checks for network operations. GitHub pull requests, issues, and Actions use GitHub service APIs and have their own authorization and compatibility tests.
