# Codex.cpp 单文件编译

在 Linux 上用支持 C++17 的 GCC 编译。把 `codex_sig_fixed.cpp` 放在当前目录，然后运行：

```bash
g++ -std=c++17 -O0 -pthread codex_sig_fixed.cpp -ldl -o codex
./codex --help
```

以上命令已在 Linux 上使用 GCC 14.2 验证。查看源码内嵌的许可证可运行 `./codex --licenses`。
