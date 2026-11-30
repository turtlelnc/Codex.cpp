import SwiftUI

enum WorkspaceTab: String, CaseIterable, Hashable {
    case files = "Files"
    case changes = "Changes"
    case terminal = "Terminal"
}

struct WorkspaceFile: Identifiable {
    let id: String
    let name: String
    var children: [WorkspaceFile]?

    static func tree(_ paths: [String]) -> [WorkspaceFile] {
        func at(_ items: [[String]], prefix: String) -> [WorkspaceFile] {
            let groups = Dictionary(grouping: items.filter { !$0.isEmpty }, by: { $0[0] })
            return groups.map { name, rows in
                let path = prefix + name
                let children = rows.filter { $0.count > 1 }.map { Array($0.dropFirst()) }
                return WorkspaceFile(id: path, name: name,
                                     children: children.isEmpty ? nil : at(children, prefix: path + "/"))
            }.sorted {
                if ($0.children != nil) != ($1.children != nil) { return $0.children != nil }
                return $0.name.localizedStandardCompare($1.name) == .orderedAscending
            }
        }
        return at(paths.map { $0.split(separator: "/").map(String.init) }, prefix: "")
    }
}

struct PatchFile: Identifiable {
    let id: Int
    var path: String
    var lines: [String] = []
    var added: Int { rows.count(where: { $0.mark == "+" }) }
    var removed: Int { rows.count(where: { $0.mark == "-" }) }

    struct Row: Identifiable {
        let id: Int
        let number: Int?
        let mark: String
        let text: String
    }

    var rows: [Row] {
        let hasHunks = lines.contains { $0.hasPrefix("@@") }
        var old = 0
        var new = 0
        var inHunk = false
        return lines.enumerated().compactMap { index, line in
            if line.hasPrefix("@@") {
                let fields = line.split(separator: " ")
                if fields.count >= 3 {
                    old = Int(fields[1].dropFirst().split(separator: ",").first ?? "") ?? 0
                    new = Int(fields[2].dropFirst().split(separator: ",").first ?? "") ?? 0
                }
                inHunk = true
                return Row(id: index, number: nil, mark: "@@", text: line)
            }
            if !inHunk { return hasHunks ? nil : Row(id: index, number: nil, mark: "", text: line) }
            let mark = String(line.prefix(1))
            switch mark {
            case "+": defer { new += 1 }; return Row(id: index, number: new, mark: mark, text: String(line.dropFirst()))
            case "-": defer { old += 1 }; return Row(id: index, number: old, mark: mark, text: String(line.dropFirst()))
            case " ": defer { old += 1; new += 1 }; return Row(id: index, number: new, mark: "", text: String(line.dropFirst()))
            default: return Row(id: index, number: nil, mark: "", text: line)
            }
        }
    }

    static func parse(_ patch: String) -> [Self] {
        var files: [Self] = []
        var inHunk = false
        for line in patch.components(separatedBy: "\n") {
            if line.hasPrefix("diff --git ") {
                let path = line.components(separatedBy: " b/").last ?? line
                files.append(Self(id: files.count, path: path))
                inHunk = false
            } else if !files.isEmpty {
                if line.hasPrefix("+++ b/"), !inHunk { files[files.count - 1].path = String(line.dropFirst(6)) }
                if line.hasPrefix("@@") { inHunk = true }
                if !line.isEmpty { files[files.count - 1].lines.append(line) }
            }
        }
        if files.isEmpty && !patch.isEmpty { files = [Self(id: 0, path: "Changes", lines: patch.components(separatedBy: "\n"))] }
        return files
    }
}

struct WorkspaceLogTarget: Hashable {
    let session: String
    let call: String
}

struct WorkspaceInspector: View {
    @ObservedObject var model: RemoteAgentModel
    let project: String
    let scope: TeamScope
    let initialLog: WorkspaceLogTarget?
    let back: () -> Void
    @AppStorage(InterfacePlugin.storageKey) private var installedManifest = Data()
    @AppStorage(InterfacePlugin.filesOverrideKey) private var filesOverride = ""
    @State var tab: WorkspaceTab
    @State private var paths: [String] = []
    @State private var patches: [PatchFile] = []
    @State private var untracked: [String] = []
    @State private var cut = false
    @State private var log: JSONValue = .null
    @State private var selectedLog: WorkspaceLogTarget?
    @State private var expanded: Set<String> = []
    @State private var unfolded: Set<Int> = [0]
    @State private var query = ""
    @State private var error: String?
    @State private var busy = true
    @State private var file: WorkspaceFile?
    @State private var refreshID = UUID()

