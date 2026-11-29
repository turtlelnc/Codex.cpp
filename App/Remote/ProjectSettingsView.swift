import SwiftUI
import UIKit

struct CreateProjectView: View {
    @Environment(\.dismiss) private var dismiss
    let create: (String) async throws -> Void
    @State private var name = ""
    @State private var error: String?
    @State private var busy = false

    private var valid: Bool {
        name.range(of: "^[a-zA-Z0-9_-]{1,40}$", options: .regularExpression) != nil
    }

    var body: some View {
        NavigationStack {
            Form {
                Section {
                    TextField("项目名称", text: $name)
                        .textInputAutocapitalization(.never)
                        .autocorrectionDisabled()
                        .accessibilityIdentifier("create-project-name")
                } footer: {
                    Text("名称可使用字母、数字、连字符和下划线，最多 40 个字符。")
                }
                if let error { Text(error).foregroundStyle(.red) }
            }
            .navigationTitle("新建项目")
            .interactiveDismissDisabled(busy)
            .toolbar {
                ToolbarItem(placement: .cancellationAction) {
                    Button("取消") { dismiss() }.disabled(busy)
                }
                ToolbarItem(placement: .confirmationAction) {
                    Button("创建") {
                        Task {
                            busy = true
                            defer { busy = false }
                            do { try await create(name); dismiss() }
                            catch { self.error = error.localizedDescription }
                        }
                    }
                    .disabled(!valid || busy)
                    .accessibilityIdentifier("create-project-confirm")
                }
            }
        }
    }
}

struct ProjectSettingsView: View {
    @Environment(\.dismiss) private var dismiss
    @ObservedObject var model: RemoteAgentModel
    let project: String
    @State private var catalog: JSONValue = .null
    @State private var error: String?
    @State private var busy = false
    @State private var providerName = ""
    @State private var baseURL = ""
    @State private var api = "responses"
    @State private var modelIDs = ""
    @State private var key = ""
    @State private var showDeviceLogin = false

    private var canEdit: Bool {
        model.writable && !model.working && !busy && model.snapshot?.busy == false &&
            model.latestJob?.active != true
    }

    private var active: JSONValue {
        catalog["providers"].items.first { $0["id"] == catalog["active"] } ?? .null
    }

    var body: some View {
        NavigationStack {
            Form {
                if let error { Text(error).foregroundStyle(.red) }
                Section(model.scope == .personal ? "个人模型" : "共享模型") {
                    if catalog == .null && error == nil { ProgressView("读取模型") }
                    ForEach(catalog["providers"].items.compactMap { $0["id"].string }, id: \.self) { id in
                        let provider = catalog["providers"].items.first { $0["id"].string == id }
                        Button {
                            change("provider_use", fields: ["id": .string(id)])
                        } label: {
                            HStack {
                                Text(provider?["name"].string ?? id)
                                Spacer()
                                if catalog["active"].string == id { Image(systemName: "checkmark") }
                            }
                        }
                        .disabled(!canEdit || catalog["active"].string == id)
                    }
                    if model.snapshot?.model.isEmpty == false {
                        LabeledContent("当前模型", value: model.snapshot?.model ?? "")
                    }
                    if !active["models"].items.isEmpty {
                        Menu("选择模型") {
                            ForEach(active["models"].items.compactMap(\.string), id: \.self) { id in
                                Button(id) { change("model", fields: ["model": .string(id)]) }
                            }
                        }
                        .disabled(!canEdit)
                    }
                }
                if model.supportsDeviceLogin && (model.ownsProject || model.scope == .personal) {
                    Section {
                        Button("登录 ChatGPT") { showDeviceLogin = true }
                            .disabled(!model.writable)
                    }
                }
                Section {
                    Picker("执行权限", selection: Binding(
                        get: { model.snapshot?.permission ?? "workspace" },
                        set: { change("permission", fields: ["permission": .string($0)]) }
                    )) {
                        Text("工作区写入").tag("workspace")
                        Text("只读").tag("readonly")
                    }
                    .disabled(!canEdit)
                } footer: {
                    Text(model.scope == .personal ? "这些设置应用于个人工作区。" : "这些设置应用于共同工作区。")
                }
                if model.ownsProject || model.scope == .personal {
                    Section("添加模型服务") {
                        TextField("名称", text: $providerName)
                        TextField("API 根地址", text: $baseURL).keyboardType(.URL).textInputAutocapitalization(.never)
                        Picker("API", selection: $api) {
                            Text("Responses").tag("responses")
                            Text("Chat Completions").tag("chat")
                        }
                        TextField("模型 ID，多个用逗号分隔", text: $modelIDs).textInputAutocapitalization(.never)
                        SecureField("API 密钥", text: $key)
                        Button("保存模型服务") {
                            change("provider_save", fields: [
                                "name": .string(providerName), "base_url": .string(baseURL),
                                "api": .string(api), "models": .string(modelIDs), "key": .string(key)
                            ])
                        }
                        .disabled(!canEdit || providerName.isEmpty || baseURL.isEmpty || modelIDs.isEmpty)
                    }
                }
            }
            .navigationTitle("模型与权限")
            .toolbar { Button("完成") { dismiss() } }
            .task { await load() }
            .sheet(isPresented: $showDeviceLogin, onDismiss: {
                Task { await load() }
            }) {
                CodexDeviceLoginView(model: model, project: project, scope: model.scope)
            }
        }
    }

