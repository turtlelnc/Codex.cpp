import CryptoKit
import SwiftUI
import UniformTypeIdentifiers

struct PluginSettingsView: View {
    var serverServices: ConnectedWebSettings? = nil
    let createWithModel: () -> Void
    private let previewFile: URL?
    @State private var importing = false
    @State private var exporting = false
    @State private var error: String?
    @AppStorage(InterfacePlugin.sourceKey) private var source = ""
    @State private var replacement: InterfacePackage?
    @State private var pending: InterfacePackage?
    @AppStorage(InterfacePlugin.wasmKey) private var enabledWasm = Data()
    @AppStorage(InterfacePlugin.storageKey) private var installedManifest = Data()
    @AppStorage(InterfacePlugin.filesOverrideKey) private var filesOverride = ""
    private var interfacePlugin: InterfacePlugin? { try? InterfacePlugin.decode(installedManifest) }

    init(serverServices: ConnectedWebSettings? = nil, createWithModel: @escaping () -> Void,
         previewPackage: InterfacePackage? = nil, previewFile: URL? = nil) {
        self.serverServices = serverServices
        self.createWithModel = createWithModel
        self.previewFile = previewFile
        _pending = State(initialValue: previewPackage)
    }

    var body: some View {
        Form {
            Section {
                Button("导入插件") { importing = true }
                Button("使用模型制作", action: createWithModel)
                if !source.isEmpty {
                    NavigationLink("查看源码") {
                        ScrollView([.vertical, .horizontal]) {
                            Text(verbatim: source).font(.system(.body, design: .monospaced))
                                .textSelection(.enabled).padding()
                        }
                        .navigationTitle("插件源码")
                        .toolbar { Button("导出源码") { exporting = true } }
                        .fileExporter(isPresented: $exporting, document: PluginSourceDocument(source: source),
                                      contentType: .sourceCode, defaultFilename: "plugin.cpp") { result in
                            if case .failure(let failure) = result { error = failure.localizedDescription }
                        }
                    }
                }
                if let error { Text(error).foregroundStyle(.red) }
            } footer: {
                Text("ZIP 可包含 C++ 源码及界面清单 interface.json。")
            }
            if let pending {
                Section("待试用") {
                    NavigationLink("预览并试用 " + pending.plugin.title) {
                        InterfacePackagePreview(package: pending, initialFile: previewFile) {
                            requestInstall(pending)
                            self.pending = nil
                        }
                    }
                    Button("取消导入") { self.pending = nil }
                }
            }
            if let interfacePlugin {
                Section {
                    NavigationLink(interfacePlugin.title) {
                        InterfacePluginView(plugin: interfacePlugin)
                    }
                    Toggle("替换工作区文件页", isOn: Binding(
                        get: { filesOverride == InterfacePlugin.fingerprint(installedManifest) },
                        set: { filesOverride = $0 ? InterfacePlugin.fingerprint(installedManifest) : "" }
                    ))
                    .accessibilityIdentifier("replace-workspace-files")
                    Button("移除界面插件", role: .destructive) {
                        filesOverride = ""
                        installedManifest = Data()
                        enabledWasm = Data()
                        source = ""
                    }
                } header: {
                    Text("插件界面")
                } footer: {
                    Text("此设置仅影响本机显示。插件只能读取你在面板中选择并授权的文件。")
                }
            }
            if let serverServices {
                Section("服务器") {
                    NavigationLink("插件与服务") { serverServices }
                }
            }
        }
        .navigationTitle("插件")
        .fileImporter(isPresented: $importing, allowedContentTypes: [.zip, .json]) { result in
            do {
                let url = try result.get()
                let scoped = url.startAccessingSecurityScopedResource()
                defer { if scoped { url.stopAccessingSecurityScopedResource() } }
                let workspace = LocalWorkspace(root: url.deletingLastPathComponent())
                if url.pathExtension.lowercased() == "json" {
                    let data = try workspace.read(url, limit: 16_384)
                    guard try InterfacePlugin.decode(data).runtime == nil else {
                        throw ToolError.message("Wasm 插件需要 ZIP 中的 plugin.wasm。")
                    }
                    pending = nil
                    let plugin = try InterfacePlugin.decode(data)
                    requestInstall(InterfacePackage(manifest: data, plugin: plugin, wasm: Data()))
                } else {
                    let data = try workspace.read(url, limit: 2_097_152)
                    let package = try PluginSourceZIP.contents(in: data)
                    let sourceText: String?
                    if let bytes = package.source {
                        guard let text = String(data: bytes, encoding: .utf8), !text.contains("\0") else {
                            throw ToolError.message("插件源码必须是 UTF-8 文本。")
                        }
                        sourceText = text
                    } else {
                        sourceText = nil
                    }
                    if let manifest = package.interface {
                        let plugin = try InterfacePlugin.decode(manifest)
                        if plugin.runtime != nil {
                            guard let wasm = package.wasm, InterfacePlugin.acceptsWasm(wasm) else {
                                throw ToolError.message("此试用版仅接受已验证的文件统计模块。")
                            }
                            pending = InterfacePackage(manifest: manifest, plugin: plugin, wasm: wasm,
                                                       source: sourceText)
                        } else {
                            guard package.wasm == nil else {
                                throw ToolError.message("界面清单缺少 Wasm 运行方式。")
                            }
                            pending = nil
                            requestInstall(InterfacePackage(manifest: manifest, plugin: plugin, wasm: Data(),
                                                            source: sourceText))
                        }
                    } else if package.wasm != nil {
                        throw ToolError.message("Wasm 插件需要界面清单 interface.json。")
                    }
                    if package.interface == nil, let sourceText { source = sourceText }
                }
                error = nil
            } catch { self.error = error.localizedDescription }
        }
        .alert("替换当前界面插件？", isPresented: Binding(
            get: { replacement != nil },
            set: { if !$0 { replacement = nil } }
        ), presenting: replacement) { package in
            Button("替换", role: .destructive) { install(package) }
            Button("取消", role: .cancel) {}
        } message: { package in
            Text("启用 \(package.plugin.title) 后，当前界面插件将被替换。")
        }
    }

