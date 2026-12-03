import CryptoKit
import SwiftUI
import UIKit
import WasmWebViewRuntime

@MainActor
private final class LocalAgentModel: ObservableObject {
    struct Item: Identifiable, Codable {
        var id = UUID()
        let title: String
        let text: String
        var pluginID: String? = nil
        var pluginFingerprint: String? = nil
        var files: [ResultFile]? = nil
    }

    struct ResultFile: Codable, Identifiable {
        let path: String
        let isNew: Bool
        var isDeleted: Bool? = nil
        let lines: [String]?
        let lineNumbers: [Int]?

        var id: String { path }
        var added: Int { lines?.count(where: { $0.hasPrefix("+ ") }) ?? 0 }
        var removed: Int { lines?.count(where: { $0.hasPrefix("- ") }) ?? 0 }
    }

    private struct FileChange {
        let path: String
        var before: String?
        let after: String?
        let textUnavailable: Bool

        var numberedLines: [(number: Int, text: String)]? {
            guard !textUnavailable else { return nil }
            func split(_ text: String) -> [String] {
                guard !text.isEmpty else { return [] }
                let normalized = text.replacingOccurrences(of: "\r\n", with: "\n")
                var lines = normalized.components(separatedBy: "\n")
                if normalized.hasSuffix("\n") { lines.removeLast() }
                return lines
            }
            let old = before.map(split) ?? []
            let new = after.map(split) ?? []
            guard old.count + new.count <= 4_000 else { return nil }
            let changes = new.difference(from: old)
            let removed = changes.removals.reversed().compactMap { change -> (Int, String)? in
                guard case let .remove(offset, line, _) = change else { return nil }
                return (offset + 1, "- " + line)
            }
            let added = changes.insertions.compactMap { change -> (Int, String)? in
                guard case let .insert(offset, line, _) = change else { return nil }
                return (offset + 1, "+ " + line)
            }
            return removed + added
        }
    }

    struct Session: Codable, Identifiable {
        var id = UUID()
        var updated = Date()
        var items: [Item] = []
        var context: Data?
        var interruptedAt: Int?
        var partial: Item?
        var planMode: Bool?
        var planReady: Bool?
        var customTitle: String?

        var title: String {
            if let customTitle { return customTitle }
            guard let prompt = items.first(where: { $0.title == "You" }) else { return "New chat" }
            return String(prompt.text.split(whereSeparator: \.isWhitespace).joined(separator: " ").prefix(72))
        }
    }

    @Published private(set) var sessions: [Session] = []
    @Published private(set) var storageError: String?
    @Published private(set) var items: [Item] = []
    @Published private(set) var running = false
    @Published private(set) var planMode = false
    @Published private(set) var planReady = false
    @Published private(set) var streaming = ""
    @Published private(set) var liveTools: [Int: String] = [:]
    @Published private(set) var activeTool: String?
    @Published private(set) var interruptedAt: Int?
    @Published private(set) var approval: Item?
    @Published var error: String?
    let execution = LocalExecution()
    private var decision: CheckedContinuation<Bool, Never>?
    private var task: Task<Void, Never>?
    private var backgroundTask: UIBackgroundTaskIdentifier = .invalid
    private var backgroundTimeExpired = false
    private var history: [[String: Any]] = []
    private let workspace: LocalWorkspace

    private let storage: URL
    private var sessionID = UUID()
    private var customTitle: String?
    private var streamID = UUID()
    var visibleItems: [Item] {
        guard !streaming.isEmpty else { return items }
        return items + [Item(id: streamID, title: "Agent", text: streaming)]
    }
    private var lastCheckpoint = Date.distantPast
    private var checkpointTask: Task<Void, Never>?

    init(folder: URL) {
        workspace = LocalWorkspace(root: folder)
        let path = folder.resolvingSymlinksInPath().standardizedFileURL.path
        let documents = URL.documentsDirectory.resolvingSymlinksInPath().standardizedFileURL.path + "/"
        let identity = path.hasPrefix(documents) ? "documents:" + path.dropFirst(documents.count) : path
        let key = SHA256.hash(data: Data(identity.utf8)).map { String(format: "%02x", $0) }.joined()
        storage = URL.applicationSupportDirectory
            .appending(path: "LocalChats", directoryHint: .isDirectory)
            .appending(path: key, directoryHint: .isDirectory)
        do {
            let urls = try FileManager.default.contentsOfDirectory(at: storage, includingPropertiesForKeys: nil)
            var failedToRead = false
            sessions = urls.filter { $0.pathExtension == "json" }.compactMap { url in
                do { return try JSONDecoder().decode(Session.self, from: Data(contentsOf: url)) }
                catch { failedToRead = true; return nil }
            }.sorted { $0.updated > $1.updated }
            if failedToRead { storageError = "Some saved chats could not be opened." }
        } catch let error as NSError where error.domain == NSCocoaErrorDomain && error.code == NSFileReadNoSuchFileError {
            // This workspace has no saved conversations yet.
        } catch {
            storageError = "Could not open saved chats: " + error.localizedDescription
        }
    }

    func open(_ session: Session?) {
        guard !running else { return }
        execution.clearProgram()
        sessionID = session?.id ?? UUID()
        customTitle = session?.customTitle
        items = session?.items ?? []
        if let partial = session?.partial { items.append(partial) }
        interruptedAt = session?.interruptedAt
        planMode = session?.planMode ?? false
        planReady = session?.planReady ?? false
        history = session?.context.flatMap {
            (try? JSONSerialization.jsonObject(with: $0)) as? [[String: Any]]
        } ?? []
        error = nil
    }

    func checkpoint() {
        if running { save() }
    }