    private func load() async {
        do { catalog = try await model.projectSettings(project) }
        catch { self.error = error.localizedDescription }
    }

    private func change(_ operation: String, fields: [String: JSONValue]) {
        guard canEdit else { return }
        busy = true
        error = nil
        Task {
            defer { busy = false }
            do {
                try await model.changeProjectSetting(operation, project: project, fields: fields)
                if operation == "provider_save" {
                    key = ""
                    providerName = ""
                    baseURL = ""
                    modelIDs = ""
                }
                await load()
            } catch { self.error = error.localizedDescription }
        }
    }
}

private struct CodexDeviceLoginView: View {
    @Environment(\.dismiss) private var dismiss
    @Environment(\.scenePhase) private var scenePhase
    @ObservedObject var model: RemoteAgentModel
    let project: String
    let scope: TeamScope
    @State private var requestID = UUID().uuidString
    @State private var code: String?
    @State private var status = ""
    @State private var error: String?
    @State private var job: String?
    @State private var watching = false
    @State private var stopping = false
    @State private var completed = false

    var body: some View {
        NavigationStack {
            Form {
                Section {
                    Text("在 OpenAI 网站完成设备授权。登录凭据保存在当前工作区的服务器上。")
                    if watching && error == nil { ProgressView(status) }
                    else if !status.isEmpty { Text(status) }
                    if let error { Text(error).foregroundStyle(.red) }
                    if let code, watching {
                        Text(code).font(.title3.monospaced()).textSelection(.enabled)
                        Button("复制设备码") { UIPasteboard.general.string = code }
                        Link("打开 OpenAI 授权页面", destination: URL(string: "https://auth.openai.com/codex/device")!)
                    }
                }
                if watching && job != nil {
                    Button("取消登录", role: .destructive) { Task { await stop() } }
                        .disabled(stopping)
                } else if completed {
                    Button("使用 Codex 模型") {
                        Task {
                            stopping = true
                            defer { stopping = false }
                            do {
                                try await model.changeProjectSetting(
                                    "provider_use", project: project, fields: ["id": .string("codex")])
                                dismiss()
                            } catch { self.error = error.localizedDescription }
                        }
                    }
                    .disabled(stopping)
                } else if !watching {
                    Button(error == nil ? "获取设备码" : "重试") {
                        error = nil
                        watching = true
                    }
                }
            }
            .navigationTitle("登录 ChatGPT")
            .navigationBarTitleDisplayMode(.inline)
            .toolbar { Button("关闭") { dismiss() } }
            .task(id: scenePhase == .active && watching) {
                if scenePhase == .active && watching { await monitor() }
            }
        }
    }

    private func rpc(_ operation: String, fields: [String: JSONValue] = [:]) async throws -> JSONValue {
        try await model.deviceLoginRequest(operation, project: project, scope: scope, fields: fields)
    }

