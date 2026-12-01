import SwiftUI

struct TeamSession: Identifiable {
    let id: String
    let title: String
}

struct TeamRow: Identifiable {
    let id: String
    let kind: String
    let text: String
    let details: String?
    var callID: String? = nil
    var output: String? = nil
}

struct TeamApproval: Identifiable, Equatable {
    let id: String
    let tool: String
    let arguments: String
}

struct TeamSnapshot {
    let session: String
    let busy: Bool
    let activeJobID: String?
    let model: String
    let permission: String
    let reasoning: String
    let sessions: [TeamSession]
    let rows: [TeamRow]
    let streaming: String
    let error: String
    let activity: String
    let approval: TeamApproval?
    let truncated: Bool

    init(_ data: JSONValue) throws {
        guard case .object(let fields) = data, fields["session_id"] != nil,
              case .bool(let busy) = data["busy"] else { throw TeamError.invalidResponse }
        session = data["session_id"].string ?? ""
        self.busy = busy
        activeJobID = data["active_job"].string
        model = data["model"].string ?? ""
        reasoning = data["reasoning"].string ?? ""
        permission = data["permission"].string ?? "workspace"
        sessions = data["sessions"].items.compactMap { row in
            guard let id = row["id"].string else { return nil }
            let title = row["title"].string ?? ""
            return TeamSession(id: id, title: title.isEmpty ? id : title)
        }
        let timeline = data["timeline"].items
        let messages = data["messages"].items
        // The server maintains optimistic "messages" before the journal receives a new turn.
        let tailUser = messages.last(where: { $0["role"].string == "user" })?["content"].string
        let journalUser = timeline.last(where: { $0["k"].string == "user" })?["text"].string
        var rows = (timeline.isEmpty ? messages : timeline).enumerated().compactMap { index, row -> TeamRow? in
            let id = row["row_key"].string ?? "fallback-\(index)"
            guard let kind = row["k"].string ?? row["role"].string else { return nil }
            switch kind {
            case "user", "assistant":
                return TeamRow(id: id, kind: kind, text: row["text"].string ?? row["content"].string ?? "", details: nil)
            case "tool":
                return TeamRow(id: id, kind: "tool", text: row["name"].string ?? "工具",
                               details: [row["args"].string, row["output"].string].compactMap { $0 }.joined(separator: "\n\n"),
                               callID: row["id"].string, output: row["output"].string)
            default: return nil
            }
        }
        if !timeline.isEmpty, busy, let tailUser, tailUser != journalUser {
            rows.append(TeamRow(id: "optimistic-user", kind: "user", text: tailUser, details: nil))
        }
        self.rows = rows
        streaming = data["draft"].string ?? ""
        error = data["error"].string ?? ""
        activity = data["model_activity"]["phase"].string ?? ""
        truncated = data["history_truncated"].bool
        if let token = data["pending"]["call_id"].string, !token.isEmpty {
            approval = TeamApproval(id: token, tool: data["pending"]["tool"].string ?? "工具",
                                    arguments: data["pending"]["arguments"].display)
        } else {
            approval = nil
        }
    }
}

struct TeamJob: Identifiable {
    let id: String
    let status: String
    let actor: String
    let error: String
    let requestedPlugin: String?
    let pluginSession: String?
    let pluginCall: (session: String, id: String, exitCode: Int)?

    init?(_ value: JSONValue, scope: TeamScope) {
        guard value["scope"].string == scope.rawValue, value["op"].string == "send",
              let id = value["id"].string, let status = value["status"].string else { return nil }
        self.id = id
        self.status = status
        actor = value["actor"].string ?? ""
        error = value["result"]["error"].string ?? ""
        requestedPlugin = value["requested_plugin"].string
        pluginSession = value["result"]["plugin_session_id"].string
        let call = value["result"]["plugin_call"]
        if call["plugin"].string == requestedPlugin, let session = call["session_id"].string,
           let id = call["call_id"].string, case .number(let code) = call["exit_code"],
           let exitCode = Int(exactly: code) {
            pluginCall = (session, id, exitCode)
        } else { pluginCall = nil }
    }

    var active: Bool { status == "queued" || status == "running" }
}