    private func requestInstall(_ package: InterfacePackage) {
        if interfacePlugin != nil && installedManifest != package.manifest {
            replacement = package
        } else {
            install(package)
        }
    }

    private func install(_ package: InterfacePackage) {
        if installedManifest != package.manifest { filesOverride = "" }
        enabledWasm = package.wasm
        installedManifest = package.manifest
        source = package.source ?? ""
    }
}

private struct PluginSourceDocument: FileDocument {
    static var readableContentTypes: [UTType] { [.sourceCode] }
    let source: String

    init(source: String) { self.source = source }

    init(configuration: ReadConfiguration) throws {
        guard let bytes = configuration.file.regularFileContents,
              let text = String(data: bytes, encoding: .utf8) else {
            throw CocoaError(.fileReadCorruptFile)
        }
        source = text
    }

    func fileWrapper(configuration: WriteConfiguration) throws -> FileWrapper {
        FileWrapper(regularFileWithContents: Data(source.utf8))
    }
}

struct InterfacePackage {
    let manifest: Data
    let plugin: InterfacePlugin
    let wasm: Data
    var source: String? = nil
}

struct InterfacePackagePreview: View {
    @Environment(\.dismiss) private var dismiss
    let package: InterfacePackage
    var initialFile: URL? = nil
    let enable: () -> Void
    @State private var tested = false

    var body: some View {
        InterfacePluginView(plugin: package.plugin, initialFile: initialFile, previewWasm: package.wasm) { tested = true }
            .toolbar {
                Button("启用插件") { enable(); dismiss() }.disabled(!tested)
            }
    }
}

struct InterfacePlugin: Decodable, Identifiable {
    static let storageKey = "installedInterfacePlugin"
    static let sourceKey = "importedInterfacePluginSource"
    static let wasmKey = "installedInterfacePluginWasm"

    static func acceptsWasm(_ data: Data) -> Bool {
        SHA256.hash(data: data).map { String(format: "%02x", $0) }.joined()
            == "5aafe5bcb8c1c2a0f72761b623f8b5c6ef50a1f44b3e3045bb1730715d4bafaa"
    }
    static let filesOverrideKey = "workspaceFilesInterfacePlugin"

    static func fingerprint(_ manifest: Data) -> String {
        Data(SHA256.hash(data: manifest)).base64EncodedString()
    }


    struct Action: Decodable {
        let id: String
        let label: String
        let operation: String
    }

    struct Row: Decodable, Identifiable {
        enum Metric: String, Decodable { case bytes, lines }
        let metric: Metric
        let label: String
        var id: Metric { metric }
    }

    let format: String
    let runtime: String?
    let id: String
    let title: String
    let action: Action
    let rows: [Row]

    private struct BundleManifest: Decodable {
        struct UI: Decodable {
            let title: String
            let action: Action
            let rows: [Row]
        }
        let api: Int
        let id: String
        let ui: UI
    }