    private var target: WorkspaceLogTarget? {
        if let selectedLog { return selectedLog }
        if let initialLog { return initialLog }
        guard let state = model.snapshot, let id = state.rows.last(where: { $0.callID != nil })?.callID else { return nil }
        return WorkspaceLogTarget(session: state.session, call: id)
    }

    private var filesPlugin: InterfacePlugin? {
        guard tab == .files, !filesOverride.isEmpty,
              filesOverride == InterfacePlugin.fingerprint(installedManifest) else { return nil }
        return try? InterfacePlugin.decode(installedManifest)
    }

    var body: some View {
        VStack(spacing: 0) {
            WorkspaceHeader(title: tab == .changes ? "Changes" : "Workspace",
                            subtitle: "\(project) · \(scope == .shared ? "Shared" : "Personal")", back: back) {
                if filesPlugin != nil {
                    Button("Restore Files") { filesOverride = "" }
                        .buttonStyle(.plain)
                        .accessibilityIdentifier("restore-workspace-files")
                }
            }
            HStack(spacing: 28) {
                ForEach(WorkspaceTab.allCases, id: \.self) { item in
                    Button {
                        tab = item
                        file = nil
                    } label: {
                        Text(item.rawValue).font(WorkspaceDesign.text(13, weight: item == tab ? .semibold : .regular))
                            .foregroundStyle(item == tab ? WorkspaceDesign.ink : WorkspaceDesign.muted)
                            .frame(minWidth: 60, minHeight: 44, alignment: .leading)
                            .overlay(alignment: .bottom) {
                                if item == tab { Rectangle().fill(WorkspaceDesign.accent).frame(height: 2) }
                            }
                    }
                    .buttonStyle(.plain)
                    .accessibilityAddTraits(item == tab ? .isSelected : [])
                }
                Spacer()
            }
            .padding(.horizontal, 24)
            WorkspaceRule()
            if let plugin = filesPlugin {
                VStack(spacing: 0) {
                    Text(verbatim: plugin.title)
                        .font(WorkspaceDesign.heading(22))
                        .frame(maxWidth: .infinity, alignment: .leading)
                        .padding(.horizontal, 24).padding(.top, 14)
                    InterfacePluginView(plugin: plugin)
                }
            } else if busy && file == nil { ProgressView().frame(maxHeight: .infinity) }
            else if let error {
                VStack(spacing: 12) {
                    Text(error)
                    Button("Retry") { refreshID = UUID() }.buttonStyle(WorkspaceActionStyle())
                }.padding(24).frame(maxHeight: .infinity)
            } else {
                switch tab {
                case .files: files
                case .changes: changes
                case .terminal: terminal
                }
            }
        }
        .background(WorkspaceDesign.paper)
        .foregroundStyle(WorkspaceDesign.ink)
        .task(id: LoadKey(tab: tab, refresh: refreshID, log: tab == .terminal ? target : nil,
                          outputReady: tab == .terminal && outputReady, pluginFiles: filesPlugin != nil)) {
            if filesPlugin == nil { await load() }
        }
        .fullScreenCover(item: $file, onDismiss: { refreshID = UUID() }) { item in
            WorkspaceEditor(model: model, path: item.id, project: project)
                .preferredColorScheme(.light)
        }
    }

    private struct LoadKey: Hashable {
        let tab: WorkspaceTab
        let refresh: UUID
        let log: WorkspaceLogTarget?
        let outputReady: Bool
        let pluginFiles: Bool
    }

    private var outputReady: Bool {
        guard let target else { return false }
        return model.snapshot?.rows.first { $0.callID == target.call }?.output != nil
    }

