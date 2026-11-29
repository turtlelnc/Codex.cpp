import SwiftUI
import WasmWebViewRuntime

@MainActor
private final class LocalAgentModel: ObservableObject {
    struct Item: Identifiable {
        let id = UUID()
        let title: String
        let text: String
    }

    @Published private(set) var items: [Item] = []
    @Published private(set) var running = false
    @Published private(set) var approval: Item?
    @Published var error: String?
    let execution = LocalExecution()
    private var decision: CheckedContinuation<Bool, Never>?
    private var task: Task<Void, Never>?
    private var history: [[String: Any]] = []
    private let workspace: LocalWorkspace

    init(folder: URL) { workspace = LocalWorkspace(root: folder) }

    func send(_ text: String, client: any LocalModelTransport, maxSteps: Int?) {
        guard !running else { return }
        items.append(Item(title: "You", text: text))
        running = true
        error = nil
        task = Task {
            defer {
                running = false
                task = nil
            }
            do {
                try await run(text, client: client, maxSteps: maxSteps)
            } catch is CancellationError {
                items.append(Item(title: "Stopped", text: "Completed file changes are kept."))
            } catch {
                self.error = error.localizedDescription
            }
        }
    }

    func cancel() {
        task?.cancel()
        decide(false)
    }

    func decide(_ allow: Bool) {
        decision?.resume(returning: allow)
        decision = nil
        approval = nil
    }

    private func run(_ text: String, client: any LocalModelTransport, maxSteps: Int?) async throws {
        let system = ["role": "system", "content": """
        You are an on-device coding assistant in a user-selected workspace. Use relative file paths.
        Build C++17 using build_cpp with explicit source files and any headers, then run the resulting
        WASI program with run_program. There is no shell. Do not claim a build or run succeeded unless
        its tool result confirms success. A user may deny any tool operation.
        """]
        var conversation = [system] as [[String: Any]]
        conversation += history
        let start = conversation.count
        conversation.append(["role": "user", "content": text])
        var remainingSteps = maxSteps
        while true {
            try Task.checkCancellation()
            if let maxSteps, let remaining = remainingSteps {
                guard remaining > 0 else {
                    throw ToolError.message("The task reached its \(maxSteps)-step limit.")
                }
                remainingSteps = remaining - 1
            }
            let response = try await client.complete(messages: conversation, tools: definitions)
            try Task.checkCancellation()
            if let content = response.content, !content.isEmpty {
                items.append(Item(title: "Agent", text: content))
            }
            var reply: [String: Any] = ["role": "assistant", "content": response.content as Any? ?? NSNull()]
            if response.toolCalls.isEmpty {
                conversation.append(reply)
                let turn = Array(conversation.dropFirst(start))
                history = history.count + turn.count > 72 ? turn : history + turn
                return
            }
            guard response.toolCalls.count <= 8, Set(response.toolCalls.map(\.id)).count == response.toolCalls.count else {
                throw ToolError.message("The model returned too many or duplicate tool calls.")
            }
            reply["tool_calls"] = response.toolCalls.map {
                ["id": $0.id, "type": "function", "function": ["name": $0.name, "arguments": $0.arguments]]
            }
            conversation.append(reply)
            for call in response.toolCalls {
                try Task.checkCancellation()
                let result: String
                if call.arguments.utf8.count > 131_072 {
                    result = "Error: tool arguments exceed 128 KiB."
                } else {
                    let preview = Item(title: call.name, text: call.arguments)
                    let allowed = await withCheckedContinuation { continuation in
                        decision = continuation
                        approval = preview
                    }
                    try Task.checkCancellation()
                    if allowed {
                        do { result = try await execute(call) }
                        catch is CancellationError { throw CancellationError() }
                        catch { result = "Error: " + error.localizedDescription }
                    } else { result = "Denied by user." }
                }
                items.append(Item(title: call.name, text: result))
                conversation.append(["role": "tool", "tool_call_id": call.id, "content": result])
            }
        }
    }

