# Codex for iOS

远程 Agent 的连接方式、协议、签名和验收见 [远程首版说明](REMOTE.md)。下方保留离线实验台及原型的复跑记录。

在 iPadOS App 内使用 patched wasm3 解释 LLVM Wasm，编译 C++、链接 Wasm 插件，然后用独立的解释器实例测试一次性授权。工程使用系统 SwiftUI 控件，最低部署目标 iPadOS 17。完整依赖已经在目录内，来源与摘要见 [DEPENDENCIES.md](DEPENDENCIES.md)。

## 构建与复跑

打开 `CodexPrototype.xcodeproj`，使用共享 Scheme **CodexPrototype**。已经生成工程。修改文件结构后可用 `xcodegen generate` 重新生成。

```sh
(cd Baseline && shasum -a 256 -c LLVM_WASM.sha256)
xcodebuild -project CodexPrototype.xcodeproj -scheme CodexPrototype \
  -destination 'generic/platform=iOS' CODE_SIGNING_ALLOWED=NO build

# 本机 Core 回归
(cd Baseline && bash scripts/run-core-tests.sh)

# 模拟器，先用 xcrun simctl list devices available 查 iPad UUID
bash Scripts/run-simulator.sh '<iPad Simulator UUID>'

# 模拟器按钮测试，也可在 Xcode 对共享 Scheme 执行 Test
xcodebuild -project CodexPrototype.xcodeproj -scheme CodexPrototype \
  -destination 'platform=iOS Simulator,id=<iPad Simulator UUID>' \
  -parallel-testing-enabled NO test
```

真机使用 Xcode → Settings → Accounts 登录 Apple Account。在 App target 的 Signing & Capabilities 选择 Team，启用 Automatically manage signing。若 bundle ID 与现有注册冲突，换一个可用的 ID。用数据线连接并解锁 iPad，按设备提示信任 Mac。若 Xcode 提示启用 Developer Mode，在 iPad 的 Settings → Privacy & Security → Developer Mode 启用并按设备提示重启确认。选择 iPad 后运行 Scheme，确认 App 已安装。若设备已列出但开发隧道失败，在 Window → Devices and Simulators 查看设备准备错误。

安装完成后，打开飞行模式并确认 Wi-Fi 和蜂窝数据均关闭。可以从 iPad 主屏幕启动 App。点「构建并测试」运行所有验收用例。在另一次运行中点「取消」，等状态变成 `CANCELLED`，再点「构建并测试」验证同一个 App 进程可以恢复。

日志保存到 App 的 Documents，Files App 中可以取回。每次运行都有独立文件和 `last-run.txt`，含 PID 和运行 ID。连接可用时也可以执行：

```sh
xcrun devicectl device copy from --device '<iPad ID>' \
  --domain-type appDataContainer --domain-identifier local.codex.iosprototype \
  --source Documents/last-run.txt --destination Logs/ipad-acceptance.txt
python3 Scripts/check-transcript.py Logs/ipad-acceptance.txt

# 若 CoreDevice 开发隧道不可用，用 USB 和 ios-deploy 导出并校验
bash Scripts/fetch-ipad-log.sh '<iPad USB UDID>'
```

## 测试行为与测量

- 每次构建在沙箱内新建目录，Clang 和 LLD 共用一个 WASI preopen。每次只放入选定源码、ABI 头和该次生成的输出，退出时由后台线程清理。
- 测试插件各自实例化，只挂载 Core 的内存读取接口。用例验证默认拒绝 `reads=0`，然后一次性授权、5 字节输入返回 `5`。故障夹具替换该次构建的 `plugin_status.cpp`，确认 `expected 5, got 4`，再用原源码重建并测试。每次记录产物 SHA-256。
- 排队取消用 Core 测试钩子确保另一个编译持有锁，确认等待方在锁释放前退出且未加载模块。编译和无宿主调用的 Wasm 死循环使用专用取消测试，要求 Core 返回 `cancel`、`entered=true` 且指令数大于零。最后在同一次运行重建并再次验证能力授权。
- 用户取消由 SwiftUI 调用桥接对象的 `CancelToken`。Core 只向解释器发出取消请求，后台线程负责退出与清理。模块解析、加载、WASI 初始化和入口查找可能延迟取消。解释器进入阻塞宿主 I/O 时，要等调用返回后才能观察取消。
- Core 用 `steady_clock` 测量 `load_ms`、`exec_ms`、`elapsed_ms` 和 `cancel_latency_ms`。Clang、LLD 和插件测试分别记录。峰值内存来自 Darwin 的 `getrusage(RUSAGE_SELF).ru_maxrss`，单位字节，是进程累计峰值。日志中的型号和 OS 来自运行环境。自动用例与模拟器脚本均无下载步骤。飞行模式需要在真机上单独确认。