@MainActor
final class RemoteAgentModel: ObservableObject {
    @Published private(set) var endpoint: TeamEndpoint?
    @Published private(set) var servers: [TeamEndpoint] = []
    @Published private(set) var projects: [String] = []
    @Published private(set) var project: String?
    @Published private(set) var snapshot: TeamSnapshot?
    @Published private(set) var jobs: [TeamJob] = []
    @Published private(set) var ownsProject = false
    @Published private(set) var supportsDeviceLogin = false
    @Published private(set) var message: String?
    @Published private(set) var working = false
    @Published private(set) var selecting = false
    @Published private(set) var connected = false
    @Published private(set) var capabilities: Set<String> = []
    @Published private(set) var scope: TeamScope = .shared
    @Published private(set) var stale = false
    @Published private(set) var needsLogin = false
    @Published private(set) var writable = false
    @Published private(set) var boundStop = false
    @Published private(set) var supportsPluginSelection = false
    @Published private(set) var draftPlugin: String?
    @Published private(set) var pluginSelectionError: String?
    @Published private(set) var draft = ""

    private var api: TeamAPI?
    private var storage: TeamStorage?
    private var viewRevision = UUID()
    private var requestRevision = UUID()
    private var selectionTask: Task<Void, Never>?
    private let persistenceURL: URL?

    init(persistenceURL: URL? = nil) {
        self.persistenceURL = persistenceURL
        do {
            let stored = try TeamStorage.load(from: persistenceURL)
            storage = stored
            servers = stored.servers
        } catch {
            message = "无法读取本地草稿：\(error.localizedDescription)"
        }
    }

    var pending: TeamSubmission? {
        guard let key else { return nil }
        return storage?.submissions.first { $0.key == key && $0.jobID == nil }
    }

    var latestJob: TeamJob? {
        guard let endpoint, let project,
              let submission = storage?.submissions.last(where: { $0.key.endpoint == endpoint && $0.key.project == project && $0.key.workspaceScope == scope }),
              let id = submission.jobID else { return nil }
        return jobs.first { $0.id == id }
    }

    var currentPluginJob: TeamJob? {
        guard let key, let submissions = storage?.submissions else { return nil }
        for submission in submissions.reversed() where submission.key.endpoint == key.endpoint &&
            submission.key.project == key.project && submission.key.workspaceScope == key.workspaceScope {
            let job = jobs.first { $0.id == submission.jobID }
            if submission.key.session == key.session ||
                (submission.key.session.isEmpty && job?.pluginSession == key.session) {
                return job?.requestedPlugin == nil ? nil : job
            }
        }
        return nil
    }

    func selectPlugin(_ plugin: String?) {
        guard let key, pending == nil, !working, !selecting,
              plugin == nil || supportsPluginSelection else { return }
        do {
            try updateStorage {
                if $0.draftPlugins == nil { $0.draftPlugins = [:] }
                $0.draftPlugins?[key] = plugin
            }
            draftPlugin = plugin
            pluginSelectionError = nil
        } catch { pluginSelectionError = error.localizedDescription }
    }

    var stoppable: TeamJob? {
        if let id = snapshot?.activeJobID { return jobs.first { $0.id == id && $0.active } }
        if let job = latestJob, job.status == "queued" { return job }
        return nil
    }

    private var key: DraftKey? {
        guard let endpoint, let project, let snapshot else { return nil }
        return DraftKey(endpoint: endpoint, project: project, session: snapshot.session, scope: scope == .personal ? .personal : nil)
    }

    func setDraft(_ value: String) {
        guard let key else { return }
        do {
            try updateStorage { $0.drafts[key] = value.isEmpty ? nil : value }
            draft = value
        } catch { message = error.localizedDescription }
    }

    func connect(address: String, username: String, token: String, remember: Bool) async -> Bool {
        guard !working else { return false }
        working = true
        defer { working = false }
        do {
            let selected = try TeamEndpoint(address: address, username: username)
            guard !selected.username.isEmpty else { throw TeamError.rejected(400, "请输入用户名。") }
            let saved = token.isEmpty ? try TeamKeychain.token(for: selected) : token
            guard let saved, !saved.isEmpty else { throw TeamError.rejected(400, "请输入访问令牌。") }
            let client = TeamAPI(endpoint: selected)
            let capabilities = try await client.signIn(token: saved)
            let available = try await client.rpc("projects")
            let previous = api
            resetView()
            self.capabilities = capabilities
            self.endpoint = selected
            self.api = client
            projects = available["projects"].items.compactMap(\.string)
            writable = capabilities.isSuperset(of: ["approval.bound.v1", "request-id.v1", "team.write.v1"])
            boundStop = capabilities.contains("stop.job.v1")
            supportsPluginSelection = capabilities.contains("plugin.selection.v1")
            supportsDeviceLogin = capabilities.contains("login.job.v1")
            connected = true
            message = nil
            do {
                if remember { try TeamKeychain.save(saved, for: selected) }
                else if !token.isEmpty { try TeamKeychain.clear(selected) }
                try updateStorage { state in
                    if !state.servers.contains(selected) { state.servers.append(selected) }
                }
            } catch {
                message = "已连接。保存设置失败：\(error.localizedDescription)"
            }
            if let previous { try? await previous.signOut() }
            return true
        } catch {
            message = error.localizedDescription
            return false
        }
    }

