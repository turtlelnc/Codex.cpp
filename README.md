# Codex.cpp 单文件编译

把 `codex_sig_fixed.cpp` 放在当前目录。源码使用 C++17，请在编译命令中显式指定 `-std=c++17`。

## macOS（Xcode 或 Command Line Tools）

```bash
xcrun clang++ -std=c++17 -O3 -pthread codex_sig_fixed.cpp -o Codex
./Codex --help
```

macOS 上的系统 `g++` 通常也是 Apple Clang。省略 `-std=c++17` 时，如果编译器默认使用较早的标准，就会出现 `C++17 extension` 警告和 `std::filesystem::path` 找不到等错误。macOS 命令使用 Xcode 的工具链，省略 Linux 命令中的 `-ldl`。

## Linux（GCC）

```bash
g++ -std=c++17 -O0 -pthread codex_sig_fixed.cpp -ldl -o codex
./codex --help
```

Linux 命令已使用 GCC 14.2 验证。编译后也可以用 `--licenses` 查看内嵌许可证。