## 本机验证记录

2026-11-28，Apple Silicon Mac，Xcode 26.4。设备目标、模拟器和真机的证据如下。

| 环境 | 实测 |
|---|---|
| macOS arm64 | 后端回归 17/17 通过。见 [Core 报告](Logs/macos-core-report.json)。 |
| iOS 设备目标 | arm64 构建成功，`vtool` 确认平台为 iOS，App 包中 LLVM 资源 SHA-256 匹配。见 [构建](Logs/device-build.log) 和 [产物检查](Logs/device-artifact-check.txt)。 |
| iPad Pro 13-inch (M5) 模拟器，iPadOS 26.4 | App 内完整验收通过。XCUITest 点击「构建并测试」和「取消」，等待退出后，从同一 PID 再次运行通过。见 [验收](Logs/simulator-acceptance.txt)、[UI 测试](Logs/simulator-ui-summary.json)、[取消](Logs/simulator-ui-cancel.txt) 和 [恢复](Logs/simulator-ui-recovery.txt)。 |
| iPad Air 5 (Cellular)，iPad13,17，iPadOS 27.3 | 使用已包含该 iPad 的开发描述文件签名。CoreDevice 开发隧道失败后，通过 `ios-deploy --no-wifi` 用 USB 安装成功。用户确认运行期间蜂窝数据和无线局域网均关闭。App 内完整验收通过，日志经 USB 取回。见 [签名构建](Logs/device-signed-build-current.log)、[USB 安装](Logs/ipad-usb-install.log) 和 [真机原始日志](Logs/ipad-acceptance.txt)。 |

模拟器首次构建各阶段的测量值如下。完整测试用时 13.04 秒，进程峰值 RSS 为 314,621,952 字节（300.0 MiB）。

| 首轮阶段 | 加载 ms | 执行 ms | 该步结束时的累计峰值 RSS |
|---|---:|---:|---:|
| Wasm Clang | 61.065 | 1931.888 | 295,419,904 B |
| Wasm LLD | 56.418 | 65.466 | 310,329,344 B |
| 插件一次性授权 | 0.103 | 0.010 | 310,329,344 B |

故障产物 SHA-256 为 `ec6d5c53e784a1b59bfeb8bf6efbbc2a4ebe7732ea50cfa5f4f3799d7d2acb56`。恢复产物与首次构建、取消后重建相同，SHA-256 为 `8aa2530c3aabd8b37409b858f97cf47a6802202eb6eb531bc53128e30aa3be93`。

真机运行 PID 367。整套测试 16.346 秒，峰值 RSS 为 254,345,216 字节（242.6 MiB）。

| 真机首轮阶段 | 加载 ms | 执行 ms | 该步结束时的累计峰值 RSS |
|---|---:|---:|---:|
| Wasm Clang | 76.386 | 2899.395 | 244,072,448 B |
| Wasm LLD | 77.804 | 100.847 | 246,038,528 B |
| 插件一次性授权 | 0.043 | 0.009 | 246,038,528 B |

排队取消的 `entered=false`、加载耗时与指令数均为零。进入解释器后的 Clang 与死循环分别在 1,561,943 和 8,722,865 条指令后返回 `cancel`。随后在同一 PID 重建并通过授权测试，故障与恢复产物 SHA-256 均与模拟器一致。

用户现场确认验收期间蜂窝数据与无线局域网均关闭。上述耗时、取消阶段和结果均来自随后经 USB 导出的 App 日志。

### 离线制作字节计数插件

在 Debug 构建中以 `--offline-lab` 启动，再打开「制作插件」运行内部测试。
实验台用包内 Wasm Clang 和 LLD 构建，先验默认拒绝，再对 0、5、64 字节输入验一次性授权。
取消回归用固定夹具检查排队、解释器内 Clang 和死循环插件，随后在同一进程重建编辑后的源码并比较产物。