    static func decode(_ data: Data) throws -> Self {
        let decoder = JSONDecoder()
        let plugin: Self
        if let object = try JSONSerialization.jsonObject(with: data) as? [String: Any],
           object["api"] != nil {
            let bundle = try decoder.decode(BundleManifest.self, from: data)
            let unsupported = ["wasm", "libraries", "services", "requires", "runtime", "commands",
                               "actions", "events", "frontend", "mcp", "tools", "web"]
            guard bundle.api == 1, unsupported.allSatisfy({ object[$0] == nil }) else {
                throw ToolError.message("此版本仅支持 API 1 的声明式界面插件。")
            }
            plugin = Self(format: "codex.interface.v1", runtime: nil, id: bundle.id,
                          title: bundle.ui.title, action: bundle.ui.action, rows: bundle.ui.rows)
        } else {
            plugin = try decoder.decode(Self.self, from: data)
        }
        func validLabel(_ label: String) -> Bool { (1...80).contains(label.utf16.count) }
        guard plugin.format == "codex.interface.v1",
              plugin.runtime == nil || plugin.runtime == "wasm.file-lines.v1",
              plugin.id.range(of: #"^[a-z0-9-]{1,64}$"#, options: .regularExpression) != nil,
              validLabel(plugin.title), plugin.action.id == "recount",
              plugin.action.operation == "file.statistics", validLabel(plugin.action.label),
              (1...2).contains(plugin.rows.count),
              Set(plugin.rows.map(\.metric)).count == plugin.rows.count,
              plugin.rows.allSatisfy({ validLabel($0.label) }) else {
            throw ToolError.message("界面插件格式无效或包含不支持的动作。")
        }
        return plugin
    }
}

struct InterfacePluginView: View {
    let plugin: InterfacePlugin
    let previewWasm: Data?
    let onResult: () -> Void
    @AppStorage(InterfacePlugin.wasmKey) private var enabledWasm = Data()
    @State private var choosingFile = false
    @State private var file: URL?
    @State private var statistics: [InterfacePlugin.Row.Metric: Int] = [:]
    @State private var running = false
    @State private var error: String?

    init(plugin: InterfacePlugin, initialFile: URL? = nil, previewWasm: Data? = nil, onResult: @escaping () -> Void = {}) {
        self.plugin = plugin
        self.previewWasm = previewWasm
        self.onResult = onResult
        _file = State(initialValue: initialFile)
    }

    var body: some View {
        Form {
            Section {
                Button("选择文件") { choosingFile = true }
                if let file {
                    Text(verbatim: file.lastPathComponent)
                    Button(statistics.isEmpty ? "授权读取并计算" : plugin.action.label) {
                        Task { await compute(file) }
                    }
                }
                if let error { Text(error).foregroundStyle(.red) }
            }
            .disabled(running)
            if !statistics.isEmpty {
                Section {
                    ForEach(plugin.rows) { row in
                        LabeledContent(row.label, value: String(statistics[row.metric, default: 0]))
                            .accessibilityElement(children: .ignore)
                            .accessibilityLabel(row.label)
                            .accessibilityValue(String(statistics[row.metric, default: 0]))
                            .accessibilityIdentifier("interface-stat-\(row.metric.rawValue)")
                    }
                }
            }
        }
        .navigationTitle(plugin.title)
        .fileImporter(isPresented: $choosingFile, allowedContentTypes: [.data]) { result in
            do {
                file = try result.get()
                statistics = [:]
                error = nil
            } catch { self.error = error.localizedDescription }
        }
    }

    private func compute(_ file: URL) async {
        guard !running else { return }
        running = true
        error = nil
        defer { running = false }
        do {
            let wasm = plugin.runtime == nil ? nil : previewWasm ?? enabledWasm
            statistics = try await Task.detached {
                if let wasm, !InterfacePlugin.acceptsWasm(wasm) {
                    throw ToolError.message("Wasm 模块尚未安装或无法验证。")
                }
                let workspace = LocalWorkspace(root: file.deletingLastPathComponent())
                let scoped = file.startAccessingSecurityScopedResource()
                defer { if scoped { file.stopAccessingSecurityScopedResource() } }
                let bytes = try workspace.read(file, limit: wasm == nil ? 1_048_576 : 64)
                if let wasm {
                    guard let lines = CoreBridge().countLines(artifact: wasm, input: bytes) else {
                        throw ToolError.message("Wasm 插件未成功返回行数。")
                    }
                    return [.bytes: bytes.count, .lines: lines.intValue]
                }
                let lines = bytes.reduce(0) { $0 + ($1 == 10 ? 1 : 0) }
                return [.bytes: bytes.count, .lines: lines + (bytes.last.map { $0 == 10 ? 0 : 1 } ?? 0)]

            }.value
            onResult()
        } catch { self.error = error.localizedDescription }
    }
}
