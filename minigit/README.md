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
- `log` prints up to 100 NUL-terminated ID and summary pairs separated by a tab. Use full IDs, branch or tag names, and common parent selectors such as `HEAD^2`. Traversal respects shallow boundaries. Abbreviated IDs and reflogs are unsupported.
- `diff` compares HEAD with the final contents of tracked regular files. It rejects linked and unmerged entries, detects binary data by content and does not run custom drivers. The CLI refuses truncated patches. Agent responses report truncation at the 80,000-byte output limit or when internal processing limits are reached.

## Experimental local writes

The standalone CLI supports `init`, `init-bare`, `add`, `commit`, `branch`, `checkout` and `merge` on Windows, Linux and macOS. Windows uses BCrypt and zlib. Offline initialization does not grant sandbox access to the Agent or team service.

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

`branch REPO NAME` creates a local branch at HEAD. `checkout REPO NAME` switches a clean tracked worktree and refuses untracked collisions. `merge REPO NAME` fast-forwards when possible. Agent and hosted merges preserve two parents. Two independent bases are merged recursively into a virtual ancestor, up to eight levels deep. Conflicts during ancestor construction stop the merge. With three to eight top-level bases, every base must produce the same clean tree. Overlapping text edits, competing binary changes and delete/modify conflicts return paths without publishing the merge. MiniGit aligns unambiguous file renames (exact matches or modified text with at least 60% matching whole-line bytes) with edits on the opposite side. It combines disjoint text edits with a bounded line comparison. Text inputs over 2 MiB or beyond the comparison budget can produce conservative conflicts. Linked trees, file/directory transitions and checkout across multiple worktree mounts are unsupported. Windows rejects reparse points and names containing a tilde during checkout.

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

## Smart HTTP and SSH

Build the optional standalone client with libcurl development files installed. The default offline build remains network-free.

```sh
make -C minigit HTTP=1 -j2
mini=build-native/minigit-http/minigit
url=https://github.com/octocat/Hello-World.git
"$mini" clone "$url" hello
"$mini" fetch hello "$url" master
"$mini" merge hello FETCH_HEAD
```

For CMake use `cmake -S minigit -B build/minigit -DMINIGIT_HTTP=ON`. Run `make -C minigit HTTP=1 interop` to verify both object formats against a local Git CGI server. The reference Git client is used only in tests.

- `clone URL DEST [BRANCH] [--depth N]` requires a new destination. It checks out a single branch, records its origin and upstream, and uses the remote's SHA-1 or SHA-256 object format. The destination appears after checkout succeeds. Empty remotes are unsupported.
- `fetch REPO URL [BRANCH] [--unshallow]` negotiates a non-thin pack using the previous verified MiniGit fetch tip for the same URL and branch. Other sources and full history restoration use a fresh download. Without a branch, clone and fetch use the remote HEAD. Fetch verifies the pack and reachable history before replacing `FETCH_HEAD`. It leaves the index, worktree and local branches unchanged. Use `merge REPO FETCH_HEAD` separately. The clone-time tracking ref is not refreshed by an explicit URL fetch.
- `push REPO URL BRANCH` publishes a same-named local branch. Creation and fast-forward updates are supported. The request includes the advertised old ID and requires server confirmation. If a connection breaks during push, verify the remote ref before retrying.

For HTTPS Basic authentication supply `MINIGIT_HTTP_USER` and `MINIGIT_HTTP_TOKEN` through a trusted environment and append `--auth` to the command. Credentials are sent only with this flag. Never put secrets in the URL. Redirects and URL credentials are rejected. Plain HTTP is restricted to unauthenticated `127.0.0.1:PORT` test servers.

The client uses the Git v0 smart HTTP protocol, with in-memory limits of 256 MiB for a pack and for expanded traversal, 64 MiB per object and 200,000 objects. Interrupted imports may leave unreachable objects. Git LFS, forced pushes, delete operations and multi-ref transactions are unsupported. Agent tools and hosted publication continue to operate locally.

Use a positive clone depth to limit history. Ordinary fetches preserve the shallow boundary. To restore history, fetch the same branch with `--unshallow` before pushing or using hosted local fetch. MiniGit checks that all previous boundaries have complete history before removing the shallow file. HTTP discovery and downloads retry once on a truncated, empty or interrupted response. Retries restart the request from the beginning. Push POSTs are never automatically replayed by MiniGit.

The network build enables `ssh://[user@]host[:port]/absolute/path.git` via OpenSSH on PATH on POSIX or the Windows system OpenSSH client. Use trusted known_hosts entries and noninteractive keys or an SSH agent. The client disables SSH config files and forwarding, requires strict host key checks and rejects `--auth`, encoded paths and shell syntax. The SSH interoperability test substitutes a local executable for OpenSSH and runs standard Git server processes.

Initial non-recursive clones preserve submodule commit IDs in the index and create empty directories. They do not contact submodule URLs. MiniGit still refuses worktree updates involving existing submodule indexes and does not initialize submodules. Initial POSIX checkout accepts relative symbolic links pointing directly to tracked regular files. Absolute, escaping, dangling and chained links are rejected. Windows and subsequent branch switches still refuse symbolic links.

On Linux with OpenSSH server installed, run `sh minigit/openssh_interop.sh build/minigit/minigit` as a regular user. The test uses ephemeral keys and a loopback-only server, verifies rejection of an unknown host, then tests authenticated clone, push and fetch. It leaves the user's SSH configuration and trust store unchanged.

Windows CI runs `ssh_authenticated.py` on a disposable GitHub-hosted runner with AsyncSSH 2.26.0 as a loopback server. It uses the system OpenSSH client, ephemeral keys and standard Git pack services. The fixture refuses to overwrite existing key or trust files. On POSIX, run `python3 minigit/ssh_authenticated.py build/minigit/minigit` with AsyncSSH installed in a test environment. All POSIX test keys stay inside the temporary directory.
