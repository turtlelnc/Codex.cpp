import SwiftUI
import UIKit
import os

#if DEBUG
@MainActor
final class BuildModel: ObservableObject {
    @Published private(set) var stage = "就绪"
    @Published private(set) var lines: [String] = []
    @Published private(set) var running = false
    @Published private(set) var cancelling = false

    private let worker = DispatchQueue(label: "codex.offline-build", qos: .userInitiated)
    private let logger = Logger(subsystem: "local.codex.iosprototype", category: "acceptance")
    private var bridge: CoreBridge?

    func start() {
        guard !running, let resources = Bundle.main.resourceURL else { return }
        let inputs = resources.appendingPathComponent("WasmInputs", isDirectory: true)
        let session = CoreBridge()
        bridge = session
        running = true
        cancelling = false
        stage = "准备"
        let model = ProcessInfo.processInfo.environment["SIMULATOR_MODEL_IDENTIFIER"] ?? hardwareModel()
        lines = [
            "run=\(UUID()) date=\(ISO8601DateFormatter().string(from: Date()))",
            "model=\(model) os=\(ProcessInfo.processInfo.operatingSystemVersionString) pid=\(ProcessInfo.processInfo.processIdentifier)",
            "timing=steady_clock peak_rss=getrusage(RUSAGE_SELF).ru_maxrss bytes (process lifetime)"
        ]

        worker.async {
            let outcome = session.run(resources: inputs) { label, line in
                DispatchQueue.main.async {
                    if !label.isEmpty && !self.cancelling { self.stage = label }
                    if !line.isEmpty { self.lines.append(line) }
                }
            }
            DispatchQueue.main.async {
                self.finish(outcome)
            }
        }
    }

    func cancel() {
        guard let bridge, !cancelling else { return }
        cancelling = true
        stage = "正在取消，等待执行线程退出"
        lines.append("user_cancel_requested")
        bridge.requestCancel()
    }

    private func finish(_ outcome: String) {
        lines.append("RESULT: \(outcome)")
        do {
            let directory = try FileManager.default.url(for: .documentDirectory, in: .userDomainMask,
                                                         appropriateFor: nil, create: true)
            let transcript = lines.joined(separator: "\n") + "\n"
            try transcript.write(to: directory.appendingPathComponent("last-run.txt"),
                                 atomically: true, encoding: .utf8)
            try transcript.write(to: directory.appendingPathComponent("run-\(UUID()).txt"),
                                 atomically: true, encoding: .utf8)
        } catch {
            lines.append("日志保存失败：\(error.localizedDescription)")
        }
        logger.info("RESULT: \(outcome, privacy: .public)")
        bridge = nil
        running = false
        cancelling = false
        stage = outcome
    }

    private func hardwareModel() -> String {
        var info = utsname()
        uname(&info)
        return withUnsafeBytes(of: &info.machine) {
            String(decoding: $0.prefix(while: { $0 != 0 }), as: UTF8.self)
        }
    }
}

struct OfflineLabView: View {
    @StateObject private var model = BuildModel()
    @State private var autoStarted = false

    var body: some View {
        NavigationStack {
            VStack(alignment: .leading, spacing: 16) {
                HStack {
                    Button("构建并测试", action: model.start)
                        .buttonStyle(.borderedProminent)
                        .disabled(model.running)
                    Button("取消", action: model.cancel)
                        .buttonStyle(.bordered)
                        .disabled(!model.running || model.cancelling)
                }
                HStack {
                    if model.running { ProgressView() }
                    Text(model.stage).font(.headline)
                        .accessibilityIdentifier("build-stage")
                }
                ScrollView {
                    Text(model.lines.joined(separator: "\n"))
                        .font(.system(.footnote, design: .monospaced))
                        .textSelection(.enabled)
                        .frame(maxWidth: .infinity, alignment: .leading)
                        .accessibilityIdentifier("build-log")
                }
            }
            .padding()
            .navigationTitle("离线实验台")
            .toolbar {
                ToolbarItem(placement: .primaryAction) {
                    NavigationLink("制作插件") { PluginWorkshopView() }
                        .disabled(model.running)
                        .accessibilityIdentifier("open-plugin-workshop")
                }
            }
        }
        .task {
            if ProcessInfo.processInfo.arguments.contains("--run-acceptance"), !autoStarted {
                autoStarted = true
                model.start()
            }
        }
    }
}


