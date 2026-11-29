# Codex for iOS 远程首版

打开现有 `CodexPrototype.xcodeproj`，选择 **CodexPrototype** Scheme。设备签名继续使用原 App ID `local.codex.iosprototype` 和 Xcode 中现有的开发 Team。通过「工作区」连接 Codex.cpp，多列界面同时显示项目、会话和对话。窄画面可在列表与对话之间导航。「离线实验台」独立，点击构建时才读取 LLVM Wasm。

生产连接填服务器的 HTTPS 根地址、团队用户名和访问令牌。选择保存时，令牌存入设备解锁后可读的本机 Keychain。退出会销毁当前连接，保存项可在登录表单清除。App 使用系统 TLS 和无共享 cookie 的临时 URLSession。只有 Debug 配置允许局域网/回环 HTTP，供测试令牌和隔离的测试仓库使用。

## 协议

| 功能 | 线上接口和客户端行为 |
|---|---|
| 发现与鉴权 | `GET /api/protocol` 验证应用、服务模式、协议 1、作用域和快照能力，随后才使用 `POST /api/login` 和 `GET /api/me`。RPC 使用团队 cookie、CSRF、Origin 和 `X-Codex-Protocol`。 |
| 项目和会话 | `projects` 列出可访问项目。共享项目下使用 `snapshot` 读取历史及列表，`session` 选择历史会话或通过 null 新建。共享会话指针由服务器维护，切换动作串行，客户端丢弃离开视图后迟到的请求。 |
| 提交 | `send` 携带 `request_id` 和 `expected_session`。本地先原子保存不可变提交，再发请求。结果不明时用相同 ID 和原始文本重试。已确认的 job ID 用于匹配服务器状态。 |
| 同步 | 前台轮询服务器现有全量快照和 `project_status`。恢复前台后立即刷新。历史、待审批、工具和回复来自服务器。协议中的增量模式保留给后续优化。 |
| 审批和停止 | 审批重新获取快照并比对当前会话及一次性 token，服务器最终校验。具有 `stop.job.v1` 的服务器在快照返回正在执行的 job，停止绑定 job ID。原版服务器仍可发送与审批，停止按钮需要扩展服务器。 |

首版以共享项目会话为主。用户可以在工作区创建项目，在对话工具栏的「模型与权限」选择服务器已配置的服务和模型。项目创建者也可以登记新的服务。API 密钥经 HTTPS 提交到服务器。会话列表和历史遵循服务器快照窗口。项目作用域和审批权限仍由服务器控制。

产品布局取自 iPad 上的操作顺序。侧栏放项目和会话，主区域放对话和审批，共享模型及权限使用系统表单，实验台单独打开。WebUI 的功能作为范围参考，后续工程界面可沿用同一工作区上下文。需要专门设计和验证的部分包括只读文件浏览与 Diff、个人工作区与团队管理、工具完整日志和终端。

## 本机复跑

本次服务器以 main `729bd0935736b3ab54bdc83ed7e1aabbcdbe534f` 为基线，扩展分支为 `codex/ios-job-bound-stop`，联调提交 `e770e1802f361ec48a48a97b7b0a01ae9d5c68d2`。扩展只用于安全地绑定停止目标，并让移动端读取当前任务 ID。

```sh
# 在相邻 Codex.cpp-server clone 中运行
cmake -S . -B /tmp/codex-ios-server-build -DCMAKE_BUILD_TYPE=Release \
  -DOPENSSL_ROOT_DIR="$(brew --prefix openssl@3)"
cmake --build /tmp/codex-ios-server-build --target codex-cpp -j 3
node tests/native_web_test.cjs /tmp/codex-ios-server-build/codex-cpp
```

回到 iOS 工程目录，先启动真实服务夹具。夹具只访问本机确定性模型，并在全新的临时状态目录创建测试项目，生成一次性访问令牌并保存到权限为 600 的 `connection.json`。

