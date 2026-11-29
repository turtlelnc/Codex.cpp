#if DEBUG
import CryptoKit
import SwiftUI
import UniformTypeIdentifiers

private struct TestedPlugin: Codable {
    let sourceHash: String
    let artifactHash: String
    let artifact: Data

    func matches(_ source: String) -> Bool {
        sourceHash == pluginHash(Data(source.utf8)) && artifactHash == pluginHash(artifact)
    }
}

private func pluginHash(_ bytes: Data) -> String {
    SHA256.hash(data: bytes).map { String(format: "%02x", $0) }.joined()
}

private struct PluginDraft: Codable {
    var source = ""
    var created = false
    var enabled: TestedPlugin?
}

@MainActor
private final class PluginWorkshopModel: ObservableObject {
    @Published private(set) var draft = PluginDraft()
    @Published private(set) var tested: TestedPlugin?
    @Published private(set) var stage = ""
    @Published private(set) var log: [String] = []
    @Published private(set) var running = false
    @Published private(set) var cancelling = false
    @Published private(set) var runningArtifact = false
    @Published private(set) var runResult = ""

    private let worker = DispatchQueue(label: "codex.plugin-workshop", qos: .userInitiated)
    private var bridge: CoreBridge?
    private let resources = Bundle.main.resourceURL?.appendingPathComponent("WasmInputs", isDirectory: true)

    init() {
        do {
            let url = try storageURL()
            if FileManager.default.fileExists(atPath: url.path) {
                draft = try JSONDecoder().decode(PluginDraft.self, from: Data(contentsOf: url))
            }
        } catch { stage = error.localizedDescription }
    }

    var enabled: TestedPlugin? {
        guard let receipt = draft.enabled, receipt.matches(draft.source) else { return nil }
        return receipt
    }

    func create() {
        guard !draft.created, let resources else { return }
        do {
            let url = resources.appendingPathComponent("byte_counter.cpp")
            edit(try String(contentsOf: url, encoding: .utf8))
        } catch { stage = error.localizedDescription }
    }

    func edit(_ source: String) {
        guard !running, source != draft.source else { return }
        guard source.utf8.count <= 65536 else { stage = "源码不能超过 64 KiB"; return }
        if save(PluginDraft(source: source, created: true)) {
            tested = nil
            log = []
            runResult = ""
            stage = "源码待测试"
        }
    }

    func test() {
        guard !running, !draft.source.isEmpty, let resources else { return }
        if draft.enabled != nil && !save(PluginDraft(source: draft.source, created: true)) { return }
        let source = draft.source
        tested = nil
        log = []
        stage = "准备构建"
        let session = begin()
        worker.async {
            let bytes = session.test(source: source, resources: resources) { stage, line in
                DispatchQueue.main.async {
                    if !stage.isEmpty && !self.cancelling { self.stage = stage }
                    if !line.isEmpty { self.log.append(line) }
                }
            }
            DispatchQueue.main.async {
                if self.cancelling { self.stage = "已取消" }
                else if let bytes {
                    self.tested = TestedPlugin(sourceHash: pluginHash(Data(source.utf8)),
                                               artifactHash: pluginHash(bytes), artifact: bytes)
                    self.stage = "测试通过，等待审阅"
                } else { self.stage = "测试失败" }
                self.finish()
            }
        }
    }

    func enable() {
        guard !running, let tested, tested.matches(draft.source) else { return }
        if save(PluginDraft(source: draft.source, created: true, enabled: tested)) { stage = "已启用" }
    }

    func disable() {
        guard !running else { return }
        if save(PluginDraft(source: draft.source, created: true)) { stage = "已停用" }
    }

    func run(file: URL) {
        guard !running, let enabled else { return }
        let session = begin()
        runningArtifact = true
        runResult = "读取选定文件"
        worker.async {
            let message: String
            do {
                let accessed = file.startAccessingSecurityScopedResource()
                defer { if accessed { file.stopAccessingSecurityScopedResource() } }
                guard try file.resourceValues(forKeys: [.isRegularFileKey]).isRegularFile == true else {
                    throw CocoaError(.fileReadUnsupportedScheme)
                }
                let handle = try FileHandle(forReadingFrom: file)
                defer { try? handle.close() }
                var input = Data()
                while input.count < 65 {
                    guard let bytes = try handle.read(upToCount: 65 - input.count), !bytes.isEmpty else { break }
                    input.append(bytes)
                }
                message = input.count > 64 ? "文件不能超过 64 字节" : session.run(artifact: enabled.artifact, input: input)
            } catch { message = error.localizedDescription }
            DispatchQueue.main.async {
                self.runResult = self.cancelling ? "已取消" : message
                self.finish()
            }
        }
    }