    func disconnect() async {
        let client = api
        resetView()
        message = nil
        do { try await client?.signOut() }
        catch { message = "已退出本机，服务器注销未确认：\(error.localizedDescription)" }
    }

    func forget(_ server: TeamEndpoint) async {
        if endpoint == server { await disconnect() }
        do {
            try TeamKeychain.clear(server)
            try updateStorage { $0.servers.removeAll { $0 == server } }
            message = "已清除保存的凭据。草稿和未确认提交仍保留。"
        } catch { message = error.localizedDescription }
    }

    func refreshProjects() async {
        guard let api, connected else { return }
        do {
            let available = try await api.rpc("projects")
            guard self.api === api else { return }
            projects = available["projects"].items.compactMap(\.string)
            await refresh()
        } catch {
            if self.api === api { report(error) }
        }
    }

    func createProject(_ name: String) async throws {
        guard let api, writable, !needsLogin, !working else { throw TeamError.readOnly }
        working = true
        defer { working = false }
        let result = try await api.rpc("create", fields: ["name": .string(name)])
        guard self.api === api, let created = result["project"].string else { throw TeamError.invalidResponse }
        if !projects.contains(created) { projects = (projects + [created]).sorted() }
        await open(created)
    }

    func projectSettings(_ project: String) async throws -> JSONValue {
        guard let api, project == self.project, !needsLogin else { throw TeamError.cancelledSelection }
        let result = try await api.rpc("providers", project: project, scope: scope)
        guard self.api === api, project == self.project else { throw TeamError.cancelledSelection }
        return result
    }

    func deviceLoginRequest(_ operation: String, project: String, scope: TeamScope,
                            fields: [String: JSONValue] = [:]) async throws -> JSONValue {
        guard let api, project == self.project, scope == self.scope, !needsLogin,
              supportsDeviceLogin, writable, scope == .personal || ownsProject else {
            throw TeamError.cancelledSelection
        }
        let revision = viewRevision
        let result = try await api.rpc(operation, project: project, scope: scope, fields: fields)
        guard revision == viewRevision, self.api === api else { throw TeamError.cancelledSelection }
        return result
    }

    func changeProjectSetting(_ operation: String, project: String, fields: [String: JSONValue]) async throws {
        guard let api, project == self.project, writable, !needsLogin, !working,
              snapshot?.busy == false, latestJob?.active != true else {
            throw TeamError.rejected(400, "项目不可用或任务仍在运行。")
        }
        if operation == "provider_save", fields["key"]?.string?.isEmpty == false,
           endpoint?.origin.hasPrefix("https://") != true {
            throw TeamError.rejected(400, "保存 API 密钥需要通过 HTTPS 连接团队服务器。")
        }
        working = true
        defer { working = false }
        _ = try await api.rpc(operation, project: project, scope: scope, fields: fields)
        if self.api === api, project == self.project { await refresh() }
    }

    func open(_ selected: String, scope targetScope: TeamScope = .shared) async {
        guard project != selected || scope != targetScope, let api else { return }
        if targetScope == .personal {
            guard !working else { return }
            let revision = viewRevision
            working = true
            defer { working = false }
            do { _ = try await api.rpc("personal", project: selected, scope: .personal) }
            catch { if revision == viewRevision { report(error) }; return }
            guard revision == viewRevision, self.api === api else { return }
        }
        viewRevision = UUID()
        project = selected
        scope = targetScope
        snapshot = nil
        jobs = []
        ownsProject = false
        draft = ""
        draftPlugin = nil
        pluginSelectionError = nil
        stale = false
        message = nil
        selecting = false
        await refresh()
    }