#endif

@main
struct CodexPrototypeApp: App {
    private static let noticeKey = "hasAcknowledgedIndependentProjectNotice"
    @AppStorage(CodexPrototypeApp.noticeKey) private var acknowledgedNotice = false

    init() {
        #if DEBUG
        if ProcessInfo.processInfo.arguments.contains("--reset-project-notice") {
            UserDefaults.standard.removeObject(forKey: Self.noticeKey)
        }
        #endif
    }

    #if DEBUG
    private var localFixtureFolder: URL? {
        guard ProcessInfo.processInfo.arguments.contains("--test-local-agent"),
              let raw = ProcessInfo.processInfo.environment["CODEX_LOCAL_TEST_ID"],
              let id = UUID(uuidString: raw) else { return nil }
        let folder = FileManager.default.temporaryDirectory.appendingPathComponent(id.uuidString, isDirectory: true)
        do {
            try FileManager.default.createDirectory(at: folder, withIntermediateDirectories: true)
            return folder
        } catch { return nil }
    }
    private func configureSharedAgentFixture(folder: URL, defaults: UserDefaults) {
        guard ProcessInfo.processInfo.arguments.contains("--test-shared-agent") else { return }
        let testModel = ProcessInfo.processInfo.arguments.contains("--test-deepseek-tool-turn")
            ? "deepseek-flash" : "fixture-chat"
        let provider = LocalProviderRecord(id: "shared-fixture", name: "Fixture",
                                           base: "http://127.0.0.1:18882", models: [testModel])
        try? LocalProviderStore.save(LocalProviderRegistry(providers: [provider], active: provider.id), defaults)
        defaults.set(testModel, forKey: "localModelID")
        if ProcessInfo.processInfo.arguments.contains("--test-render-view"),
           let resource = Bundle.main.url(forResource: "file-statistics", withExtension: "json"),
           let data = try? Data(contentsOf: resource), (try? InterfacePlugin.decode(data)) != nil {
            defaults.set(data, forKey: InterfacePlugin.storageKey)
        }
        if ProcessInfo.processInfo.arguments.contains("--test-plugin-proposal"),
           let bundle = Bundle.main.url(forResource: "wasm-file-statistics", withExtension: "zip") {
            try? FileManager.default.copyItem(at: bundle, to: folder.appending(path: "plugin.zip"))
            if let bytes = try? Data(contentsOf: bundle),
               let manifest = (try? PluginSourceZIP.contents(in: bytes))?.interface {
                try? manifest.write(to: folder.appending(path: "interface.json"))
            }
        }
        try? Data("Shared read fixture.".utf8).write(to: folder.appending(path: "sample.txt"), options: .atomic)
    }
    #endif

    var body: some Scene {
        WindowGroup { launchView.preferredColorScheme(.light) }
    }

    #if DEBUG
    private var interfaceTestManifest: Data? {
        if let fixture = ProcessInfo.processInfo.environment["CODEX_TEST_INTERFACE_MANIFEST"] {
            return Data(fixture.utf8)
        }
        guard let resource = Bundle.main.url(forResource: "file-statistics", withExtension: "json") else { return nil }
        return try? Data(contentsOf: resource)
    }

    @State private var mathFixtureDraft = ""
    #endif