    private func monitor() async {
        do {
            while !Task.isCancelled {
                let projectState = try await rpc("project_status")
                try Task.checkCancellation()
                let attempts = projectState["jobs"].items.filter {
                    $0["op"].string == "login" && $0["scope"].string == scope.rawValue &&
                        $0["actor"].string == model.endpoint?.username
                }
                if job == nil {
                    let matching = attempts.first { $0["rid"].string == requestID }
                    let active = attempts.last { ["running", "queued"].contains($0["status"].string ?? "") }
                    job = (matching ?? active)?["id"].string
                }
                if let job {
                    guard let attempt = attempts.first(where: { $0["id"].string == job }) else {
                        throw TeamError.invalidResponse
                    }
                    switch attempt["status"].string {
                    case "queued": status = "等待服务器开始登录"
                    case "running":
                        let snapshot = try await rpc("snapshot", fields: ["job_binding": .bool(true)])
                        try Task.checkCancellation()
                        code = nil
                        if snapshot["active_login_job"].string == job {
                            code = snapshot["events"].items.lazy
                                .filter { $0["type"].string == "login.notice" }
                                .compactMap { $0["payload"]["text"].string }
                                .compactMap(Self.deviceCode).first
                        }
                        status = code == nil ? "正在获取设备码" : "等待你完成授权"
                    default:
                        completed = attempt["status"].string == "completed"
                        status = completed ? "登录成功" : attempt["status"].string == "cancelled" ? "登录已取消" : "登录未完成"
                        error = attempt["result"]["error"].string
                        code = nil
                        self.job = nil
                        requestID = UUID().uuidString
                        watching = false
                        return
                    }
                } else {
                    status = "正在请求设备码"
                    let response = try await rpc("login", fields: ["request_id": .string(requestID)])
                    try Task.checkCancellation()
                    guard let id = response["job"].string else { throw TeamError.invalidResponse }
                    job = id
                }
                try await Task.sleep(for: .seconds(2))
            }
        } catch {
            guard !Task.isCancelled else { return }
            self.error = error.localizedDescription
            code = nil
            watching = false
        }
    }

    private func stop() async {
        guard let job else { return }
        stopping = true
        defer { stopping = false }
        do {
            _ = try await rpc("stop", fields: ["expected_job": .string(job)])
            code = nil
        } catch {
            self.error = error.localizedDescription
        }
    }

    private static func deviceCode(_ line: String) -> String? {
        let prefix = "Open https://auth.openai.com/codex/device and enter: "
        guard line.hasPrefix(prefix) else { return nil }
        let code = String(line.dropFirst(prefix.count)).trimmingCharacters(in: .whitespacesAndNewlines)
        return code.range(of: "^[A-Za-z0-9-]{4,32}$", options: .regularExpression) == nil ? nil : code
    }
}

struct WorkspacePluginsView: View {
    @Environment(\.dismiss) private var dismiss
    @ObservedObject var model: RemoteAgentModel
    let insert: (String) -> Void
    @State private var plugins: [JSONValue] = []
    @State private var error: String?
    @State private var loading = true

    var body: some View {
        NavigationStack {
            List {
                if loading { ProgressView() }
                else if let error {
                    Text(error).foregroundStyle(.red)
                    Button("Retry") { Task { await load() } }
                } else if plugins.isEmpty {
                    Text("No enabled plugins in this workspace.")
                }
                ForEach(plugins.compactMap { $0["id"].string }, id: \.self) { id in
                    Button {
                        insert(id)
                    } label: {
                        VStack(alignment: .leading) {
                            Text(id)
                            if let description = plugins.first(where: { $0["id"].string == id })?["description"].string,
                               !description.isEmpty {
                                Text(description).font(.footnote).foregroundStyle(.secondary)
                            }
                        }
                    }
                    .disabled(!model.writable || model.pending != nil)
                    .accessibilityIdentifier("plugin-\(id)")
                }
            }
            .navigationTitle("Plugins")
            .toolbar { Button("Close") { dismiss() } }
            .task { await load() }
        }
    }

    private func load() async {
        loading = true
        error = nil
        defer { loading = false }
        do {
            let result = try await model.inspect("plugin_catalog")
            plugins = result["plugins"].items.filter {
                $0["id"].string?.range(of: "^[a-z0-9][a-z0-9._-]{0,127}$",
                                       options: .regularExpression) != nil
            }
        } catch {
            if !Task.isCancelled { self.error = error.localizedDescription }
        }
    }
}
