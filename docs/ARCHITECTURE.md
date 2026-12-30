# 原生运行时结构

程序从 `codex.cpp` 进入 `codex_runtime_main`。`codex_runtime.inc` 记录应用各模块的装配顺序，供主程序与运行时自测共用。生产入口和测试各自定义 `main`。

## 编译边界

| CMake 目标 | 源码 | 职责与依赖 |
| --- | --- | --- |
| `codex-core` | `src/core/` | 文件操作、路径判断、文本和 JSON。仅依赖 C++ 标准库 |
| `codex-protocol` | `src/agent/protocol.cpp` | 解析 Responses 和 Chat Completions，处理 SSE 分片。依赖核心库 |
| `codex-http` | `src/runtime/http.cpp` | HTTP 请求、响应大小限制、取消和来源地址规范化。依赖核心库、线程和 libcurl |
| `codex-runtime` | `codex_runtime.inc` 与下表所列模块 | CMake 接口目标，汇总上述库、libgit2、MiniWeb 和嵌入资源等依赖 |

前三个目标是独立静态库。其余原生应用模块仍以 `.inc` 组合到同一个翻译单元。修改这些模块会重编主程序。新增纯解析或转换功能时，优先在对应静态库内实现，通过头文件提供接口。

## 一次命令如何执行

1. `src/cli/dispatch.inc` 识别子进程、预览、更新、插件、Web 和远程命令。普通会话经过参数解析和提供商配置后进入 `CliSession::run`。
2. `src/cli/bootstrap.inc` 注册本地工具、插件和 MCP 服务。`CliSession` 持有当前会话、模型客户端、工具路由、终端和前端连接。
3. `src/cli/interactive.inc` 读取输入并处理 Web 交接、设置和退出。其余命令依次交给 `src/cli/commands/` 中的处理器。处理器返回 `Unhandled`、`Handled` 或 `Quit`。插件提示词扩展的匹配位置会影响同名命令的优先级。
4. 普通消息交给 `src/agent/turn.inc` 中的 `TurnRunner`。它通过 `agent.turn` 插件服务调用内置实现，准备上下文、调用模型、处理工具输出并写回会话。`TurnState` 保存计划模式、目标、上一条回答和待发送附件。
5. `src/tools/router.inc` 负责工具分发与审批。工作区操作经过路径和权限检查。进程管理和终端恢复位于 `src/runtime/`，会话记录和锁分别位于 `session.inc` 和 `session_lock.inc`。

## 智能体执行与恢复

- `src/agent/executor.inc` 管理直接返回答案的插件回合。`agent.turn` 也可以把请求转给内置实现。一次回合只有一个执行方负责写入最终答复。
- `src/runtime/store.inc` 将追加、替换和读取交给 JSONL 或内存存储。`sqlite_store.inc` 提供可选 SQLite 实现。会话仍负责校验记录、独占锁、事件分发和重放。
- `src/agent/group.inc` 解析智能体关系和权限。`scheduler.inc` 把独立的模型请求分配到工作线程，通过宿主队列执行提示词构造和只读工具调用。工作线程不操作终端，也不直接写主会话。任务按完成时间发送状态，按输入顺序返回结果。
- `src/web/workflow_schema.inc` 在保存和执行时校验工作流并展开有限循环和子流程。`src/agent/flow.inc` 执行计划并保存游标。带工具的步骤在执行前标为进行中，只有明确成功后才推进检查点。详见[工作流文档](WORKFLOWS.md)。

| 其他目录 | 内容 |
| --- | --- |
| `src/web/` | 原生 Web 服务、HTTP 报文、工作区、子进程、会话快照和多人服务 |
| `src/git/` | libgit2 操作、Agent Git 工具与服务端适配 |
| `src/team/` | 协议协商、团队客户端、远程及本地终端界面 |
| `src/plugins/` | 插件加载、服务注册、原生模块与创建工具 |
| `web/`、`miniweb/`、`plugin/` | 浏览器客户端资源、嵌入式预览引擎和公共插件接口 |

## 回归测试

从仓库根目录执行以下命令。安装 Node.js 后再配置 CMake，可同时启用 CLI 和 HTTP 集成测试。

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release --target codex-check --parallel 2
```

在同一个构建目录中重复运行已编译的测试：

```sh
(cd build && ctest -C Release --output-on-failure)
```

仅修改 JSON 或流式协议时，可只构建并运行核心测试。以下路径适用于单配置生成器。

```sh
cmake --build build --target codex-core-test
./build/codex-core-test
```

`codex-self-test` 默认使用独立临时目录，失败时打印并保留现场。指定目录参数会沿用该目录的内容。在真实终端中直接运行它可额外验证终端模式和异常恢复。完整的平台、插件和浏览器测试见 [原生 CI 工作流](../.github/workflows/native.yml)。
