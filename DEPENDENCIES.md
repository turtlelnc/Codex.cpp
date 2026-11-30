# Fixed dependencies

The project builds the vendored C and C++ directly with the active Xcode SDK. The device and simulator builds use no Homebrew libraries, package resolution or download step. The macOS regression harness uses Homebrew uvwasi 0.0.23 and libuv 1.53.0.

| Component | Source | Verification |
|---|---|---|
| Core and patched wasm3 0.9.0 | Local handoff already tested on this Mac, copied to `Baseline/`. The [fixed handoff ZIP](https://raw.githubusercontent.com/turtlelnc/Codex.cpp/34eb973/wasm-plugin-backend-macos-test.zip) is the alternative source. | `Baseline/deps/manifest.json` records upstream versions and the cancellation patch digest. The Bash 3.2 compatibility edit is in `Baseline/core/build-core.sh`. |
| llvm.wasm | Local copy from wasm-clang-lab. Published in [wasm3-self-compiling at a09f1996](https://raw.githubusercontent.com/wasm3/wasm3-self-compiling/a09f1996c5fdfca0d9d77e4270f747788fdd08ca/wasm/llvm.wasm). | `Baseline/LLVM_WASM.sha256` and an App startup assertion. `WasmInputs/llvm.wasm` is the identical resource. |
| uvwasi 0.0.23 | [Source archive](https://codeload.github.com/nodejs/uvwasi/tar.gz/refs/tags/v0.0.23), extracted to `Vendor/uvwasi`. | SHA-256 `cdb148aac298883b51da887657deca910c7c02f35435e24f125cef536fe8d5e1`. |
| libuv 1.53.0 | [Source archive](https://codeload.github.com/libuv/libuv/tar.gz/refs/tags/v1.53.0), extracted to `Vendor/libuv`. | SHA-256 `279f3f67a24bb9921fe999ca6cd5e332fade8d515873ef9ba054b70e70a31d9e`. |

Restore a vendor directory by downloading its archive, verifying its SHA-256, then extracting with `tar xzf ARCHIVE -C EMPTY_VENDOR_DIRECTORY --strip-components=1`. Licenses are alongside the sources and under `Baseline/runtime/licenses/` and `Baseline/deps/`.

If the LLVM resource needs restoring, place the verified binary at `Baseline/deps/clang-wasm/llvm.wasm`, then run from the project directory:

```sh
(cd Baseline && shasum -a 256 -c LLVM_WASM.sha256)
cp Baseline/deps/clang-wasm/llvm.wasm WasmInputs/llvm.wasm
```

## Shared Agent tool lifecycle

`App/SharedAgent/agent_tool_call.hpp` is the vendored Codex.cpp source at
`core/agent_tool_call.hpp` from desktop commit
`601ba0b0afca5940bfc97c5bc87624afbb343587` (Git blob
`9cdb820cf64704c7444c9faa9eb2275f53b9676a`). Update the implementation in
Codex.cpp and import the reviewed revision into the standalone iOS project:

```sh
git -C "$CODEX_CPP_CHECKOUT" show "$CODEX_CPP_REVISION:core/agent_tool_call.hpp" \
  > App/SharedAgent/agent_tool_call.hpp
git hash-object App/SharedAgent/agent_tool_call.hpp
```

The common code gates tool execution and returns one result with its original
call ID. Desktop and iOS provide their existing approval policy, workspace
access, and model transport. iOS compiles this code directly into the app
through `CoreBridge.mm`.

For the read-file round trip, start `python3 Tests/local_model_fixture.py --port 18882`.
Run `CodexLocalAgentUITests/testSharedAgentFileReadApprovalAndResult` on an iPad
simulator using the CodexPrototype scheme. The test uses a temporary workspace
and covers both approval and denial. On desktop, use the `codex-self-test`
target, or run the CLI against the same fixture with a workspace containing
`sample.txt` whose exact contents are `Shared read fixture.`:

```sh
codex-cpp --root "$TEST_WORKSPACE" --provider custom --api chat \
  --base-url http://127.0.0.1:18882 --model fixture-chat --no-api-key \
  --json 'Shared Core desktop read.'
```

`App/SharedAgent/agent_turn.hpp` pins the sequencing code from Codex.cpp commit
`b4549e1258d764c122e5f4f096b852dbff60ae0c` (Git blob
`28f0cf7213aa2a08cac6a7fe0b4287cf242195e0`). Import it with the same command
above, using `core/agent_turn.hpp` and `App/SharedAgent/agent_turn.hpp` as the
source and destination. The shared turn schedules model steps, rejects invalid
or duplicate call IDs, and requires a matching result for each pending tool
before permitting another model request. The iPad test also stops a read while
approval is pending and checks that its result never enters the next request.