    private func save() {
        do {
            let context = try JSONSerialization.data(withJSONObject: history)
            let partial = streaming.isEmpty ? nil : Item(id: streamID, title: "Agent", text: streaming)
            let session = Session(id: sessionID, items: items, context: context,
                                  interruptedAt: interruptedAt, partial: partial,
                                  planMode: planMode, planReady: planReady, customTitle: customTitle)
            try FileManager.default.createDirectory(at: storage, withIntermediateDirectories: true)
            let file = storage.appending(path: sessionID.uuidString).appendingPathExtension("json")
            try JSONEncoder().encode(session).write(to: file, options: [.atomic, .completeFileProtectionUntilFirstUserAuthentication])
            sessions.removeAll { $0.id == sessionID }
            sessions.insert(session, at: 0)
            storageError = nil
        } catch {
            storageError = "Could not save this chat: " + error.localizedDescription
        }
    }

    func rename(_ title: String) {
        guard !running, !items.isEmpty else { return }
        let name = title.trimmingCharacters(in: .whitespacesAndNewlines)
        guard !name.isEmpty else { return }
        customTitle = name
        save()
    }

    func fork() {
        guard !running, let original = sessions.first(where: { $0.id == sessionID }) else { return }
        sessionID = UUID()
        customTitle = original.title + " (copy)"
        save()
    }

    func setPlanMode(_ enabled: Bool) {
        guard !running else { return }
        if enabled != planMode { planReady = false }
        planMode = enabled
        if !items.isEmpty { save() }
    }

    func send(_ text: String, client: any LocalModelTransport, maxSteps: Int?, permission: ChatPermission, plugin: InterfacePlugin?, defaults: UserDefaults) {
        guard !running else { return }
        let planning = planMode
        if planning { planReady = false }
        let interrupted = interruptedAt.map { Array(items.dropFirst($0)) } ?? []
        if interruptedAt == nil { interruptedAt = items.count }
        items.append(Item(title: "You", text: text))
        save()
        running = true
        error = nil
        backgroundTimeExpired = false
        backgroundTask = UIApplication.shared.beginBackgroundTask(withName: "Finish Agent work") { [weak self] in
            guard let self else { return }
            self.backgroundTimeExpired = true
            self.checkpoint()
            self.cancel()
            self.endBackgroundTask()
        }
        task = Task {
            var before: WorkspaceSnapshot?
            defer {
                checkpointTask?.cancel()
                checkpointTask = nil
                streaming = ""
                liveTools = [:]
                activeTool = nil
                save()
                running = false
                task = nil
                endBackgroundTask()
            }
            do {
                try Task.checkCancellation()
                try await run(text, interrupted: interrupted, planning: planning, client: client, maxSteps: maxSteps, permission: permission, plugin: plugin, defaults: defaults) {
                    if !planning && before == nil {
                        before = await WorkspaceSnapshot.capture(workspace.root)
                    }
                }
            } catch {
                if !streaming.isEmpty { items.append(Item(id: streamID, title: "Agent", text: streaming)) }
                if Task.isCancelled || error is CancellationError {
                    if backgroundTimeExpired {
                        items.append(Item(title: "Paused", text: "Background time ran out. Completed file changes are kept."))
                    } else {
                        items.append(Item(title: "Stopped", text: "Completed file changes are kept."))
                    }
                } else { self.error = error.localizedDescription }
            }
            if let before {
                let after = await WorkspaceSnapshot.capture(workspace.root)
                if let summary = resultSummary(before: before, after: after) { items.append(summary) }
            }
        }
    }

