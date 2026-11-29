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