    private func execute(_ call: AgentToolCall) async throws -> String {
        let args = try JSONDecoder().decode(JSONValue.self, from: Data(call.arguments.utf8))
        switch call.name {
        case "list_dir":
            return try workspace.access {
                let url = try workspace.file(args["path"].string ?? ".", directory: true)
                let files = try FileManager.default.contentsOfDirectory(at: url,
                            includingPropertiesForKeys: [.isDirectoryKey], options: [.skipsHiddenFiles])
                return files.sorted { $0.lastPathComponent < $1.lastPathComponent }.prefix(200)
                    .map { $0.lastPathComponent + ($0.hasDirectoryPath ? "/" : "") }.joined(separator: "\n")
            }
        case "read_file":
            return try workspace.access {
                let url = try workspace.file(args["path"].string ?? "")
                let bytes = try workspace.read(url, limit: 32_768)
                guard let value = String(data: bytes, encoding: .utf8) else {
                    throw ToolError.message("The file is not UTF-8 text.")
                }
                return value
            }
        case "write_file":
            return try workspace.access {
                let url = try workspace.file(args["path"].string ?? "")
                guard let text = args["content"].string, text.utf8.count <= 65_536 else {
                    throw ToolError.message("UTF-8 content is required, up to 64 KiB.")
                }
                try FileManager.default.createDirectory(at: url.deletingLastPathComponent(), withIntermediateDirectories: true)
                try Data(text.utf8).write(to: url, options: .atomic)
                return "Saved \(args["path"].display)."
            }
        case "build_cpp":
            let sources = args["sources"].items.compactMap(\.string)
            let headers = args["headers"].items.compactMap(\.string)
            guard sources.count == args["sources"].items.count, headers.count == args["headers"].items.count else {
                throw ToolError.message("File paths must be strings.")
            }
            return try await execution.build(workspace: workspace, sources: sources, headers: headers)
        case "run_program": return try await execution.run()
        default: throw ToolError.message("Unknown local tool.")
        }
    }

    private var definitions: [[String: Any]] {
        let string = ["type": "string"]
        let paths: [String: Any] = ["type": "array", "items": string]
        return [
            function("list_dir", "List a workspace directory. Use . for the root.", ["path": string], ["path"]),
            function("read_file", "Read a local UTF-8 file.", ["path": string], ["path"]),
            function("write_file", "Create or replace a local UTF-8 file. Preserve unrelated edits.", ["path": string, "content": string], ["path", "content"]),
            function("build_cpp", "Build an executable from listed C++ sources and local headers.", ["sources": paths, "headers": paths], ["sources", "headers"]),
            function("run_program", "Run the last successfully built WASI program without stdin.", [:], []),
        ]
    }

    private func function(_ name: String, _ description: String, _ properties: [String: Any],
                          _ required: [String]) -> [String: Any] {
        ["type": "function", "function": ["name": name, "description": description, "parameters":
            ["type": "object", "properties": properties, "required": required, "additionalProperties": false]]]
    }
}

struct LocalAgentView: View {
    @Environment(\.dismiss) private var dismiss
    @Environment(\.localDefaults) private var defaults
    @StateObject private var agent: LocalAgentModel
    @AppStorage("localModelID") private var modelID = LocalProvider.defaultModel
    @AppStorage("localAgentMaxSteps") private var maxSteps = 12
    @AppStorage("localAgentUnlimitedSteps") private var unlimitedSteps = false
    @State private var draft: String
    @State private var showModelPicker = false
    @State private var showSettings = false
    let folder: URL
    private let workspaceTitle: String

    init(folder: URL, initialDraft: String = "", title: String? = nil) {
        self.folder = folder
        workspaceTitle = title ?? folder.lastPathComponent
        _draft = State(initialValue: initialDraft)
        _agent = StateObject(wrappedValue: LocalAgentModel(folder: folder))
    }

    private var deviceLabel: String {
        UIDevice.current.userInterfaceIdiom == .pad ? "On this iPad" : "On this iPhone"
    }

