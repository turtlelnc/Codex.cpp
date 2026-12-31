# Git backend audit

This audit inventories the native application at `513a929`. The existing CMake build already embeds libgit2 as its only application-managed Git backend. `LIBGIT2_TRIAL.md` documents the existing operator workflow.

Set `CODEX_CPP_GIT_BACKEND=minigit` on the Agent host to try MiniGit for
`git_read` with `branches`, `status`, `log` and `diff` on Linux and macOS. Windows currently enables only `branches`. The host selects the implementation and
uses the existing read-only worker. This path accepts workspace-local `.git`
directories with files-based refs and reports unsupported metadata as an error.
The default backend, writes, terminal and web review continue to use libgit2. The restricted status reader refuses hardlinked files and submodule metadata. See [MiniGit limits](../minigit/README.md).

## Entry points

| Entry point | Implementation and boundary |
| --- | --- |
| Local web workspace review | `src/web/app.inc` calls `git_review` in `src/git/git.inc` in process. It returns HEAD, status, tracked changes against the final working files, and untracked paths. |
| Terminal `/diff` | `src/cli/commands/workspace.inc` calls the sandboxed `git_read` worker for diff and status, then formats the response for the terminal. |
| Agent Git tools | `src/git/git_tools.inc` and `src/git/agent_git.inc` expose status, diff, log, local branch enumeration, initialization, staging, commit, branch creation, checkout, and merge. The same executable runs the worker as `--native-agent-git`. Mutations follow Agent approval and sandbox policy. |
| Agent `apply_patch` | The same sandboxed worker parses and preflights a unified Git diff through libgit2 and applies it to the working files. A scratch repository allows ordinary directories and keeps the workspace index intact. |
| Hosted projects | `src/web/web_multi.inc` invokes the distinct sandboxed `--native-git-command` worker in `src/git/git_server.inc` for initialization, inspection, checkpoint, publication, synchronization, and merge. The coordinator maintains the authoritative repositories, grants access to explicitly permitted local sources, and refreshes the workspace `.git` copy. |

The generic shell tool can execute system Git when the requested command and environment permit it. The test harnesses also use external Git to create fixtures, simulate an external client, and independently verify results. The Alpine release script installs Git in its build environment. The native Git paths above launch the application itself or call libgit2 directly.

## Build dependencies

- The top-level `CMakeLists.txt` fetches the libgit2 v1.8.4 source archive with a pinned SHA-256 and links `libgit2package` statically. CMake configures C and C++17, with the C compiler building libgit2. Libgit2 CLI, examples, tests, SSH, and HTTPS are disabled. It uses bundled regex, bundled zlib on Linux and Windows, and system zlib on macOS. A local source tree supplied with `FETCHCONTENT_SOURCE_DIR_CODEX_LIBGIT2` can replace the download for an offline build.
- The application also links libcurl, threads, and platform libraries. MiniWeb and embedded resources contribute to executable size. SQLite is optional. Preserve those settings when comparing Git backend build costs. Linux sandbox availability affects Agent and hosted entry points independently of Git availability. Windows currently lacks the default Agent sandbox the hosted Git worker requires.
- Packaging assembles the libgit2 and dependency notices in `cmake/Resources.cmake` and embeds them in the application. The static binary retains the corresponding distribution obligations.

## Compatibility and integrity

- Preserve the worktree, index, object store, and ref boundaries. Staging writes the index, committing records staged content, and `apply_patch` changes working files while leaving the real index intact. Confirm tracked and untracked behavior, ignore rules, unborn HEAD, and staged versus unstaged changes through the product entry points. Match documented output limits and distinguish conflict results from operational failures.
- Agent tools require the workspace root to match the reopened worktree and reject external metadata paths. Treat linked worktrees with external Git metadata and bare repositories as outside the Agent tool contract. Agent merge requires a full 40-character source ID, and the bundled libgit2 build uses its default repository format support. Repositories with alternative object or ref storage, split indexes, submodules, filters, or unusual filenames need feature-specific verification before claiming compatibility.
- Agent checkout and merge inspect the index and destination tree for protected paths and unsupported entry modes. Patch preflight and safe checkout reduce overwrite risk. Concurrent file changes or a filesystem failure after preflight can still leave partial working-file changes. Checkout updates HEAD after updating the worktree. The Agent's expected-HEAD check occurs before the operation, so a separate Git client can race with operations that lack a conditional ref update.
- Hosted merge checks the reviewed IDs in the coordinator and then resolves the source ref in the worker. Preserve the per-project queue and trust boundary around the authoritative repositories, especially if repository access changes. Conflicts are computed in memory. On success, the worker records `MERGE_HEAD`, checks out the result, conditionally updates the target ref, then cleans the repository state. Interruption recovery spans those steps and requires the hosted coordinator to preserve and honor the marker. The process-termination coverage is distinct from power-loss durability.
- Hosted publication imports the personal workspace history, including merge parents supplied by an external client. Its fetch, commit, and metadata refresh are separate steps. Preserve existing retry and recovery behavior and verify source and target refs, worktree contents, and index state after a failure. Repository snapshots and file checks provide stronger evidence than a successful subprocess exit alone.

## Baseline and comparison

Collect baseline and candidate measurements from fresh build directories. Use the same machine, compiler, generator, release flags, job count, dependency source/cache policy, and optional build settings. Record the full revision, operating system, architecture, CMake/compiler versions, and whether dependency acquisition was included. Measure configuration, clean build, and a second build with the same sources separately. The following commands use GNU tools on Linux.

```sh
git rev-parse HEAD
cmake --version
c++ --version
jobs=4
/usr/bin/time -v cmake -S . -B build-git-baseline -DCMAKE_BUILD_TYPE=Release
/usr/bin/time -v cmake --build build-git-baseline --target codex-cpp --parallel "$jobs"
/usr/bin/time -v cmake --build build-git-baseline --target codex-cpp --parallel "$jobs"
wc -c build-git-baseline/codex-cpp
file build-git-baseline/codex-cpp
readelf -d build-git-baseline/codex-cpp
```

Record elapsed time, peak resident memory, executable byte count, and dynamic dependency names. If comparing release artifacts, record stripped sizes separately and apply the same stripping tool to both. A static archive's size is a build artifact measurement. Use a linker map for attribution inside the executable. Run the candidate with the same commands and a separate build directory to keep the caches and artifacts independent.

```sh
node tests/libgit2_trial.cjs build-git-baseline/codex-cpp
node tests/native_smoke.cjs build-git-baseline/codex-cpp
node tests/agent_git_test.cjs build-git-baseline/codex-cpp
CODEX_TEST_NO_GIT=1 node tests/native_web_test.cjs build-git-baseline/codex-cpp
```

The local web trial starts the application with an empty `PATH`. The Agent and hosted fixtures put a failing Git executable ahead of the usual `PATH`, retaining system Git for the harness. Run the sandbox-dependent suites on a host that can execute the sandbox and report blocked suites separately from failures and passes. For integrity comparisons, use an independent client to check the final refs, merge parent count, status, and staged diff, and compare index bytes where the contract requires the index to remain intact.
