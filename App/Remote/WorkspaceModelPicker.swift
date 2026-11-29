import SwiftUI

struct WorkspaceModelPicker: View {
    @Environment(\.dismiss) private var dismiss
    @ObservedObject var model: RemoteAgentModel
    let project: String
    @State private var query = ""
    @State private var options: [String] = []
    @State private var provider = ""
    @State private var picked = ""
    @State private var busy = true
    @State private var error: String?
    @State private var showProviders = false

    var body: some View {
        VStack(spacing: 0) {
            HStack {
                Text("Choose model").font(WorkspaceDesign.text(23, weight: .semibold))
                Spacer()
                Button { dismiss() } label: {
                    WorkspaceIcon(name: "Close").frame(width: 44, height: 44)
                }
                .buttonStyle(.plain)
                .accessibilityLabel("Close model picker")
            }
            .padding(.leading, 24)
            .padding(.trailing, 14)
            .padding(.top, 12)
            WorkspaceRule().padding(.horizontal, 24)
            ScrollView {
                VStack(alignment: .leading, spacing: 0) {
                    WorkspaceSearch(prompt: "Search models", query: $query).padding(.top, 16).padding(.bottom, 18)
                    if !provider.isEmpty { WorkspaceCaption(title: provider).padding(.bottom, 12) }
                    if busy { ProgressView().frame(maxWidth: .infinity).padding(22) }
                    if let error {
                        Text(error).font(.footnote).foregroundStyle(WorkspaceDesign.red).padding(.vertical, 10)
                        Button("Retry") { Task { await load() } }.disabled(busy)
                    }
                    let matching = options.filter { query.isEmpty || $0.localizedCaseInsensitiveContains(query) }
                    ForEach(matching, id: \.self) { option in
                        Button { picked = option } label: {
                            HStack {
                                VStack(alignment: .leading, spacing: 5) {
                                    Text(option).font(WorkspaceDesign.text(16, weight: .semibold))
                                    Text(option == picked ? "Selected" : "Available")
                                        .font(WorkspaceDesign.text(12)).foregroundStyle(WorkspaceDesign.muted)
                                }
                                Spacer()
                                if option == picked { WorkspaceIcon(name: "Check", size: 17) }
                            }.padding(13).frame(minHeight: 63)
                                .background(option == picked ? WorkspaceDesign.selected : .clear,
                                            in: RoundedRectangle(cornerRadius: 11))
                        }.buttonStyle(.plain).disabled(!model.writable || busy)
                        WorkspaceRule().padding(.vertical, 3)
                    }
                    if matching.isEmpty && !busy && error == nil {
                        Text(query.isEmpty ? "No models available" : "No matching models")
                            .foregroundStyle(WorkspaceDesign.muted)
                    }
                    WorkspaceCaption(title: "Other providers").padding(.top, 35).padding(.bottom, 12)
                    Button { showProviders = true } label: {
                        HStack(spacing: 10) {
                            WorkspaceIcon(name: "Settings")
                            VStack(alignment: .leading, spacing: 5) {
                                Text("Manage providers")
                                Text("Configure a custom API endpoint")
                                    .font(WorkspaceDesign.text(12)).foregroundStyle(WorkspaceDesign.muted)
                            }
                            Spacer()
                            WorkspaceIcon(name: "Right", size: 15)
                        }.padding(13)
                    }.buttonStyle(WorkspaceActionStyle())
                }.padding(.horizontal, 24)
            }
            Button("Done") { Task { await finish() } }
                .buttonStyle(WorkspaceActionStyle(prominent: true))
                .disabled(busy)
                .padding(24)
        }
        .background(WorkspaceDesign.paper.ignoresSafeArea()).foregroundStyle(WorkspaceDesign.ink)
        .task { await load() }
        .sheet(isPresented: $showProviders, onDismiss: { Task { await load() } }) {
            ProjectSettingsView(model: model, project: project)
        }
    }

    private func load() async {
        busy = true
        error = nil
        defer { busy = false }
        do {
            let catalog = try await model.projectSettings(project)
            let active = catalog["providers"].items.first { $0["id"] == catalog["active"] }
            provider = active?["name"].string ?? ""
            var models = active?["models"].items.compactMap(\.string) ?? []
            if models.isEmpty {
                let reply = try await model.inspect("models")
                if let failure = reply["error"].string, !failure.isEmpty {
                    throw TeamError.rejected(400, failure)
                }
                models = reply["models"].items.compactMap { $0["id"].string ?? $0.string }
            }
            var seen: Set<String> = []
            options = models.filter { seen.insert($0).inserted }
            picked = model.snapshot?.model ?? ""
        } catch { self.error = error.localizedDescription }
    }

    private func finish() async {
        if picked.isEmpty || picked == model.snapshot?.model { dismiss(); return }
        busy = true
        defer { busy = false }
        do {
            try await model.changeProjectSetting("model", project: project, fields: ["model": .string(picked)])
            dismiss()
        } catch { self.error = error.localizedDescription }
    }
}