    func cancel() {
        guard let bridge, !cancelling else { return }
        cancelling = true
        if runningArtifact { runResult = "等待取消完成" }
        else { stage = "等待取消完成" }
        bridge.requestCancel()
    }

    func report(_ error: Error) { runResult = error.localizedDescription }

    private func begin() -> CoreBridge {
        let session = CoreBridge()
        bridge = session
        running = true
        return session
    }

    private func finish() {
        bridge = nil
        running = false
        runningArtifact = false
        cancelling = false
    }

    private func storageURL() throws -> URL {
        let directory = try FileManager.default.url(for: .applicationSupportDirectory, in: .userDomainMask,
                                                     appropriateFor: nil, create: true)
        #if DEBUG
        if let raw = ProcessInfo.processInfo.environment["CODEX_WORKSHOP_TEST_ID"],
           let id = UUID(uuidString: raw) {
            return directory.appendingPathComponent("ByteCounterPlugin-\(id).json")
        }
        #endif
        return directory.appendingPathComponent("ByteCounterPlugin.json")
    }

    private func save(_ value: PluginDraft) -> Bool {
        do {
            let url = try storageURL()
            try JSONEncoder().encode(value).write(to: url, options: [.atomic, .completeFileProtection])
            draft = value
            return true
        } catch {
            stage = error.localizedDescription
            return false
        }
    }
}

struct PluginWorkshopView: View {
    @StateObject private var model = PluginWorkshopModel()
    @State private var importing = false
    @State private var selectedFile: URL?

    var body: some View {
        Form {
            if !model.draft.created {
                Button("创建字节计数模板", action: model.create)
                    .accessibilityIdentifier("create-byte-counter")
            } else {
                Section("C++ 源码") {
                    TextEditor(text: Binding(get: { model.draft.source }, set: model.edit))
                        .font(.system(.footnote, design: .monospaced))
                        .autocorrectionDisabled()
                        .textInputAutocapitalization(.never)
                        .frame(height: 240)
                        .disabled(model.running)
                        .accessibilityIdentifier("plugin-source")
                }
                Section {
                    Button("离线构建并测试", action: model.test)
                        .disabled(model.running || model.draft.source.isEmpty)
                        .accessibilityIdentifier("test-authored-plugin")
                    if model.running && !model.runningArtifact {
                        Button("取消", action: model.cancel).disabled(model.cancelling)
                    }
                    if !model.stage.isEmpty {
                        Text(model.stage).accessibilityIdentifier("plugin-workshop-status")
                    }
                    if !model.log.isEmpty {
                        DisclosureGroup("测试日志") {
                            Text(model.log.joined(separator: "\n"))
                                .font(.system(.caption, design: .monospaced)).textSelection(.enabled)
                        }
                    }
                }
                if let receipt = model.tested ?? model.enabled {
                    Section("审阅产物") {
                        LabeledContent("权限", value: "一次仅读取选定文件，最多 64 字节")
                        VStack(alignment: .leading, spacing: 6) {
                            Text("SHA-256").font(.caption).foregroundStyle(.secondary)
                            Text(receipt.artifactHash).font(.system(.caption, design: .monospaced))
                                .textSelection(.enabled)
                                .accessibilityIdentifier("plugin-artifact-hash")
                        }
                        if model.enabled != nil {
                            Button("选取文件并运行") { importing = true }.disabled(model.running)
                            if let file = Bundle.main.resourceURL?.appendingPathComponent("WasmInputs/five.txt") {
                                Button("运行 5 字节测试文件") { selectedFile = file }.disabled(model.running)
                            }
                            if model.runningArtifact {
                                Button("取消", action: model.cancel).disabled(model.cancelling)
                            }
                            if !model.runResult.isEmpty {
                                Text(model.runResult).accessibilityIdentifier("plugin-run-result")
                            }
                            Button("停用", role: .destructive, action: model.disable).disabled(model.running)
                        } else {
                            Button("启用此产物", action: model.enable).disabled(model.running)
                                .accessibilityIdentifier("enable-authored-plugin")
                        }
                    }
                }
            }
        }
        .navigationTitle("制作插件")
        .navigationBarTitleDisplayMode(.inline)
        .navigationBarBackButtonHidden(model.running)
        .fileImporter(isPresented: $importing, allowedContentTypes: [.data]) { result in
            do { selectedFile = try result.get() }
            catch { model.report(error) }
        }
        .confirmationDialog("允许插件读取一次？", isPresented: Binding(
            get: { selectedFile != nil }, set: { if !$0 { selectedFile = nil } }
        ), titleVisibility: .visible, presenting: selectedFile) { file in
            Button("允许一次") { selectedFile = nil; model.run(file: file) }
        } message: { file in
            Text(file.lastPathComponent)
        }
    }
}
#endif
