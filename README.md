# Codex.cpp 单文件编译

将 `Codex.cpp` 放在当前目录。以下命令均显式启用 C++17。初次排查可用 `-O0` 加快编译，确认通过后再换成 `-O3`。

## Windows（LLVM-MinGW）

在 PowerShell 中运行。使用 LLVM-MinGW 提供的 Clang 和 Windows GNU 目标工具链。

```powershell
clang++ -std=c++17 -O0 -pthread Codex.cpp -o Codex.exe -lws2_32 -lbcrypt -lshell32 -ladvapi32
.\Codex.exe --help
```

交叉编译时可按目标使用 `x86_64-w64-mingw32-clang++`、`i686-w64-mingw32-clang++` 或 `aarch64-w64-mingw32-clang++`。

## macOS（Apple Clang）

```bash
clang++ -std=c++17 -O3 -pthread Codex.cpp -o Codex
./Codex --help
```

使用 Xcode 或 Command Line Tools 提供的 Apple Clang。可以用 `clang++ --version` 查看当前编译器，或通过 `xcrun clang++` 选择 Xcode 工具链。

## Linux（GCC 或 Clang）

```bash
g++ -std=c++17 -O0 -pthread Codex.cpp -o Codex -ldl
./Codex --help
```

使用 Clang 时，把 `g++` 换成 `clang++`。编译后也可以用 `--licenses` 查看内嵌许可证。