    var body: some View {
        VStack(spacing: 0) {
            WorkspaceHeader(title: workspaceTitle, subtitle: deviceLabel, back: nil) {
                HStack(spacing: 10) {
                    Button { showSettings = true } label: {
                        WorkspaceIcon(name: "Settings", size: 20)
                    }
                    .buttonStyle(.plain)
                    .frame(width: 36, height: 36)
                    .accessibilityLabel("Settings")
                    .accessibilityIdentifier("local-settings")
                    .disabled(agent.running)
                    Button("Close") { dismiss() }
                        .font(WorkspaceDesign.text(14, weight: .medium))
                        .disabled(agent.running)
                }
            }
            conversation
            if let approval = agent.approval {
                approvalCard(approval)
            } else {
                composer
            }
        }
        .background(WorkspaceDesign.paper.ignoresSafeArea())
        .foregroundStyle(WorkspaceDesign.ink)
        .tint(WorkspaceDesign.accent)
        .interactiveDismissDisabled(agent.running)
        .onDisappear { agent.cancel() }
        .sheet(isPresented: $showModelPicker) {
            LocalModelPicker()
                .defaultAppStorage(defaults)
                .environment(\.localDefaults, defaults)
        }
        .sheet(isPresented: $showSettings) {
            LocalAgentSettingsView()
                .defaultAppStorage(defaults)
                .environment(\.localDefaults, defaults)
        }
        .background(alignment: .bottomLeading) {
            WasmWebViewCanvas(host: agent.execution.host)
                .frame(width: 1, height: 1).opacity(0.02)
                .allowsHitTesting(false).accessibilityHidden(true)
        }
    }

    private var conversation: some View {
        ScrollViewReader { proxy in
            ScrollView {
                LazyVStack(alignment: .leading, spacing: 20) {
                    if agent.items.isEmpty {
                        Text("Ask the agent to work in \(workspaceTitle).")
                            .font(WorkspaceDesign.text(15))
                            .foregroundStyle(WorkspaceDesign.muted)
                    }
                    ForEach(agent.items) { row in
                        rowView(row)
                    }
                    if agent.running && agent.approval == nil {
                        Text("Working…").font(WorkspaceDesign.text(14)).foregroundStyle(WorkspaceDesign.muted)
                    }
                    Color.clear.frame(height: 1).id("local-agent-bottom")
                }
                .font(WorkspaceDesign.text(16)).padding(.horizontal, 24).padding(.top, 23).padding(.bottom, 14)
            }
            .onChange(of: agent.items.count) { _, _ in proxy.scrollTo("local-agent-bottom", anchor: .bottom) }
            .onChange(of: agent.approval?.id) { _, _ in proxy.scrollTo("local-agent-bottom", anchor: .bottom) }
            .onChange(of: agent.error) { _, _ in proxy.scrollTo("local-agent-bottom", anchor: .bottom) }
        }
    }

    @ViewBuilder
    private func rowView(_ row: LocalAgentModel.Item) -> some View {
        if row.title == "You" {
            Text(verbatim: row.text).textSelection(.enabled)
                .padding(14).frame(maxWidth: .infinity, alignment: .leading)
                .background(WorkspaceDesign.soft, in: RoundedRectangle(cornerRadius: 14))
                .padding(.leading, 30)
        } else if row.title == "Agent" {
            Text(verbatim: row.text).textSelection(.enabled)
        } else if row.title == "Stopped" {
            Text(verbatim: row.text).font(WorkspaceDesign.text(14)).foregroundStyle(WorkspaceDesign.muted)
        } else {
            ConversationToolRow(id: "local-tool-log", title: row.title,
                                summary: toolSummary(row.text), details: row.text,
                                failed: toolFailed(row.text))
        }
    }

    private func toolFailed(_ text: String) -> Bool {
        if text.hasPrefix("Error:") || text.contains("Denied by user") { return true }
        return text.range(of: #"(?i)\b(?:exit|clang exit|lld exit)\s+[1-9][0-9]*"#,
                          options: .regularExpression) != nil
    }

    private func toolSummary(_ text: String) -> String {
        let first = text.split(separator: "\n", omittingEmptySubsequences: true).first.map(String.init) ?? ""
        return first.isEmpty ? "Output available" : first
    }