    func refresh() async {
        guard let api, let project, !selecting, connected, !needsLogin else { return }
        let view = viewRevision
        let request = UUID()
        requestRevision = request
        do {
            let state = try await readSnapshot(api, project: project)
            guard view == viewRevision, request == requestRevision, !selecting else { return }
            let decoded = try TeamSnapshot(state)
            if snapshot?.session != decoded.session { apply(decoded) }
            else { snapshot = decoded }
            let status = try await api.rpc("project_status", project: project)
            guard view == viewRevision, request == requestRevision, !selecting else { return }
            jobs = status["jobs"].items.compactMap { TeamJob($0, scope: scope) }
            ownsProject = status["owner"].string == endpoint?.username && endpoint != nil
            if stale { message = nil }
            stale = false
        } catch {
            if view == viewRevision, request == requestRevision { report(error) }
        }
    }

    func select(session: String?) {
        guard let api, let project, writable, !needsLogin, !working else { return }
        let view = UUID()
        viewRevision = view
        selecting = true
        let targetScope = scope
        message = nil
        let prior = selectionTask
        selectionTask = Task {
            await prior?.value
            guard view == viewRevision else { return }
            do {
                _ = try await api.rpc("session", project: project, scope: targetScope,
                                      fields: ["session_id": session.map(JSONValue.string) ?? .null])
                let next = try await readSnapshot(api, project: project)
                guard view == viewRevision else { return }
                let decoded = try TeamSnapshot(next)
                guard decoded.session == (session ?? "") else { throw TeamError.cancelledSelection }
                apply(decoded)
                stale = false
            } catch {
                if view == viewRevision { report(error) }
            }
            if view == viewRevision {
                selecting = false
                await refresh()
            }
        }
    }

    func send() async {
        guard let api, let key, !working, !selecting, !needsLogin, writable else { return }
        let existing = pending
        let text = draft.trimmingCharacters(in: .whitespacesAndNewlines)
        guard existing != nil || (!text.isEmpty && text.utf8.count <= 60_000 && !text.contains("\0")) else {
            message = "任务需要 1–60000 字节的有效文本。"
            return
        }
        let submission = existing ?? TeamSubmission(key: key, id: UUID().uuidString.lowercased(),
                                                    text: text, requestedPlugin: draftPlugin)
        guard submission.requestedPlugin == nil || supportsPluginSelection else {
            pluginSelectionError = "This server does not support plugin selection."
            return
        }
        pluginSelectionError = nil
        let view = viewRevision
        working = true
        defer { working = false }
        do {
            if existing == nil {
                try updateStorage { $0.submissions.append(submission) }
            }
            var fields: [String: JSONValue] = [
                "text": .string(submission.text), "request_id": .string(submission.id),
                "expected_session": .string(submission.key.session)
            ]
            if let plugin = submission.requestedPlugin { fields["requested_plugin"] = .string(plugin) }
            let result = try await api.rpc("send", project: submission.key.project,
                                           scope: submission.key.workspaceScope, fields: fields)
            guard let jobID = result["job"].string else { throw TeamError.invalidResponse }
            try updateStorage { state in
                if let index = state.submissions.firstIndex(where: { $0.id == submission.id }) {
                    state.submissions[index].jobID = jobID
                }
                if state.drafts[submission.key]?.trimmingCharacters(in: .whitespacesAndNewlines) == submission.text,
                   state.draftPlugins?[submission.key] == submission.requestedPlugin {
                    state.drafts[submission.key] = nil
                    state.draftPlugins?[submission.key] = nil
                }
                if state.submissions.count > 100,
                   let index = state.submissions.firstIndex(where: { $0.jobID != nil && $0.id != submission.id }) {
                    state.submissions.remove(at: index)
                }
            }
            if view == viewRevision {
                draft = storage?.drafts[key] ?? ""
                draftPlugin = storage?.draftPlugins?[key]
                message = result["duplicate"].bool ? "已确认原任务" : "任务已提交"
                await refresh()
            }
        } catch TeamError.rejected(let status, let reason) where existing == nil && [400, 401, 403, 404, 413, 422].contains(status) {
            do {
                try updateStorage { $0.submissions.removeAll { $0.id == submission.id && $0.jobID == nil } }
                if view == viewRevision {
                    if submission.requestedPlugin != nil && reason.hasPrefix("Requested plugin is unavailable:") {
                        pluginSelectionError = reason
                    } else {
                        report(TeamError.rejected(status, reason))
                    }
                }
            } catch {
                if view == viewRevision { report(error) }
            }
        } catch {
            if view == viewRevision { report(error) }
        }
    }

