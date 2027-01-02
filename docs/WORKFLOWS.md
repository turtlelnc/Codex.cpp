# 工作流与子任务

普通对话由主模型按需分工。使用 `/workflow run` 时，宿主按保存的 JSON 执行步骤，模型只在指定的智能体节点中处理任务。相同的结构化输出会走相同的分支，模型生成的内容本身仍可能变化。

## 试跑一次需求审查

1. 在网页设置的「SubAgent 分组」中保留默认的 `lead → helper` 关系，确认已启用 SubAgent。为模型选好提供商和凭据。
2. 在「工作流」中导入 [review.json](../examples/workflows/review.json)，名称用 `review`。点击「保存分组」。终端也可通过 `/agents` 打开 Workflows，输入名称和 JSON 节点数组。
3. 在对话中发送下面的第一条命令。检查点暂停后，在同一会话中发送第二条命令。

```text
/workflow run review 设计一个能检测重复行的 CSV 导入器
/workflow resume review
```

示例让两个独立的 helper 分别分析边界条件和测试用例，随后再由 helper 审查。审查输出必须是带布尔字段 `approved` 的 JSON 对象。条件不满足时，恢复后还会生成改进建议。最后返回三项结果，跳过的步骤为 `null`。这会发出三到四次模型请求，提供商重试可能额外计费。

WebUI 可拖动步骤或使用箭头排序，连接输入时填写上游 ID。导出文件只含当前流程的节点数组，引用的子流程和智能体需另行配置。导入其他人的模板前，检查工具参数、委派目标和数据去向。

## 编排规则

每个分组的 `workflows` 是名称到步骤数组的映射。每步需要同级唯一的 `id` 和 `type`，名称和 ID 使用字母、数字、下划线或连字符。只能引用同一层前面已定义的步骤。默认按数组顺序执行，返回最后一步的结果。

| 类型 | 配置与结果 |
| --- | --- |
| `agent` | `agent` 指定主智能体的直接下级。任务包含 `prompt`、用户输入和所选 `inputs`，结果保留 JSON 类型或作为文本。 |
| `parallel` | `tasks` 为 1–16 个包含 `agent` 和 `prompt` 的对象。按输入顺序收集结果，执行并发度受调度策略约束。 |
| `condition` | 从 `from` 指向的对象读取 `key`，和 `equals` 作 JSON 比较，返回布尔值。缺少键时停止。 |
| `switch` | 从 `from` 读取 `key`，用其值查 `cases` 映射，未匹配时取 `default`。 |
| `join` | 将 `inputs` 指定的结果按 ID 组成对象。 |
| `tool` | `tool` 和 `arguments` 由配置固定，沿用主智能体的工具许可、沙箱和审批。输出为文本。 |
| `approval` | 显示 `prompt`，拒绝后停止。 |
| `checkpoint` | `pause: true` 在还有下一步时暂停，保留恢复位置。 |
| `sequence`、`loop` | 执行嵌套的 `steps`，循环的 `count` 为 1–8。返回最后一次的最后一步结果。 |
| `subworkflow` | 用 `name` 引用另一流程，禁止循环引用，返回子流程的最终结果。 |

普通节点可添加 `"if":{"from":"passed","equals":false}`，不匹配就跳过。容器节点 sequence、loop、subworkflow 不接受 if。条件只比较值，不执行脚本。模型输出不能改写工具名或参数。

`agent` 的 `retry` 允许失败后额外尝试 0–3 次，随后可以通过 `fallback` 指定备用下级。两者都要求相应智能体没有可调用的工具或下级。用户取消不会触发自动重试。

## 并行与权限

- `auto` 默认最多并发两个请求，`parallel` 最多四个，`serial` 逐个执行。同一提供商基础地址在同一批中最多两个并发请求。普通对话可通过 `subagent_batch` 一次分配独立任务。
- 无工具或仅可使用内置 `read_file`、`list_dir` 的叶节点可以并发请求模型。宿主线程按顺序执行读取。涉及写入、其他工具、嵌套委派、Codex 登录态或替换了模型请求服务的插件时，调度器串行执行。所有成员共享工作区，没有独立 Git Worktree。
- 每次子任务最多请求模型 12 次，每轮合计最多 32 次。输入预算 `input_budget` 以字符串保存，默认 `"1000000"`。界面显示估算值，实际费用以提供商为准。
- 分组最多 16 个流程，配置共 16000 字节。最多嵌套 8 层，展开后最多 64 步，还受会话步骤上限限制。单个智能体结果最多 64000 字节，检查点结果总计最多 512000 字节。
- 子任务不会自动收到上级的完整历史。传入的任务、引用的结果以及有普通工具权限时附加的项目指令和环境信息，都会发送给对应提供商。输入和输出摘要会进入会话事件，团队共享会话的读者也能看到。

## 监控与恢复

终端的 `/workflows`、`/tasks`、`/checkpoints` 分别显示配置、最近活动和当前会话的工作流状态。在 WebUI 展开任务树可检查请求数、估算用量及摘要。发起者可以暂停交付、继续、取消或手动重试受支持的子任务。每个任务最多一次手动重试。暂停只暂存结果，不能停止服务端计算或计费。

每个会话的每个工作流保留一个最新检查点。检查点必须是单条以换行符结尾的完整记录。发现多条记录或缺少结尾换行符时，恢复会停止并保留原文件。再次 run 会覆盖原进度。恢复时要保持工作流配置、身份、权限、模型与提供商地址一致。用 `/workflow resume 名称` 继续，不能附加新任务。已完成步骤会被跳过。工具执行中断或具有工具权限的智能体异常退出时，宿主可能无法判断副作用是否已经发生，此时会拒绝恢复。请先核对工作区，再决定是否重新发起任务。

## 可选存储

默认使用 JSONL。非交互 CLI 可以使用 `--session-backend memory` 临时运行，退出后不能恢复，也不能使用暂停检查点。此选项仅改变会话存储，工具仍可按许可修改工作区。

如需跨进程使用 SQLite，请安装 SQLite 3.31 以上的开发包并构建可选后端。

```sh
cmake -S . -B build-sqlite -DCODEX_SQLITE=ON
cmake --build build-sqlite --target codex-cpp
build-sqlite/codex-cpp --session-backend sqlite -- "分析项目结构"
build-sqlite/codex-cpp --session-backend sqlite --list-sessions
build-sqlite/codex-cpp --session-backend sqlite --resume SESSION_ID -- "列出相关测试"
```

SQLite 数据按项目存放在应用配置目录下的 sqlite-sessions 中。它与 JSONL 会话列表分开，不自动迁移原记录。TUI 和 WebUI 仍使用 JSONL。
