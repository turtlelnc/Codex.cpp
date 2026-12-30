# MiniGit repository metadata

MiniGit is a read-only C++17 library for discovering worktrees and bare repositories. It follows `.git` files and linked worktree `commondir` files, resolves symbolic `HEAD` and detached `HEAD`, and reads loose and packed refs. The API reports object IDs recorded in the refs and supports their SHA-1 and SHA-256 forms. An unborn `HEAD` has a symbolic name and no object ID.

```sh
cmake -S minigit -B build/minigit
cmake --build build/minigit
ctest --test-dir build/minigit --output-on-failure
```

The fixture test runs without Git. With Git 2.29 or newer, CTest also compares metadata against Git-created repositories in both object formats. Git is only used in this interoperability test.

The library supports Git's files ref backend. Reftable, object reads and writes, commit validation, index access, and worktree operations are outside its scope. The configuration reader handles the local settings used to interpret repository metadata. It does not expand configuration includes or apply environment overrides.

Only open metadata you are authorized to read. A `.git` file or `commondir` can point outside the worktree. The reader rejects symlinks in loose ref paths and does not provide a filesystem sandbox. Metadata reads do not acquire Git locks or establish a snapshot. Concurrent changes can become visible between reads.