    func approve(_ approval: TeamApproval, allow: Bool) async {
        guard let api, let project, let key, writable,
              !selecting, !working, !needsLogin else { return }
        guard snapshot?.approval == approval else {
            message = TeamError.staleApproval.localizedDescription
            await refresh()
            return
        }
        let view = viewRevision
        working = true
        defer { working = false }
        do {
            let latest = try TeamSnapshot(await readSnapshot(api, project: project))
            guard view == viewRevision, latest.session == key.session else { throw TeamError.cancelledSelection }
            guard latest.approval == approval else { throw TeamError.staleApproval }
            _ = try await api.rpc("approve", project: project, scope: key.workspaceScope, fields: [
                "approval": .string(approval.id), "allow": .bool(allow),
                "expected_session": .string(key.session)
            ])
            if view == viewRevision { message = allow ? "已批准" : "已拒绝" }
        } catch {
            if view == viewRevision { report(error) }
        }
        if view == viewRevision { await refresh() }
    }

    func stop(_ job: TeamJob) async {
        guard let api, let project, let key, writable, boundStop, !selecting, !working,
              !needsLogin, stoppable?.id == job.id else { return }
        let view = viewRevision
        working = true
        defer { working = false }
        do {
            _ = try await api.rpc("stop", project: project, scope: key.workspaceScope, fields: [
                "expected_job": .string(job.id), "expected_session": .string(key.session)
            ])
            if view == viewRevision { message = "服务器已收到停止请求" }
        } catch {
            if view == viewRevision { report(error) }
        }
        if view == viewRevision { await refresh() }
    }

    func restoreFailedDraft() {
        guard let key, draft.isEmpty, let latestJob, latestJob.status == "failed",
              let submission = storage?.submissions.last(where: { $0.jobID == latestJob.id }) else { return }
        if submission.key == key {
            setDraft(submission.text)
            selectPlugin(submission.requestedPlugin)
        }
        else { message = "请先打开原会话，再恢复草稿。" }
    }

    private func readSnapshot(_ api: TeamAPI, project: String) async throws -> JSONValue {
        try await api.rpc("snapshot", project: project, scope: scope, fields: boundStop ? ["job_binding": .bool(true)] : [:])
    }

    func webSettingsCookie() async -> HTTPCookie? {
        guard let api, !needsLogin else { return nil }
        return await api.webSettingsCookie()
    }

    func inspect(_ operation: String, fields: [String: JSONValue] = [:]) async throws -> JSONValue {
        guard let api, let project, connected, !needsLogin, !selecting else {
            throw TeamError.cancelledSelection
        }
        let revision = viewRevision
        let session = snapshot?.session
        let result = try await api.rpc(operation, project: project, scope: scope, fields: fields)
        guard revision == viewRevision, self.api === api,
              operation != "tool_log" || session == snapshot?.session else {
            throw TeamError.cancelledSelection
        }
        return result
    }

    private func apply(_ value: TeamSnapshot) {
        snapshot = value
        draft = key.flatMap { storage?.drafts[$0] } ?? ""
        draftPlugin = key.flatMap { storage?.draftPlugins?[$0] }
        pluginSelectionError = nil
    }

    private func report(_ error: Error) {
        if error is CancellationError || (error as? URLError)?.code == .cancelled { return }
        message = error.localizedDescription
        if error is URLError { stale = true }
        if case TeamError.rejected(let status, _) = error, status == 401 || status == 426 {
            stale = true
            needsLogin = true
        }
    }

    private func resetView() {
        viewRevision = UUID()
        requestRevision = UUID()
        api = nil
        endpoint = nil
        project = nil
        scope = .shared
        projects = []
        snapshot = nil
        jobs = []
        ownsProject = false
        draft = ""
        draftPlugin = nil
        pluginSelectionError = nil
        connected = false
        capabilities = []
        writable = false
        boundStop = false
        supportsPluginSelection = false
        supportsDeviceLogin = false
        selecting = false
        stale = false
        needsLogin = false
    }

    private func updateStorage(_ transform: (inout TeamStorage) -> Void) throws {
        guard var revised = storage else { throw CocoaError(.fileReadCorruptFile) }
        transform(&revised)
        try revised.save(to: persistenceURL)
        storage = revised
        servers = revised.servers
    }
}