    private var files: some View {
        VStack(spacing: 0) {
            WorkspaceSearch(prompt: "Find a file", query: $query).padding(.horizontal, 24).padding(.vertical, 19)
            ScrollView {
                LazyVStack(alignment: .leading, spacing: 0) {
                    WorkspaceCaption(title: project).padding(.bottom, 8)
                    let matches = query.isEmpty ? paths : paths.filter { $0.localizedCaseInsensitiveContains(query) }
                    if matches.isEmpty {
                        Text(query.isEmpty ? "No files" : "No matching files").foregroundStyle(WorkspaceDesign.muted)
                            .padding(.vertical, 15)
                    }
                    fileRows(WorkspaceFile.tree(matches), depth: 0)
                }.padding(.horizontal, 24)
            }
            .refreshable { await load() }
            WorkspaceRule().padding(.horizontal, 24)
            HStack {
                if !patches.isEmpty || !untracked.isEmpty {
                    Text("\(patches.count + untracked.count) changed \(patches.count + untracked.count == 1 ? "file" : "files")").foregroundStyle(WorkspaceDesign.muted)
                }
                Spacer()
                Button("View changes") { tab = .changes }.foregroundStyle(WorkspaceDesign.accent)
            }.font(WorkspaceDesign.text(14, weight: .medium)).padding(24)
        }
    }

    private func fileRows(_ files: [WorkspaceFile], depth: Int) -> some View {
        ForEach(files) { item in
            Button {
                if item.children != nil {
                    withAnimation(.easeInOut(duration: 0.16)) {
                        if !expanded.insert(item.id).inserted { expanded.remove(item.id) }
                    }
                } else { file = item }
            } label: {
                HStack(spacing: 10) {
                    WorkspaceIcon(name: item.children == nil ? "File" : "Folder", size: 18)
                    Text(item.name).lineLimit(1).truncationMode(.middle)
                    Spacer()
                    if patches.contains(where: { $0.path == item.id }) {
                        Text("M").font(.caption).foregroundStyle(WorkspaceDesign.accent)
                    } else if untracked.contains(item.id) {
                        Text("U").font(.caption).foregroundStyle(WorkspaceDesign.accent)
                    }
                    if item.children != nil {
                        WorkspaceIcon(name: expanded.contains(item.id) || !query.isEmpty ? "Down" : "Right", size: 15)
                    }
                }.padding(.leading, CGFloat(min(depth, 8)) * 19)
                    .frame(minHeight: 44).contentShape(Rectangle())
            }.buttonStyle(.plain).accessibilityIdentifier("file-\(item.id)")
            if let children = item.children, expanded.contains(item.id) || !query.isEmpty {
                AnyView(fileRows(children, depth: depth + 1))
            }
        }
    }

    private var changes: some View {
        VStack(spacing: 0) {
            ScrollView {
                LazyVStack(alignment: .leading, spacing: 0) {
                    HStack {
                        Text("\(patches.count + untracked.count) \(patches.count + untracked.count == 1 ? "file" : "files") changed").font(WorkspaceDesign.text(20, weight: .semibold))
                        Spacer()
                        Text("+\(patches.reduce(0) { $0 + $1.added })").foregroundStyle(WorkspaceDesign.green)
                        Text("−\(patches.reduce(0) { $0 + $1.removed })").foregroundStyle(WorkspaceDesign.red)
                    }.padding(.vertical, 23)
                    WorkspaceRule()
                    ForEach(patches) { patch in
                        Button {
                            withAnimation(.easeInOut(duration: 0.16)) {
                                if !unfolded.insert(patch.id).inserted { unfolded.remove(patch.id) }
                            }
                        } label: {
                            HStack {
                                WorkspaceIcon(name: "File", size: 17)
                                Text(patch.path).lineLimit(1).truncationMode(.middle)
                                Spacer()
                                Text("+\(patch.added) −\(patch.removed)").font(.caption)
                                WorkspaceIcon(name: unfolded.contains(patch.id) ? "Down" : "Right", size: 14)
                            }.frame(minHeight: 54).contentShape(Rectangle())
                        }.buttonStyle(.plain)
                        if unfolded.contains(patch.id) {
                            ScrollView(.horizontal) {
                                VStack(alignment: .leading, spacing: 0) {
                                    ForEach(patch.rows) { row in
                                        HStack(spacing: 7) {
                                            if let number = row.number {
                                                Text(String(number)).foregroundStyle(WorkspaceDesign.muted)
                                                    .frame(minWidth: 25, alignment: .trailing)
                                                Text(row.mark).frame(width: 15)
                                            }
                                            Text(verbatim: row.text).textSelection(.enabled)
                                                .fixedSize(horizontal: true, vertical: false)
                                            Spacer(minLength: 0)
                                        }
                                        .font(.system(size: 12, design: .monospaced))
                                        .foregroundStyle(row.mark == "+" ? WorkspaceDesign.green :
                                                         row.mark == "-" ? WorkspaceDesign.red : WorkspaceDesign.ink)
                                        .padding(.horizontal, 8).padding(.vertical, 5)
                                        .background(patchColor(row.mark))
                                    }
                                }.frame(minWidth: 310, alignment: .leading)
                            }.background(WorkspaceDesign.card, in: RoundedRectangle(cornerRadius: 10))
                        }
                        WorkspaceRule().padding(.top, 10)
                    }
                    if !untracked.isEmpty {
                        WorkspaceCaption(title: "Untracked files").padding(.top, 20)
                        ForEach(untracked, id: \.self) { path in
                            Button { file = .init(id: path, name: path, children: nil) } label: {
                                Label(path, systemImage: "doc").frame(minHeight: 44)
                            }.buttonStyle(.plain)
                        }
                    }
                    if cut { Text("The server truncated this diff.").foregroundStyle(WorkspaceDesign.muted) }
                }.padding(.horizontal, 24)
            }
            .refreshable { await load() }
            Button("Back to conversation", action: back).buttonStyle(WorkspaceActionStyle()).padding(24)
        }
    }