    private func approvalCard(_ approval: LocalAgentModel.Item) -> some View {
        VStack(alignment: .leading, spacing: 15) {
            HStack {
                WorkspaceIcon(name: "Lock", size: 22)
                Text("Approve tool operation")
                    .font(WorkspaceDesign.text(20, weight: .semibold))
            }
            Text("This task requests permission to execute:").font(WorkspaceDesign.text(14))
            Text(approval.title).font(WorkspaceDesign.text(14, weight: .semibold))
            ScrollView {
                Text(verbatim: approval.text).font(.system(size: 13, design: .monospaced))
                    .textSelection(.enabled).frame(maxWidth: .infinity, alignment: .leading).padding(11)
            }.frame(minHeight: 60, idealHeight: 76, maxHeight: 120)
                .background(WorkspaceDesign.soft, in: RoundedRectangle(cornerRadius: 8))
            LabeledContent("Workspace", value: folder.lastPathComponent)
            WorkspaceRule()
            LabeledContent("Permission", value: "Allow once")
            HStack(spacing: 11) {
                Button("Deny") { agent.decide(false) }
                    .buttonStyle(WorkspaceActionStyle())
                Button("Allow once") { agent.decide(true) }
                    .buttonStyle(WorkspaceActionStyle(prominent: true))
                    .accessibilityIdentifier("local-approve-operation")
            }.disabled(!agent.running)
            HStack {
                Text("Waiting for your decision").font(WorkspaceDesign.text(13))
                    .foregroundStyle(WorkspaceDesign.muted)
                    .accessibilityIdentifier("local-pending")
                Spacer()
                if agent.running {
                    Button("Stop") { agent.cancel() }
                }
            }
        }
        .font(WorkspaceDesign.text(14)).padding(16)
        .background(WorkspaceDesign.card, in: RoundedRectangle(cornerRadius: 16))
        .overlay(alignment: .top) { Rectangle().fill(WorkspaceDesign.accent).frame(height: 4) }
        .clipShape(RoundedRectangle(cornerRadius: 16)).padding(.horizontal, 16).padding(.bottom, 20)
    }

    private var composer: some View {
        VStack(alignment: .leading, spacing: 7) {
            if let error = agent.error {
                Text(error).font(.footnote).foregroundStyle(WorkspaceDesign.red)
            }
            VStack(spacing: 7) {
                TextField("", text: $draft,
                          prompt: Text(agent.running ? "The agent is working…" : "Describe the change you want…")
                              .foregroundStyle(WorkspaceDesign.muted), axis: .vertical)
                    .lineLimit(2...5).font(WorkspaceDesign.text(15))
                    .disabled(agent.running)
                    .accessibilityIdentifier("local-agent-draft")
                    .padding(.top, 5).padding(.bottom, 1)
                WorkspaceRule()
                HStack(spacing: 13) {
                    Button { showModelPicker = true } label: {
                        HStack(spacing: 5) {
                            Text(modelID.isEmpty ? "Model" : modelID).lineLimit(1)
                            WorkspaceIcon(name: "Down", size: 14)
                        }
                    }.buttonStyle(.plain).disabled(agent.running)
                        .accessibilityLabel("Model")
                        .accessibilityIdentifier("local-model-picker")
                    Spacer()
                    Button {
                        if agent.running { agent.cancel() } else { send() }
                    } label: {
                        WorkspaceIcon(name: agent.running ? "Stop" : "Up", size: 21)
                            .foregroundStyle(.white).frame(width: 40, height: 40)
                            .background(WorkspaceDesign.accent, in: RoundedRectangle(cornerRadius: 11))
                    }
                    .buttonStyle(.plain)
                    .disabled(!agent.running && draft.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty)
                    .opacity(!agent.running && draft.isEmpty ? 0.6 : 1)
                    .accessibilityLabel(agent.running ? "Stop" : "Send")
                }.font(WorkspaceDesign.text(13, weight: .medium))
            }
            .padding(11).background(WorkspaceDesign.card, in: RoundedRectangle(cornerRadius: 18))
            .overlay { RoundedRectangle(cornerRadius: 18).strokeBorder(WorkspaceDesign.rule) }
        }.padding(.horizontal, 16).padding(.bottom, 5)
    }

    private func send() {
        let registry = LocalProviderStore.load(defaults)
        guard let provider = registry.activeProvider else {
            agent.error = "请先添加模型服务。"
            showSettings = true
            return
        }
        let model = modelID.trimmingCharacters(in: .whitespacesAndNewlines)
        guard !model.isEmpty else {
            showModelPicker = true
            return
        }
        if provider.api == "codex", !CodexAuth.isSignedIn() {
            agent.error = "请先登录 ChatGPT。"
            showSettings = true
            return
        }
        do {
            let transport: any LocalModelTransport
            if provider.api == "codex" {
                transport = LocalCodexClient(model: model)
            } else {
                let endpoint = try LocalProvider.chatEndpoint(provider: provider)
                let key = LocalProvider.storedKey(provider: provider) ?? ""
                transport = LocalModelClient(endpoint: endpoint, model: model, key: key)
            }
            agent.send(draft, client: transport, maxSteps: unlimitedSteps ? nil : min(512, max(1, maxSteps)))
            draft = ""
        } catch { agent.error = error.localizedDescription }
    }
}
