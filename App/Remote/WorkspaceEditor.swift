import SwiftUI

struct WorkspaceEditor: View {
    @Environment(\.dismiss) private var dismiss
    @ObservedObject var model: RemoteAgentModel
    let path: String
    let project: String
    @State private var original = ""
    @State private var content = ""
    @State private var version: String?
    @State private var editable = false
    @State private var busy = true
    @State private var error: String?
    @State private var confirmDiscard = false
    @State private var position = "Ln 1, Col 1"

    private var dirty: Bool { original != content }

    var body: some View {
        VStack(spacing: 0) {
            WorkspaceHeader(title: path.split(separator: "/").last.map(String.init) ?? path,
                            subtitle: "\(path) · \(project)", back: close) { EmptyView() }
            HStack {
                Text(dirty ? "Modified" : editable ? "File" : "Read only")
                Spacer()
                Text(path.split(separator: ".").last.map { $0.uppercased() } ?? "")
            }.font(.caption).foregroundStyle(WorkspaceDesign.muted).padding(16)
            WorkspaceRule()

            if version != nil {
                if editable {
                    NumberedSourceEditor(text: $content, position: $position)
                } else {
                    ScrollView([.vertical, .horizontal]) {
                        Text(verbatim: content).font(.system(size: 13, design: .monospaced))
                            .textSelection(.enabled).padding(16)
                    }.frame(maxWidth: .infinity, maxHeight: .infinity, alignment: .topLeading)
                }
            } else if busy {
                ProgressView().frame(maxHeight: .infinity)
            } else {
                Button("Retry") { Task { await load() } }.frame(maxHeight: .infinity)
            }
            if let error { Text(error).foregroundStyle(WorkspaceDesign.red).padding(.horizontal, 24).padding(.top, 12) }
            if editable {
                VStack(alignment: .leading, spacing: 12) {
                    HStack {
                        Text(position)
                        Spacer()
                        Text("UTF-8")
                    }.font(WorkspaceDesign.text(12)).foregroundStyle(WorkspaceDesign.muted)
                    if dirty {
                        Text("Unsaved changes").font(WorkspaceDesign.text(14, weight: .semibold))
                            .foregroundStyle(WorkspaceDesign.accent)
                            .padding(12).frame(maxWidth: .infinity, alignment: .leading)
                            .background(WorkspaceDesign.selected, in: RoundedRectangle(cornerRadius: 10))
                    }
                    Button("Save file") { Task { await save() } }
                        .buttonStyle(WorkspaceActionStyle(prominent: true))
                        .disabled(!dirty || busy).opacity(!dirty || busy ? 0.5 : 1)
                        .accessibilityIdentifier("save-workspace-file")
                }.padding(24)
            }
        }
        .background(WorkspaceDesign.paper)
        .foregroundStyle(WorkspaceDesign.ink)
        .task { await load() }
        .interactiveDismissDisabled(dirty || busy)
        .confirmationDialog("Discard unsaved changes?", isPresented: $confirmDiscard, titleVisibility: .visible) {
            Button("Discard changes", role: .destructive) { dismiss() }
            Button("Continue editing", role: .cancel) {}
        }
    }

    private func close() {
        guard !busy || version == nil else { return }
        if dirty { confirmDiscard = true }
        else { dismiss() }
    }

    private func load() async {
        busy = true
        error = nil
        defer { busy = false }
        do {
            let response = try await model.inspect("read", fields: ["path": .string(path)])
            guard let received = response["text"].string, let hash = response["version"].string else {
                throw TeamError.invalidResponse
            }
            content = received
            original = received
            version = hash
            editable = response["editable"].bool && model.writable
        } catch { self.error = error.localizedDescription }
    }

    private func save() async {
        guard !busy, let version else { return }
        let submitted = content
        busy = true
        error = nil
        defer { busy = false }
        do {
            let response = try await model.inspect("write", fields: [
                "path": .string(path), "text": .string(submitted), "base": .string(version)
            ])
            guard let hash = response["version"].string else { throw TeamError.invalidResponse }
            self.version = hash
            original = submitted
        } catch { self.error = error.localizedDescription }
    }
}