```sh
fixture="$(mktemp -d /tmp/codex-agent-e2e.XXXXXX)/run"
python3 Tests/run_hosted_fixture.py /tmp/codex-ios-server-build/codex-cpp "$fixture"
```

上面实际启动 `codex-cpp serve --state-dir "$fixture/state" --host 127.0.0.1 --port 18762 --origin http://127.0.0.1:18762`。真实服务器测试与模拟客户端故障注入分开执行。每次完整复跑需使用新的 fixture 状态。

```sh
bash Scripts/run-remote-checks.sh
bash Scripts/run-remote-checks.sh hosted "$fixture/connection.json"
python3 Scripts/check-hosted-run.py "$fixture/state" swift-e2e

# 从原生客户端创建工作区并验证服务、模型和权限
swiftc -DDEBUG App/Remote/{TeamAPI,TeamStorage,RemoteAgentModel}.swift Tests/WorkspaceChecks.swift \
  -o /tmp/codex-ios-workspace-checks
/tmp/codex-ios-workspace-checks "$fixture/connection.json"

# 模拟器运行实际远程 UI，也可在 Xcode 中运行 CodexRemoteUITests
(umask 077; cp "$fixture/connection.json" /tmp/codex-ios-simulator-connection.json)
xcodebuild -project CodexPrototype.xcodeproj -scheme CodexPrototype \
  -destination 'platform=iOS Simulator,id=<iPad Simulator UUID>' \
  -parallel-testing-enabled NO -only-testing:CodexPrototypeUITests/CodexRemoteUITests test
python3 Scripts/check-hosted-run.py "$fixture/state" sim-ui

# 离线验收
bash Scripts/run-simulator.sh '<iPad Simulator UUID>'
```

真机测试时，把 fixture 的监听地址改成 Mac 当前的局域网 IPv4 地址，例如在原命令后加 `--listen "$(ipconfig getifaddr en0)" --port 18764`。这次使用 `http://192.168.9.109:18764`。保持 iPad 与 Mac 在同一局域网，并允许 Debug App 的局域网权限。通过 USB 用 Xcode Run，或用现有证书签名后运行 `ios-deploy --no-wifi --id '<iPad USB UDID>' --bundle '<signed CodexPrototype.app>'` 安装。

用临时账号打开 `ipad-demo`。发送 `Create a note`，等待工具审批出现，切后台再回来，检查仍是同一个任务，再批准。随后发送 `DENY` 并拒绝一次，再发送 `STOP` 并停止。服务器证据可用 `python3 Scripts/check-hosted-run.py "$fixture/state" ipad-demo` 核对。为离线回归关闭 Wi-Fi 和蜂窝数据，再从「离线实验台」运行并用 `Scripts/fetch-ipad-log.sh` 取回新的日志。

测试服务及凭据仅供联调。结束时终止对应启动进程。不要将临时状态和凭据提交到 Git。

## 2026-11-28 本机验收