审阅文件读取权限及 SHA-256 后，点「启用此产物」。App 本地保存源码和这份字节完全一致的
Wasm，重启时校验两者指纹。编辑源码会使现有启用失效。启用后可以选取设备本地的文件，最多
64 字节。每次运行均需确认「允许一次」，Core 只收到选定文件的内存字节。也可以用包内
5 字节文件试跑。当前制作页保存一份本地草稿。

使用 `CodexPrototype` Scheme。模拟器测试可按以下方式执行。

```sh
xcodebuild -project CodexPrototype.xcodeproj -scheme CodexPrototype \
  -destination 'platform=iOS Simulator,id=<SIMULATOR_UUID>' \
  -parallel-testing-enabled NO \
  -only-testing:CodexPrototypeUITests/CodexPrototypeUITests test
```

真机手动验收可关闭 Wi-Fi 和蜂窝数据后从同一入口复跑，并在「文件」中选用已经保存在本机的文件。
模块加载和阻塞宿主 I/O 仍属于 Core 现有的取消限制。

### 在 iPad 本地运行 Agent

在工作区首页点 **Open a folder**，选择「在我的 iPad 上」里的目录；现在会直接进入该目录的
Agent 对话。右上角齿轮打开 **设置 → 模型服务**。这里内置 **Codex** 服务，可用 ChatGPT
订阅通过设备码登录；自定义服务点 **添加模型服务**，填写名称、API 根地址（例如
`https://api.deepseek.com` 或 `https://api.openai.com/v1`）、模型 ID 和 API Key。
可添加多个模型服务并用「使用」切换；**Model** 按钮只负责从当前模型服务中选择模型。
自定义服务使用 Chat Completions 兼容接口，Codex 使用 ChatGPT Responses 后端。
API Key 和登录令牌按服务保存在该设备的 Keychain。App 直接请求模型，不需要 Codex.cpp
团队服务。发给模型的内容包括任务和获得你批准的工具输出。

可以让 Agent 创建、读取或编辑 UTF-8 源码，列出目录，然后编译并运行 C++17。工作区写入模式会显示工具参数并要求授权。只读模式拒绝写入。
本机会话经确认可开启 Full Access，所选工作区内的工具无需逐项授权，iPadOS 文件权限继续生效。编译只暂存本次列出的源码和头文件。生成的 WASI 程序在 iPad 的
WebKit 中运行，工作目录独立于用户选定的目录。停止会取消模型请求和运行中的程序，
已经批准并完成的文件修改会保留。编译产物在当前 Agent 界面会话内有效。

该构建需要 iOS/iPadOS 18。准备已经下载的工具链后，使用 `CodexPrototype` Scheme。

```sh
mkdir -p LocalToolchain
cp -R ../AgentRuntime/AgentRuntime/AgentAssets/toolchain/llvm-box.wasm LocalToolchain/
cp -R ../AgentRuntime/AgentRuntime/AgentAssets/toolchain/sysroot LocalToolchain/
shasum -a 256 LocalToolchain/llvm-box.wasm
```

期望工具链 SHA-256 为 `e7114f7aeb9d2a0ce10b66bf59dafb248771f40591b3f80225299632bdc15426`。
工具链为本地开发依赖。该现成二进制的再分发许可尚未查清，来源和许可见相邻
`AgentRuntime/NOTICES.md`。本仓库中的 WasmWebViewRuntime 保留原许可文件。

测试时先运行 `python3 Tests/local_model_fixture.py`，再在 iPad 模拟器执行
`CodexPrototypeUITests/CodexLocalAgentUITests/testLocalAgentEditsBuildsAndRuns`。
夹具仅替代模型响应，SwiftUI 审批、文件 I/O、Clang、LLD 和 WASI 执行均使用实际实现。

### 设置与插件源码

首页和会话中的齿轮进入设置。连接团队服务后，「服务器设置 → 打开 Web 设置」
使用该服务器实际提供的设置页面和当前会话的权限。本机设置管理模型提供商和
每轮 Agent 步数。工具调用直接在对话行展开。

「插件管理」可打开一个包含单个 UTF-8 `.cpp`、`.cc` 或 `.cxx` 的 ZIP，
并预览或导出源码。选择「使用模型制作」会打开本机 Agent，在首页可见的「Default workspace」中预填可编辑的提示词。默认工作区在设备本地，已有「Codex Plugin Drafts」目录会沿用。
