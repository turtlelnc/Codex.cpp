import SwiftUI
import UniformTypeIdentifiers

struct PluginSettingsView: View {
    var serverServices: ConnectedWebSettings? = nil
    let createWithModel: () -> Void
    @State private var importing = false
    @State private var exporting = false
    @State private var error: String?
    @State private var source: String?

    var body: some View {
        Form {
            Section {
                Button("打开 .zip") { importing = true }
                Button("使用模型制作", action: createWithModel)
                if let source {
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
                Text("导入 ZIP 后可以预览和导出 C++ 源码。")
            }
            if let serverServices {
                Section("服务器") {
                    NavigationLink("插件与服务") { serverServices }
                }
            }
        }
        .navigationTitle("插件")
        .fileImporter(isPresented: $importing, allowedContentTypes: [.zip]) { result in
            do {
                let url = try result.get()
                let scoped = url.startAccessingSecurityScopedResource()
                defer { if scoped { url.stopAccessingSecurityScopedResource() } }
                let data = try LocalWorkspace(root: url.deletingLastPathComponent()).read(url, limit: 2_097_152)
                do { source = try PluginSourceZIP.source(in: data) }
                catch { throw ToolError.message("请选择包含一份 UTF-8 C++ 源码的有效 ZIP，源码最多 64 KiB。") }
                error = nil
            } catch { self.error = error.localizedDescription }
        }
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