| 环境 | 已验证 |
|---|---|
| Apple Silicon Mac，受控协议服务 | 登录失败，协议版本拒绝且未发送凭据，不受信任的 TLS 证书被系统拒绝，慢项目响应与快速会话切换，草稿隔离，响应丢失后重启并用同一 ID 重试，审批和停止。见 [客户端回归](Logs/remote-checks.log)。 |
| Mac，实际 Codex.cpp 服务 | 现有协议与团队测试通过，新增运行中和排队停止、过期任务及错误会话审批回归通过。实际 Agent 通过可控模型运行，审计和工作目录证实批准、拒绝和停止。见 [协议回归](Logs/remote-server-protocol-test.log)、[服务端回归](Logs/remote-server-native-test.log)、[Swift 联调](Logs/remote-protocol-hosted.log) 和 [工作目录证据](Logs/remote-hosted-evidence.txt)。 |
| iPad Pro 13-inch (M5) 模拟器，iPadOS 26.4 | 连接实际 Codex.cpp，发送，进入后台后恢复同一条待审批任务，批准、拒绝、按 job 停止。服务端审计核对三次有效提交。新 App 的实验台全套回归和取消后重建 UI 测试通过。见 [远程 UI](Logs/remote-simulator-ui.log)、[服务端审计](Logs/remote-simulator-server-evidence.txt)、[实验台](Logs/remote-offline-simulator-acceptance.txt) 和 [实验台按钮](Logs/remote-offline-simulator-ui.log)。 |
| iOS arm64 设备目标 | Debug 签名验证通过，Release 通过编译且产物没有 ATS 例外。见 [设备检查](Logs/remote-device-artifact.txt)。 |
| iPad Air 5 真机 | 等待 USB 重连。已配对设备能被列出，但 CoreDevice 开发隧道报 code 4，MobileDevice 搜索超时，USB 总线没有枚举到 iPad。本轮更新后的远程流程和断网实验台仍需在真机上重跑。见 [CoreDevice](Logs/remote-ipad-install.log) 和 [MobileDevice](Logs/remote-ipad-mobiledevice.log)。 |

工作区新增功能的实测记录见 [新建项目与配置](Logs/workspace-settings-checks.txt) 和 [模拟器界面与设备构建](Logs/workspace-app-verification.txt)。

### ChatGPT device sign-in and workspace tools

Connect with a team account first. In a personal workspace, or the shared
workspace you own, open **Model & permissions → 登录 ChatGPT**. The server
must advertise `login.job.v1`. Open the fixed OpenAI verification page and
enter the displayed code. Close and reopen this screen to resume monitoring an
active login. **取消登录** stops the matching server job. After successful
authorization, **使用 Codex 模型** selects Codex for this workspace. The
server keeps the account credentials in its workspace-specific auth directory.

The composer menu opens file browsing, the server diff and read-only tool
output. Tool output can be selected by call in the current conversation. The
**Plugins** entry reads the workspace's server catalog. It stores a removable
selection with the draft and sends `requested_plugin` with the task. This
requires `plugin.selection.v1`. Typed mentions remain message text. The
server validates explicit selections and binds them to the request ID.
After completion the app reports a recorded native tool result, including
a nonzero exit code, or that no tool call was recorded for the selected plugin. The internal Wasm lab is available in debug launches with `--offline-lab`.

For the device-code and plugin UI smoke test, start
`python3 Tests/fixture_server.py --port 18873`, then run the
`CodexPrototype` scheme on an iPhone simulator with
`-only-testing:CodexPrototypeUITests/CodexRemoteUITests/testDeviceLoginCancellationAndPluginDraft`.
The fixture does not contact OpenAI.

The hosted regression uses the built server and its development demo module.
From the server repository, run
`python3 tests/hosted_plugin_selection.py <build>/codex-cpp <build>/plugin-demo/plugin.json`.
It uses a disposable server state and an offline fixture model.

### Proposed first authoring flow

Start with the existing local Wasm lab and a read-only byte-counting plugin.
A template should declare one tool, its input and output, and a single selected
file permission. Build and run it against fixtures before review, including
denial, one-time approval, cancellation and recovery. Show the declared
permissions and artifact SHA-256 before enabling the exact tested artifact.
Keep editing and testing independent of enabling. For native server plugins,
reuse the existing Creator scaffold, sandboxed build and test, then leave
activation to the server administrator using the reviewed fingerprint.

The iOS settings follow the Web settings categories. The native **对话辅助**
and **工作区模型与上下文** pages read and write the current remote workspace's
`preferences` and `preferences_save` RPCs. Side chat and automatic suggestions
are presented in the server's Web conversation. Server providers, team settings
and service inspection open the corresponding pages on the connected server.
**插件管理** has a single entry in app settings for local plugin source and
server plugin services.