    @ViewBuilder private var launchView: some View {
        #if DEBUG
        if ProcessInfo.processInfo.arguments.contains("--test-wasm-interface-package"),
           let resource = Bundle.main.url(forResource: "wasm-file-statistics", withExtension: "zip"),
           let bytes = try? Data(contentsOf: resource), let entries = try? PluginSourceZIP.contents(in: bytes),
           let manifest = entries.interface, let wasm = entries.wasm,
           let plugin = try? InterfacePlugin.decode(manifest),
           let defaults = UserDefaults(suiteName: "codex.wasm-interface-test." + UUID().uuidString) {
            let file = FileManager.default.temporaryDirectory.appending(path: "wasm-interface-sample.txt")
            let _ = try? Data("A\nB".utf8).write(to: file)
            NavigationStack {
                PluginSettingsView(createWithModel: {},
                                   previewPackage: InterfacePackage(manifest: manifest, plugin: plugin, wasm: wasm),
                                   previewFile: file)
            }.defaultAppStorage(defaults)
        } else if ProcessInfo.processInfo.arguments.contains("--test-plugin-files-slot"),
           let id = ProcessInfo.processInfo.environment["CODEX_LOCAL_TEST_ID"],
           let defaults = UserDefaults(suiteName: "codex.plugin-slot-test." + id),
           let resource = Bundle.main.url(forResource: "file-statistics", withExtension: "json"),
           let manifest = try? Data(contentsOf: resource) {
            let _ = defaults.set(manifest, forKey: InterfacePlugin.storageKey)
            let _ = defaults.set(InterfacePlugin.fingerprint(manifest), forKey: InterfacePlugin.filesOverrideKey)
            RemoteAgentView().defaultAppStorage(defaults).environment(\.localDefaults, defaults)
        } else if ProcessInfo.processInfo.arguments.contains("--test-interface-plugin"),
           let data = interfaceTestManifest,
           let plugin = try? InterfacePlugin.decode(data) {
            let file = FileManager.default.temporaryDirectory.appending(path: "interface-plugin-sample.txt")
            let _ = try? Data("A\nB".utf8).write(to: file)
            NavigationStack { InterfacePluginView(plugin: plugin, initialFile: file) }
        } else if ProcessInfo.processInfo.arguments.contains("--test-chat-math") {
            GeometryReader { viewport in
                ScrollView {
                    VStack(alignment: .leading, spacing: 20) {
                        ChatMessage(text: "显示数学公式", user: true, viewport: viewport.size.width)
                        ConversationToolRow(id: "layout-tool", title: "run_program", summary: "Exit 0", details: "Math output")
                        ChatMessage(text: #"""
                        ## Math layout

                        This longer paragraph includes inline math $E = mc^2$ and uses the available conversation width for its text.

                        $$
                        \int_0^1 x^2\,dx = \frac{1}{3}
                        $$

                        \(a^2+b^2=c^2\)

                        \[ \sqrt{2} \]

                        | Input | Output |
                        | --- | --- |
                        | 1 | 2 |

                        ```cpp
                        int main() {
                            return 0;
                        }
                        ```
                        """#, user: false, viewport: viewport.size.width)
                    }.padding(24)
                }
            }
            .safeAreaInset(edge: .bottom) {
                TextField("Paste copied code", text: $mathFixtureDraft, axis: .vertical)
                    .accessibilityIdentifier("math-copy-draft")
                    .padding()
                    .background(WorkspaceDesign.card)
            }
            .background(WorkspaceDesign.paper)
        } else if let folder = localFixtureFolder {
            let suite = UserDefaults(suiteName: "codex.local-test." + folder.lastPathComponent) ?? .standard
            let _ = configureSharedAgentFixture(folder: folder, defaults: suite)
            LocalAgentView(folder: folder)
                .defaultAppStorage(suite)
                .environment(\.localDefaults, suite)
        } else if ProcessInfo.processInfo.arguments.contains("--run-acceptance") ||
                    ProcessInfo.processInfo.arguments.contains("--offline-lab") {
            OfflineLabView()
        } else {
            normalLaunch
        }
        #else
        normalLaunch
        #endif
    }

    @ViewBuilder private var normalLaunch: some View {
        if acknowledgedNotice {
            RemoteAgentView()
        } else {
            VStack(alignment: .leading, spacing: 18) {
                Text("About Codex.cpp")
                    .font(WorkspaceDesign.heading(28))
                    .accessibilityAddTraits(.isHeader)
                Text("Codex.cpp is an independent project. It is not affiliated with, sponsored by, or endorsed by Anthropic or OpenAI.")
                    .font(.body)
                    .fixedSize(horizontal: false, vertical: true)
                Button("Continue") { acknowledgedNotice = true }
                    .buttonStyle(WorkspaceActionStyle(prominent: true))
                    .accessibilityIdentifier("acknowledge-project-notice")
            }
            .padding(24)
            .frame(maxWidth: 460)
            .frame(maxWidth: .infinity, maxHeight: .infinity)
            .background(WorkspaceDesign.paper.ignoresSafeArea())
            .foregroundStyle(WorkspaceDesign.ink)
        }
    }
}