    private func patchColor(_ line: String) -> Color {
        if line.hasPrefix("@@") { return WorkspaceDesign.soft }
        if line == "+" { return WorkspaceDesign.addition }
        if line == "-" { return WorkspaceDesign.deletion }
        return WorkspaceDesign.card
    }

    private var terminal: some View {
        VStack(alignment: .leading, spacing: 18) {
            Text(log["name"].string ?? "Tool output")
                .font(WorkspaceDesign.text(20, weight: .semibold)).padding(.horizontal, 8)
            if let state = model.snapshot,
               state.rows.count(where: { $0.callID != nil }) > 1 {
                Menu("Choose tool output") {
                    ForEach(state.rows.filter { $0.callID != nil }.reversed()) { row in
                        if let call = row.callID {
                            Button(row.text) {
                                selectedLog = WorkspaceLogTarget(session: state.session, call: call)
                            }
                        }
                    }
                }
                .padding(.horizontal, 8)
            }
            GeometryReader { geometry in
                ScrollView([.horizontal, .vertical]) {
                    Text(verbatim: target == nil ? "No tool output" : [
                        log["arguments"] == .null ? nil : log["arguments"].display,
                        log["output"] == .null ? "Waiting for tool output" : log["output"].display
                    ].compactMap { $0 }.joined(separator: "\n\n"))
                        .font(.system(size: 12, design: .monospaced)).textSelection(.enabled)
                        .foregroundStyle(WorkspaceDesign.paper)
                        .padding(12)
                        .frame(minWidth: geometry.size.width, minHeight: geometry.size.height, alignment: .topLeading)
                }
            }
            .background(WorkspaceDesign.ink, in: RoundedRectangle(cornerRadius: 12))
            Text("Tool output · Read only").font(WorkspaceDesign.text(13)).foregroundStyle(WorkspaceDesign.muted)
                .padding(.horizontal, 8)
            Button("Back to conversation", action: back).buttonStyle(WorkspaceActionStyle()).padding(.horizontal, 8)
        }.padding(16)
    }

    private func load() async {
        let requested = tab
        let current = target
        busy = true
        error = nil
        defer { if !Task.isCancelled { busy = false } }
        do {
            switch requested {
            case .files:
                let reply = try await model.inspect("files")
                guard !Task.isCancelled else { return }
                paths = reply["files"].items.compactMap(\.string)
                busy = false
                if let diff = try? await model.inspect("diff"), !Task.isCancelled {
                    patches = PatchFile.parse(diff["diff"].string ?? "")
                    untracked = diff["untracked"].items.compactMap(\.string)
                }
            case .changes:
                let reply = try await model.inspect("diff")
                guard !Task.isCancelled else { return }
                patches = PatchFile.parse(reply["diff"].string ?? "")
                untracked = reply["untracked"].items.compactMap(\.string)
                cut = reply["truncated"].bool
            case .terminal:
                if let result = current {
                    let reply = try await model.inspect("tool_log", fields: [
                        "session_id": .string(result.session), "call_id": .string(result.call)
                    ])
                    guard !Task.isCancelled else { return }
                    log = reply
                } else { log = .null }
            }
        } catch {
            if !Task.isCancelled { self.error = error.localizedDescription }
        }
    }
}