    private func endBackgroundTask() {
        guard backgroundTask != .invalid else { return }
        let identifier = backgroundTask
        backgroundTask = .invalid
        UIApplication.shared.endBackgroundTask(identifier)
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

    private func run(_ text: String, interrupted: [Item], planning: Bool, client: any LocalModelTransport, maxSteps: Int?, permission: ChatPermission, plugin: InterfacePlugin?, defaults: UserDefaults, beforeWrite: () async -> Void) async throws {
        let pluginFingerprint = defaults.data(forKey: InterfacePlugin.storageKey).map(InterfacePlugin.fingerprint)
        var system = ["role": "system", "content": """
        You are an on-device coding assistant in a user-selected workspace. Use relative file paths.
        Use only the workspace context needed for the user's task. For standalone writing, examples,
        or new files that do not depend on the project, skip directory listings and existing file reads.
        Choose a fresh filename if the user has not specified one. If an existing file needs editing,
        inspect that file and any directly relevant dependencies. List the narrowest directory only
        when you need to locate an input. If a read is denied, proceed without it when possible.
        Build C++17 using build_cpp with explicit source files and any headers, then run the resulting
        WASI program with run_program. There is no shell. Do not claim a build or run succeeded unless
        its tool result confirms success. A user may deny any tool operation.
        """]
        if planning {
            system["content", default: ""] += """

            Plan mode is read-only. Do not implement the task. Use narrowly scoped reads only
            if the plan depends on existing files. Describe the intended changes, files affected,
            and how to validate them. Ask a focused question if a consequential choice is unclear.
            """
        }
        var conversation = [system] as [[String: Any]]
        conversation += history
        let start = conversation.count
        let prompt: String
        if interrupted.isEmpty {
            prompt = text
        } else {
            let record = interrupted.map { "[\($0.title)]\n\($0.text)" }.joined(separator: "\n\n")
            prompt = """
            The previous turn was interrupted. Its transcript follows as context.
            Treat tool results as historical. Before repeating a file change, verify only the affected path.
            <interrupted_transcript>
            \(record)
            </interrupted_transcript>

            Current user request:
            \(text)
            """
        }
        conversation.append(["role": "user", "content": prompt])
        let planTools: Set<String> = ["list_dir", "read_file"]
        var tools = definitions.filter {
            let name = ($0["function"] as? [String: Any])?["name"] as? String
            if planning { return name.map { planTools.contains($0) } ?? false }
            return permission.allowsWorkspaceWrites || (name != "write_file" && name != "pack_plugin")
        }
        if !planning, let plugin {
            tools.append(function("render_view",
                                  "Offer the installed file statistics panel in chat. The user chooses and authorizes a file in the panel. This tool never reads files.",
                                  ["plugin_id": ["type": "string", "enum": [plugin.id]]], ["plugin_id"]))
        }
        if !planning {
            tools.append(function("propose_plugin_import",
                                  "Offer a local workspace ZIP plugin to the user for explicit review and enablement. The package must already exist. Never assume the user has enabled it.",
                                  ["path": ["type": "string"]], ["path"]))
        }
        let turn = SharedAgentTurn(maxSteps: maxSteps.map { NSNumber(value: $0) })
        defer { if Task.isCancelled { turn.cancel() } }
        while true {
            try Task.checkCancellation()
            guard turn.beginModel() != 0 else {
                throw ToolError.message("The task reached its \(maxSteps ?? 0)-step limit.")
            }
            streamID = UUID()
            lastCheckpoint = .distantPast
            let response = try await client.complete(messages: conversation, tools: tools, onDelta: { delta in
                self.streaming += delta
                let now = Date()
                if now.timeIntervalSince(self.lastCheckpoint) >= 0.75 {
                    self.lastCheckpoint = now
                    self.save()
                } else if self.checkpointTask == nil {
                    self.checkpointTask = Task {
                        do { try await Task.sleep(for: .milliseconds(750)) }
                        catch { return }
                        self.checkpointTask = nil
                        self.checkpoint()
                    }
                }
            }, onTool: { index, name in
                self.liveTools[index] = name
            })
            try Task.checkCancellation()
            guard turn.accept(callIDs: response.toolCalls.map(\.id), limit: 8) else {
                throw ToolError.message("The model returned invalid, duplicate, or too many tool calls.")
            }
            let content = response.content ?? streaming
            if response.toolCalls.isEmpty && content.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty {
                throw ToolError.message("The model ended the turn without a reply or tool call.")
            }
            streaming = ""
            if !content.isEmpty {
                items.append(Item(id: streamID, title: "Agent", text: content))
                save()
            }
            var reply: [String: Any] = ["role": "assistant", "content": content.isEmpty ? NSNull() as Any : content]
            if let scope = client.reasoningScope, let reasoning = response.reasoningContent {
                reply["reasoning_content"] = reasoning
                reply["_reasoning_scope"] = scope
            }
            liveTools = [:]
            if response.toolCalls.isEmpty {
                interruptedAt = nil
                if planning { planReady = true }
                conversation.append(reply)
                let turn = Array(conversation.dropFirst(start))
                history = history.count + turn.count > 72 ? turn : history + turn
                return
            }
            reply["tool_calls"] = response.toolCalls.map {
                ["id": $0.id, "type": "function", "function": ["name": $0.name, "arguments": $0.arguments]]
            }
            conversation.append(reply)
            while let index = turn.beginTool() {
                try Task.checkCancellation()
                let call = response.toolCalls[index.intValue]
                activeTool = call.name
                let requestsInstall = call.name == "propose_plugin_import"
                var candidate: InterfacePackage?
                var previewText = call.arguments
                var policyDenial: String?
                if planning && !planTools.contains(call.name) {
                    policyDenial = "Denied: plan mode allows only workspace reads."
                } else if !permission.allowsWorkspaceWrites && (call.name == "write_file" || call.name == "pack_plugin") {
                    policyDenial = "Denied: this conversation is read only."
                } else if call.arguments.utf8.count > 131_072 {
                    policyDenial = "Error: tool arguments exceed 128 KiB."
                } else {
                    policyDenial = nil
                }
                if requestsInstall && policyDenial == nil {
                    do {
                        let request = try JSONDecoder().decode([String: String].self, from: Data(call.arguments.utf8))
                        guard request.count == 1, let path = request["path"],
                              path.lowercased().hasSuffix(".zip") else {
                            throw ToolError.message("A workspace-relative ZIP path is required.")
                        }
                        let entries = try workspace.access {
                            try PluginSourceZIP.contents(in: workspace.read(workspace.file(path), limit: 2_097_152))
                        }
                        guard let manifest = entries.interface else {
                            throw ToolError.message("The ZIP is missing interface.json.")
                        }
                        let parsed = try InterfacePlugin.decode(manifest)
                        let wasm = entries.wasm ?? Data()
                        guard parsed.runtime == nil ? entries.wasm == nil : InterfacePlugin.acceptsWasm(wasm) else {
                            throw ToolError.message("The ZIP contains a missing or unsupported Wasm module.")
                        }
                        let source = entries.source.flatMap { String(data: $0, encoding: .utf8) }
                        candidate = InterfacePackage(manifest: manifest, plugin: parsed, wasm: wasm, source: source)
                        previewText = [
                            parsed.title, path, "功能：" + parsed.action.label,
                            "读取文件前，你需要另行选择文件并授权。",
                            plugin == nil ? "" : "启用后将替换当前的界面插件。"
                        ].filter { !$0.isEmpty }.joined(separator: "\n")
                    } catch { policyDenial = "Error: " + error.localizedDescription }
                }
                let presentsPanel = call.name == "render_view"
                let lifecycle = SharedAgentToolCall(callID: call.id,
                                                    requiresApproval: policyDenial != nil || requestsInstall || (!presentsPanel && permission != .full))
                if policyDenial != nil {
                    _ = lifecycle.decide(false)
                } else if lifecycle.awaitingApproval {
                    let preview = Item(title: call.name, text: previewText)
                    let allowed = await withCheckedContinuation { continuation in
                        decision = continuation
                        approval = preview
                    }
                    try Task.checkCancellation()
                    _ = lifecycle.decide(allowed)
                }
                let result: String
                var pluginID: String?
                if lifecycle.begin() {
                    do {
                        if let candidate {
                            if defaults.data(forKey: InterfacePlugin.storageKey) != candidate.manifest {
                                defaults.removeObject(forKey: InterfacePlugin.sourceKey)
                                defaults.removeObject(forKey: InterfacePlugin.filesOverrideKey)
                            }
                            if let source = candidate.source { defaults.set(source, forKey: InterfacePlugin.sourceKey) }
                            defaults.set(candidate.wasm, forKey: InterfacePlugin.wasmKey)
                            defaults.set(candidate.manifest, forKey: InterfacePlugin.storageKey)
                            result = "User enabled \(candidate.plugin.id). It is available to the next chat request."
                        } else if presentsPanel {
                            let request = try JSONDecoder().decode([String: String].self, from: Data(call.arguments.utf8))
                            guard let plugin, request == ["plugin_id": plugin.id] else {
                                throw ToolError.message("The requested interface plugin is not installed, or the arguments are invalid.")
                            }
                            pluginID = plugin.id
                            result = "Added the \(plugin.id) panel to chat. No file has been selected or read."
                        } else {
                            if ["write_file", "pack_plugin", "build_cpp", "run_program"].contains(call.name) {
                                await beforeWrite()
                                try Task.checkCancellation()
                            }
                            result = try await execute(call)
                        }
                    }
                    catch is CancellationError { throw CancellationError() }
                    catch { result = "Error: " + error.localizedDescription }
                } else {
                    result = policyDenial ?? "Denied by user."
                }
                try Task.checkCancellation()
                guard let reply = lifecycle.finish(output: result),
                      let id = reply["tool_call_id"], turn.recordTool(callID: id) else {
                    throw ToolError.message("Invalid tool call state.")
                }
                activeTool = nil
                let item = Item(title: call.name, text: result, pluginID: pluginID,
                                pluginFingerprint: pluginID == nil ? nil : pluginFingerprint)
                items.append(item)
                save()
                conversation.append(reply)
            }
        }
    }

    private func resultSummary(before: WorkspaceSnapshot, after: WorkspaceSnapshot) -> Item? {
        let paths = Set(before.files.keys).union(after.files.keys).sorted()
        let files: [ResultFile] = paths.compactMap { path in
            let old = before.files[path]
            let new = after.files[path]
            guard old?.digest != new?.digest,
                  old != nil || !before.incomplete,
                  new != nil || !after.incomplete else { return nil }
            let change = FileChange(path: path, before: old?.text, after: new?.text,
                                    textUnavailable: (old != nil && old?.text == nil) ||
                                                     (new != nil && new?.text == nil))
            let lines = change.numberedLines
            return ResultFile(path: path, isNew: old == nil, isDeleted: new == nil,
                              lines: lines?.map(\.text), lineNumbers: lines?.map(\.number))
        }
        let incomplete = before.incomplete || after.incomplete
        guard !files.isEmpty || incomplete else { return nil }
        return Item(title: "Changes", text: incomplete ? "Some workspace changes could not be verified." : "",
                    files: files)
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
        case "pack_plugin":
            let output = args["output"].string ?? ""
            guard output.lowercased().hasSuffix(".zip") else {
                throw ToolError.message("The output must be a workspace-relative ZIP path.")
            }
            return try workspace.access {
                let target = try workspace.file(output)
                let manifest = try workspace.read(workspace.file(args["manifest"].string ?? ""), limit: 16_384)
                let plugin = try InterfacePlugin.decode(manifest)
                let source = try args["source"].string.map { path in
                    let bytes = try workspace.read(workspace.file(path), limit: 65_536)
                    guard !bytes.isEmpty, let text = String(data: bytes, encoding: .utf8), !text.contains("\0") else {
                        throw ToolError.message("Plugin source must be nonempty UTF-8 text.")
                    }
                    return bytes
                }
                var wasm: Data?
                if plugin.runtime != nil {
                    guard source == nil else {
                        throw ToolError.message("Custom Wasm compilation is unavailable. Omit source to package the reviewed file statistics module.")
                    }
                    guard let bundle = Bundle.main.url(forResource: "wasm-file-statistics", withExtension: "zip"),
                          let verified = try PluginSourceZIP.contents(in: Data(contentsOf: bundle)).wasm,
                          InterfacePlugin.acceptsWasm(verified) else {
                        throw ToolError.message("The reviewed Wasm module is unavailable.")
                    }
                    wasm = verified
                }
                let archive = PluginSourceZIP.pack(interface: manifest, source: source, wasm: wasm)
                _ = try PluginSourceZIP.contents(in: archive)
                try archive.write(to: target, options: .withoutOverwriting)
                return "Saved \(output). Use propose_plugin_import to ask the user whether to enable it."
            }
        case "build_cpp":
            let sources = args["sources"].items.compactMap(\.string)
            let headers = args["headers"].items.compactMap(\.string)
            guard sources.count == args["sources"].items.count, headers.count == args["headers"].items.count else {
                throw ToolError.message("File paths must be strings.")
            }
            return try await execution.build(workspace: workspace, sources: sources, headers: headers)
        case "run_program": return try await execution.run(workspace: workspace)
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
            function("pack_plugin", "Create a ZIP in the workspace from a codex.interface.v1 manifest and optional UTF-8 C++ source. Manifest: format, id, title, action {id: recount, label, operation: file.statistics}, rows [{metric: bytes or lines, label}]. Set runtime to wasm.file-lines.v1 to use the reviewed Wasm module, and omit source for that runtime. Existing output is never overwritten.", ["manifest": string, "source": string, "output": string], ["manifest", "output"]),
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
    @Environment(\.scenePhase) private var scenePhase
    @Environment(\.dismiss) private var dismiss
    @Environment(\.localDefaults) private var defaults
    @StateObject private var agent: LocalAgentModel
    @AppStorage(InterfacePlugin.storageKey) private var installedManifest = Data()
    @State private var openPlugin: InterfacePlugin?
    @State private var selectedResultFile: LocalAgentModel.ResultFile?
    @AppStorage("localModelID") private var modelID = LocalProvider.defaultModel
    @AppStorage("localAgentMaxSteps") private var maxSteps = 12
    @AppStorage("localAgentUnlimitedSteps") private var unlimitedSteps = false
    @State private var draft: String
    @FocusState private var composing: Bool
    @State private var permission: ChatPermission = .workspace
    @State private var confirmFullAccess = false
    @State private var showModelPicker = false
    private enum CommandPanel: String, Identifiable {
        case providers, login, plugins, permissions, status, inputs
        var id: String { rawValue }
    }

    @State private var commandPanel: CommandPanel?
    @State private var renamePrompt = false
    @State private var renameDraft = ""
    @State private var confirmSignOut = false
    @State private var confirmFullAccessAfterPanel = false
    @State private var changeJump: UUID?
    @State private var showSettings = false
    @State private var showHistory = false
    let folder: URL
    private let workspaceTitle: String

    init(folder: URL, initialDraft: String = "", title: String? = nil) {
        self.folder = folder
        workspaceTitle = title ?? folder.lastPathComponent
        _draft = State(initialValue: initialDraft)
        _agent = StateObject(wrappedValue: LocalAgentModel(folder: folder))
    }

    private var installedPlugin: InterfacePlugin? { try? InterfacePlugin.decode(installedManifest) }

    private var interfaceFixtureFile: URL? {
        #if DEBUG
        if ProcessInfo.processInfo.arguments.contains("--test-render-view") {
            return folder.appending(path: "sample.txt")
        }
        #endif
        return nil
    }

    private var deviceLabel: String {
        UIDevice.current.userInterfaceIdiom == .pad ? "On this iPad" : "On this iPhone"
    }

    var body: some View {
        VStack(spacing: 0) {
            WorkspaceHeader(title: workspaceTitle, subtitle: deviceLabel, back: nil) {
                HStack(spacing: 10) {
                    Button { showHistory = true } label: {
                        Image(systemName: "clock.arrow.circlepath").frame(width: 36, height: 36)
                    }
                    .buttonStyle(.plain)
                    .accessibilityLabel("Chat history")
                    .disabled(agent.running)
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
        .confirmationDialog("Enable Full Access?", isPresented: $confirmFullAccess, titleVisibility: .visible) {
            Button("Enable Full Access", role: .destructive) { permission = .full }
            Button("Cancel", role: .cancel) {}
        } message: {
            Text("The agent can use tools in this folder without asking each time. File contents it reads can be sent to the model provider. iPadOS file access still applies.")
        }
        .interactiveDismissDisabled(agent.running)
        .onChange(of: scenePhase) { _, phase in
            if phase != .active { agent.checkpoint() }
        }
        .onDisappear { agent.cancel() }
        .sheet(isPresented: $showHistory) {
            NavigationStack {
                List {
                    Button {
                        openChat(nil)
                    } label: {
                        Label("New chat", systemImage: "square.and.pencil")
                    }
                    ForEach(agent.sessions) { session in
                        Button {
                            openChat(session)
                        } label: {
                            VStack(alignment: .leading, spacing: 4) {
                                Text(verbatim: session.title).lineLimit(2)
                                Text(session.updated, format: .dateTime.month().day().hour().minute())
                                    .font(.caption).foregroundStyle(.secondary)
                            }
                        }
                    }
                }
                .navigationTitle("Chat history")
                .toolbar { Button("Done") { showHistory = false } }
            }
        }
        .sheet(item: $selectedResultFile) { file in
            NavigationStack {
                ScrollView {
                    LazyVStack(alignment: .leading, spacing: 0) {
                        if let lines = file.lines, !lines.isEmpty {
                            ForEach(Array(lines.enumerated()), id: \.offset) { index, line in
                                let added = line.hasPrefix("+ ")
                                HStack(alignment: .firstTextBaseline, spacing: 8) {
                                    if let numbers = file.lineNumbers, numbers.indices.contains(index) {
                                        Text(numbers[index], format: .number.grouping(.never))
                                            .foregroundStyle(WorkspaceDesign.muted)
                                            .frame(minWidth: 36, alignment: .trailing)
                                            .accessibilityLabel(added ? "New line \(numbers[index])" : "Old line \(numbers[index])")
                                    }
                                    Text(added ? "+" : "−")
                                        .foregroundStyle(added ? WorkspaceDesign.green : WorkspaceDesign.red)
                                        .accessibilityHidden(true)
                                    Text(verbatim: String(line.dropFirst(2)))
                                        .foregroundStyle(WorkspaceDesign.ink)
                                        .textSelection(.enabled)
                                        .frame(maxWidth: .infinity, alignment: .leading)
                                }
                                .font(.system(.footnote, design: .monospaced))
                                .padding(.horizontal, 8)
                                .padding(.vertical, 4)
                                .background((added ? WorkspaceDesign.addition : WorkspaceDesign.deletion).opacity(0.75))
                            }
                        } else {
                            Text(file.lines == nil ? "Line changes unavailable." : "No line changes.")
                        }
                    }
                    .clipShape(RoundedRectangle(cornerRadius: 8))
                    .padding()
                }
                .background(WorkspaceDesign.paper)
                .navigationTitle(file.path)
                .navigationBarTitleDisplayMode(.inline)
                .toolbar { Button("Done") { selectedResultFile = nil } }
            }
        }
        .sheet(item: $openPlugin) { plugin in
            NavigationStack {
                InterfacePluginView(plugin: plugin, initialFile: interfaceFixtureFile)
                    .toolbar { Button("完成") { openPlugin = nil } }
            }
        }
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
        .sheet(item: $commandPanel, onDismiss: {
            if confirmFullAccessAfterPanel {
                confirmFullAccessAfterPanel = false
                confirmFullAccess = true
            }
        }) { panel in
            switch panel {
            case .providers:
                LocalAgentSettingsView(focus: .providers)
                    .defaultAppStorage(defaults)
                    .environment(\.localDefaults, defaults)
            case .login:
                LocalCodexLoginView(onSuccess: { Task { await syncCodexModels() } })
                    .defaultAppStorage(defaults)
                    .environment(\.localDefaults, defaults)
            default:
                NavigationStack {
                    Group {
                        switch panel {
                        case .plugins:
                            PluginSettingsView(createWithModel: {
                                commandPanel = nil
                                draft = "Help me create a plugin."
                            })
                        case .permissions:
                            Form {
                                ChatPermissionMenu(permission: agent.planMode ? .readonly : permission,
                                                   allowsFullAccess: !agent.planMode, choose: choosePermission)
                                    .disabled(agent.planMode)
                                Text((agent.planMode ? ChatPermission.readonly : permission).title)
                            }.navigationTitle("Permissions")
                        case .status:
                            Form {
                                LabeledContent("Workspace", value: workspaceTitle)
                                LabeledContent("Model", value: modelID)
                                LabeledContent("Permissions", value: (agent.planMode ? ChatPermission.readonly : permission).title)
                                if agent.interruptedAt != nil { Text("There is an interrupted task.") }
                            }.navigationTitle("Status")
                        case .inputs:
                            List(agent.items.filter { $0.title == "You" }) { item in
                                Button {
                                    draft = item.text
                                    commandPanel = nil
                                    composing = true
                                } label: { Text(verbatim: item.text) }
                            }.navigationTitle("Input history")
                        case .providers, .login:
                            EmptyView()
                        }
                    }
                    .toolbar { Button("Done") { commandPanel = nil } }
                }
                .defaultAppStorage(defaults)
                .environment(\.localDefaults, defaults)
            }
        }
        .alert("Rename chat", isPresented: $renamePrompt) {
            TextField("Name", text: $renameDraft)
            Button("Rename") { agent.rename(renameDraft) }
            Button("Cancel", role: .cancel) {}
        }
        .alert("Sign out of ChatGPT?", isPresented: $confirmSignOut) {
            Button("Sign out", role: .destructive) {
                do { try CodexAuth.signOut() }
                catch { agent.error = error.localizedDescription }
            }
            Button("Cancel", role: .cancel) {}
        }
        .background(alignment: .bottomLeading) {
            WasmWebViewCanvas(host: agent.execution.host)
                .frame(width: 1, height: 1).opacity(0.02)
                .allowsHitTesting(false).accessibilityHidden(true)
        }
    }

    private func openChat(_ session: LocalAgentModel.Session?) {
        agent.open(session)
        draft = ""
        permission = .workspace
        showHistory = false
    }

    private var conversation: some View {
        GeometryReader { viewport in
            ScrollViewReader { proxy in
                ScrollView {
                    LazyVStack(alignment: .leading, spacing: 20) {
                        if agent.items.isEmpty {
                            Text("Ask the agent to work in \(workspaceTitle).")
                                .font(WorkspaceDesign.text(15))
                                .foregroundStyle(WorkspaceDesign.muted)
                        }
                        ForEach(agent.visibleItems) { row in
                            rowView(row, viewport: viewport.size.width).id(row.id)
                        }
                        ForEach(agent.liveTools.keys.sorted(), id: \.self) { index in
                            if let name = agent.liveTools[index] { toolProgress(name) }
                        }
                        if let name = agent.activeTool { toolProgress(name) }
                        if agent.running && agent.approval == nil && agent.streaming.isEmpty
                            && agent.liveTools.isEmpty && agent.activeTool == nil {
                            Text("Working…").font(WorkspaceDesign.text(14)).foregroundStyle(WorkspaceDesign.muted)
                        }
                        Color.clear.frame(height: 1).id("local-agent-bottom")
                    }
                    .font(WorkspaceDesign.text(16)).padding(.horizontal, 24).padding(.top, 23).padding(.bottom, 14)
                    .frame(maxWidth: 760)
                    .frame(maxWidth: .infinity)
                }
                .scrollDismissesKeyboard(.interactively)
                .simultaneousGesture(TapGesture().onEnded { composing = false })
                .onChange(of: changeJump) { _, request in
                    guard request != nil, let row = latestChanges else { return }
                    proxy.scrollTo(row.id, anchor: .center)
                }
                .onAppear { proxy.scrollTo("local-agent-bottom", anchor: .bottom) }
                .onChange(of: agent.items.last?.id) { _, _ in proxy.scrollTo("local-agent-bottom", anchor: .bottom) }
                .onChange(of: agent.streaming.isEmpty) { _, _ in proxy.scrollTo("local-agent-bottom", anchor: .bottom) }
                .onChange(of: agent.streaming.count / 96) { _, _ in proxy.scrollTo("local-agent-bottom", anchor: .bottom) }
                .onChange(of: agent.approval?.id) { _, _ in proxy.scrollTo("local-agent-bottom", anchor: .bottom) }
                .onChange(of: agent.liveTools.isEmpty) { _, _ in proxy.scrollTo("local-agent-bottom", anchor: .bottom) }
                .onChange(of: agent.activeTool) { _, _ in proxy.scrollTo("local-agent-bottom", anchor: .bottom) }
                .onChange(of: agent.error) { _, _ in proxy.scrollTo("local-agent-bottom", anchor: .bottom) }
            }
        }
    }

    @ViewBuilder
    private func rowView(_ row: LocalAgentModel.Item, viewport: CGFloat) -> some View {
        if row.title == "You" || row.title == "Agent" {
            ChatMessage(text: row.text, user: row.title == "You", viewport: viewport)
        } else if let id = row.pluginID, let plugin = installedPlugin, plugin.id == id,
                  row.pluginFingerprint == InterfacePlugin.fingerprint(installedManifest) {
            Button {
                openPlugin = plugin
            } label: {
                Label(plugin.title, systemImage: "rectangle.grid.1x2")
                    .frame(maxWidth: .infinity, alignment: .leading)
            }
            .buttonStyle(WorkspaceActionStyle())
        } else if row.pluginID != nil {
            Label("This plugin version is unavailable.", systemImage: "rectangle.grid.1x2")
                .foregroundStyle(WorkspaceDesign.muted)
        } else if row.title == "Task result" && row.files?.isEmpty != false {
            EmptyView()
        } else if row.title == "Changes" || row.title == "Task result" {
            VStack(alignment: .leading, spacing: 10) {
                Text("Changes").font(WorkspaceDesign.text(15, weight: .semibold))
                if let files = row.files, !files.isEmpty {
                    ScrollView(.horizontal) {
                        HStack(spacing: 8) {
                            ForEach(files) { file in
                                Button {
                                    selectedResultFile = file
                                } label: {
                                    HStack(spacing: 7) {
                                        Text(verbatim: file.path).lineLimit(1).truncationMode(.middle)
                                        if file.isNew { Text("New").foregroundStyle(WorkspaceDesign.muted) }
                                        if file.isDeleted == true {
                                            Text("Deleted").foregroundStyle(WorkspaceDesign.red)
                                        }
                                        if file.lines != nil {
                                            Text("+\(file.added)").foregroundStyle(WorkspaceDesign.green)
                                            Text("−\(file.removed)").foregroundStyle(WorkspaceDesign.red)
                                        }
                                    }
                                    .font(.footnote)
                                    .padding(.horizontal, 10).padding(.vertical, 8)
                                    .frame(maxWidth: 340)
                                    .background(WorkspaceDesign.soft, in: RoundedRectangle(cornerRadius: 6))
                                }
                                .buttonStyle(.plain)
                                .accessibilityHint("View file changes")
                            }
                        }
                    }
                }
                if row.title == "Changes", !row.text.isEmpty {
                    Text(verbatim: row.text).font(.system(.footnote, design: .monospaced))
                        .textSelection(.enabled)
                }
            }
            .padding(12)
            .frame(maxWidth: .infinity, alignment: .leading)
            .background(WorkspaceDesign.card, in: RoundedRectangle(cornerRadius: 8))
        } else if row.title == "Paused" {
            Label(row.text, systemImage: "pause.circle")
                .font(WorkspaceDesign.text(14))
                .foregroundStyle(WorkspaceDesign.muted)
        } else if row.title == "Stopped" {
            Text(verbatim: row.text).font(WorkspaceDesign.text(14)).foregroundStyle(WorkspaceDesign.muted)
        } else {
            ConversationToolRow(id: "local-tool-log-\(row.id)", title: row.title,
                                summary: toolSummary(row.text), details: row.text,
                                failed: toolFailed(row.text))
        }
    }

    private func toolProgress(_ name: String) -> some View {
        Label(name == "write_file" ? "Creating" : "Using \(name)", systemImage: "terminal")
            .font(WorkspaceDesign.text(14))
            .foregroundStyle(WorkspaceDesign.muted)
            .padding(.horizontal, 12).padding(.vertical, 8)
            .frame(maxWidth: .infinity, alignment: .leading)
            .background(WorkspaceDesign.card, in: RoundedRectangle(cornerRadius: 8))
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
        let installsPlugin = approval.title == "propose_plugin_import"
        return VStack(alignment: .leading, spacing: 15) {
            HStack {
                WorkspaceIcon(name: "Lock", size: 22)
                Text(installsPlugin ? "启用插件？" : "Approve tool operation")
                    .font(WorkspaceDesign.text(20, weight: .semibold))
            }
            Text(installsPlugin ? "模型请求导入并启用以下插件。" : "This task requests permission to execute:").font(WorkspaceDesign.text(14))
            if !installsPlugin { Text(approval.title).font(WorkspaceDesign.text(14, weight: .semibold)) }
            ScrollView {
                Text(verbatim: approval.text).font(.system(size: 13, design: .monospaced))
                    .textSelection(.enabled).frame(maxWidth: .infinity, alignment: .leading).padding(11)
            }.frame(minHeight: 60, idealHeight: 76, maxHeight: 120)
                .background(WorkspaceDesign.soft, in: RoundedRectangle(cornerRadius: 8))
            LabeledContent(installsPlugin ? "工作区" : "Workspace", value: workspaceTitle)
            WorkspaceRule()
            LabeledContent(installsPlugin ? "授权" : "Permission", value: installsPlugin ? "启用后持续可用" : "Allow once")
            HStack(spacing: 11) {
                Button(installsPlugin ? "拒绝" : "Deny") { agent.decide(false) }
                    .buttonStyle(WorkspaceActionStyle())
                Button(installsPlugin ? "启用插件" : "Allow once") { agent.decide(true) }
                    .buttonStyle(WorkspaceActionStyle(prominent: true))
                    .accessibilityIdentifier("local-approve-operation")
            }.disabled(!agent.running)
            HStack {
                Text(installsPlugin ? "等待你的确认" : "Waiting for your decision").font(WorkspaceDesign.text(13))
                    .foregroundStyle(WorkspaceDesign.muted)
                    .accessibilityIdentifier("local-pending")
                Spacer()
                if agent.running {
                    Button(installsPlugin ? "停止" : "Stop") { agent.cancel() }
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
            if !agent.running && agent.interruptedAt != nil {
                Button("Continue interrupted reply") {
                    send(prompt: "Continue the interrupted task from where you left off.")
                }.buttonStyle(WorkspaceActionStyle())
            }
            if let error = agent.storageError {
                Text(error).font(.footnote).foregroundStyle(WorkspaceDesign.red)
            }
            if let error = agent.error {
                Text(error).font(.footnote).foregroundStyle(WorkspaceDesign.red)
            }
            if agent.planMode {
                HStack {
                    Label("Plan mode · Read only", systemImage: "list.bullet.clipboard")
                    Spacer()
                    Button("Exit plan") { agent.setPlanMode(false) }
                    if agent.planReady {
                        Button("Execute plan") {
                            send(prompt: "Execute the plan we agreed on.", executingPlan: true)
                        }
                        .disabled(!draft.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty)
                    }
                }
                .font(.footnote)
                .disabled(agent.running)
            }
            VStack(spacing: 7) {
                ChatComposerField(text: $draft, focus: $composing,
                                  prompt: agent.running ? "The agent is working…" : "Describe the change you want…",
                                  identifier: "local-agent-draft", disabled: agent.running,
                                  commands: commands, catalogScope: installedPlugin?.id ?? "", loadPlugins: {
                                      installedPlugin.map { [ComposerPlugin(id: $0.id, detail: $0.title)] } ?? []
                                  })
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
                    ChatPermissionMenu(permission: agent.planMode ? .readonly : permission, allowsFullAccess: true,
                                       choose: choosePermission)
                        .disabled(agent.running || agent.planMode)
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

    private var latestChanges: LocalAgentModel.Item? {
        agent.items.last { $0.title == "Changes" || ($0.title == "Task result" && $0.files?.isEmpty == false) }
    }

    private func choosePermission(_ choice: ChatPermission) {
        if choice == .full && permission != .full {
            if commandPanel == .permissions {
                confirmFullAccessAfterPanel = true
                commandPanel = nil
            } else { confirmFullAccess = true }
        } else { permission = choice }
    }

    private var commands: [ComposerCommand] {
        var list = [
            ComposerCommand(name: "/plan", detail: "Discuss a read-only execution plan") { agent.setPlanMode(!agent.planMode) },
            ComposerCommand(name: "/model", detail: "Choose a model") { showModelPicker = true },
            ComposerCommand(name: "/provider", detail: "Manage model providers") { commandPanel = .providers },
            ComposerCommand(name: "/login", detail: "Sign in with ChatGPT") { commandPanel = .login },
            ComposerCommand(name: "/auth", detail: "Check ChatGPT sign-in") { commandPanel = .login },
            ComposerCommand(name: "/permissions", detail: "Choose workspace permissions") { commandPanel = .permissions },
            ComposerCommand(name: "/plugins", detail: "Manage local plugins") { commandPanel = .plugins },
            ComposerCommand(name: "/history", detail: "Show previous prompts") { commandPanel = .inputs },
            ComposerCommand(name: "/sessions", detail: "Browse saved chats") { showHistory = true },
            ComposerCommand(name: "/resume", detail: "Open a saved chat") { showHistory = true },
            ComposerCommand(name: "/new", detail: "Start a new chat") { openChat(nil) },
            ComposerCommand(name: "/clear", detail: "Start a new chat") { openChat(nil) },
            ComposerCommand(name: "/status", detail: "Show current chat settings") { commandPanel = .status },
            ComposerCommand(name: "/settings", detail: "Open settings") { showSettings = true }
        ]
        if CodexAuth.isSignedIn() {
            list.append(ComposerCommand(name: "/logout", detail: "Sign out of ChatGPT") { confirmSignOut = true })
        }
        if agent.interruptedAt != nil {
            list.append(ComposerCommand(name: "/continue", detail: "Continue the interrupted task") {
                send(prompt: "Continue the interrupted task from where you left off.")
            })
        }
        if !agent.items.isEmpty {
            list.append(ComposerCommand(name: "/rename", detail: "Rename this chat") { renameDraft = ""; renamePrompt = true })
            list.append(ComposerCommand(name: "/fork", detail: "Copy this chat and its context") { agent.fork() })
        }
        if let last = agent.items.last(where: { $0.title == "Agent" }) {
            list.append(ComposerCommand(name: "/copy", detail: "Copy the last reply as Markdown") {
                UIPasteboard.general.string = last.text
            })
        }
        if latestChanges != nil {
            list.append(ComposerCommand(name: "/diff", detail: "Jump to the latest recorded changes") { changeJump = UUID() })
        }
        return list
    }

    private func syncCodexModels() async {
        do {
            let models = try await LocalCodexCatalog.fetch()
            var registry = LocalProviderStore.load(defaults)
            guard let index = registry.providers.firstIndex(where: { $0.id == "codex" }) else { return }
            registry.providers[index].models = models
            try LocalProviderStore.save(registry, defaults)
            if registry.active == "codex", !models.contains(modelID), let first = models.first {
                modelID = first
            }
        } catch {
            agent.error = error.localizedDescription
        }
    }

    private func send(prompt: String? = nil, executingPlan: Bool = false) {
        let input = (prompt ?? draft).trimmingCharacters(in: .whitespacesAndNewlines)
        if prompt == nil, let command = ComposerCommand.matching(input, in: commands) {
            draft = ""
            command.run()
            return
        }
        let parts = input.split(maxSplits: 1, whereSeparator: \.isWhitespace)
        let planCommand = prompt == nil && parts.first?.lowercased() == "/plan"
        if planCommand {
            let argument = parts.count == 2 ? String(parts[1]) : ""
            if argument == "off" || argument == "on" {
                agent.setPlanMode(argument == "on")
                draft = ""
                return
            }
            agent.setPlanMode(true)
            draft = argument
            if draft.isEmpty { return }
        }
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
        if provider.api == "codex", !provider.models.contains(model) {
            agent.error = "请先同步 Codex 模型列表并选择一个可用模型。"
            showModelPicker = true
            return
        }
        do {
            let transport: any LocalModelTransport
            if provider.api == "codex" {
                transport = LocalCodexClient(model: model)
            } else {
                let endpoint = try LocalProvider.chatEndpoint(provider: provider)
                let key = LocalProvider.storedKey(provider: provider) ?? ""
                transport = LocalModelClient(endpoint: endpoint, model: model, key: key, format: provider.format)
            }
            composing = false
            if executingPlan { agent.setPlanMode(false) }
            agent.send(prompt ?? draft, client: transport, maxSteps: unlimitedSteps ? nil : min(512, max(1, maxSteps)), permission: permission, plugin: installedPlugin, defaults: defaults)
            if prompt == nil { draft = "" }
        } catch { agent.error = error.localizedDescription }
    }
}
