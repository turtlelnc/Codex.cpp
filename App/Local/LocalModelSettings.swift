import SwiftUI

struct LocalDefaultsKey: EnvironmentKey {
    static let defaultValue = UserDefaults.standard
}

extension EnvironmentValues {
    var localDefaults: UserDefaults {
        get { self[LocalDefaultsKey.self] }
        set { self[LocalDefaultsKey.self] = newValue }
    }
}

enum LocalAPIFormat: String, CaseIterable, Identifiable {
    case chat, anthropic

    var id: Self { self }
    var title: String { self == .anthropic ? "Anthropic" : "OpenAI" }
    var path: String { self == .anthropic ? "/messages" : "/chat/completions" }

    func authenticate(_ request: inout URLRequest, key: String) {
        if self == .anthropic {
            request.setValue("2023-06-01", forHTTPHeaderField: "anthropic-version")
            if !key.isEmpty { request.setValue(key, forHTTPHeaderField: "x-api-key") }
        } else if !key.isEmpty {
            request.setValue("Bearer \(key)", forHTTPHeaderField: "Authorization")
        }
    }
}

struct LocalProviderRecord: Codable, Identifiable, Equatable {
    var id: String
    var name: String
    var base: String
    var models: [String]
    var api: String = "chat"
    var format: LocalAPIFormat { LocalAPIFormat(rawValue: api) ?? .chat }
}

struct LocalProviderRegistry: Codable, Equatable {
    var providers: [LocalProviderRecord] = []
    var active: String = ""

    var activeProvider: LocalProviderRecord? {
        providers.first { $0.id == active } ?? providers.first
    }
}

enum LocalProviderStore {
    static let key = "localProviderRegistry"

    static func load(_ defaults: UserDefaults = .standard) -> LocalProviderRegistry {
        var registry: LocalProviderRegistry
        if let data = defaults.data(forKey: key),
           let decoded = try? JSONDecoder().decode(LocalProviderRegistry.self, from: data) {
            registry = decoded
        } else {
            registry = migrate(defaults)
        }
        var changed = false
        if !registry.providers.contains(where: { $0.id == "codex" }) {
            registry.providers.insert(LocalProviderRecord(id: "codex", name: "Codex",
                                                          base: "https://chatgpt.com/backend-api/codex",
                                                          models: [], api: "codex"), at: 0)
            changed = true
        }
        if !registry.providers.isEmpty,
           !registry.providers.contains(where: { $0.id == registry.active }) {
            registry.active = registry.providers[0].id
            changed = true
        }
        if registry.active.isEmpty, let first = registry.providers.first {
            registry.active = first.id
            changed = true
        }
        if changed || defaults.data(forKey: key) == nil {
            try? save(registry, defaults)
        }
        if let first = registry.activeProvider?.models.first,
           defaults.string(forKey: "localModelID") == nil {
            defaults.set(first, forKey: "localModelID")
        }
        return registry
    }

    static func save(_ registry: LocalProviderRegistry, _ defaults: UserDefaults = .standard) throws {
        defaults.set(try JSONEncoder().encode(registry), forKey: key)
    }

    static func remove(_ provider: LocalProviderRecord, from defaults: UserDefaults) throws -> LocalProviderRegistry {
        var registry = load(defaults)
        guard let saved = registry.providers.first(where: { $0.id == provider.id && $0.id != "codex" }) else {
            return registry
        }
        let wasActive = registry.active == saved.id
        registry.providers.removeAll { $0.id == saved.id }
        if wasActive {
            registry.active = (registry.providers.first { $0.api != "codex" } ?? registry.providers.first)?.id ?? ""
        }
        try TeamKeychain.clear(LocalProvider.keyAccount(provider: saved))
        try save(registry, defaults)
        if wasActive {
            defaults.set(registry.activeProvider?.models.first ?? "", forKey: "localModelID")
        }
        return registry
    }

    private static func migrate(_ defaults: UserDefaults) -> LocalProviderRegistry {
        let legacyBase = defaults.string(forKey: "localProviderBase")
            ?? defaults.string(forKey: "localModelEndpoint")
        let base = legacyBase.flatMap { LocalProvider.normalize($0) } ?? LocalProvider.defaultBase
        let legacyModels = defaults.string(forKey: "localProviderModels")
            ?? defaults.string(forKey: "localModelID")
            ?? LocalProvider.defaultModel
        let models = LocalProvider.parseModels(legacyModels)
        let provider = LocalProviderRecord(id: "default", name: "默认模型服务", base: base,
                                           models: models.isEmpty ? [LocalProvider.defaultModel] : models)
        return LocalProviderRegistry(providers: [provider], active: provider.id)
    }
}

enum LocalProvider {
    static let defaultBase = "https://api.deepseek.com"
    static let defaultModel = "deepseek-chat"
    static let defaultModels = "deepseek-chat"

    /// Normalizes a base URL or a pasted full Chat Completions URL.
    static func normalize(_ raw: String, format: LocalAPIFormat = .chat) -> String? {
        var text = raw.trimmingCharacters(in: .whitespacesAndNewlines)
        guard !text.isEmpty else { return nil }
        while text.hasSuffix("/") { text.removeLast() }
        if text.hasSuffix(format.path) {
            text.removeLast(format.path.count)
        } else if ["/chat/completions", "/responses", "/messages"].contains(where: text.hasSuffix) {
            return nil
        }
        while text.hasSuffix("/") { text.removeLast() }
        guard var parts = URLComponents(string: text), let scheme = parts.scheme?.lowercased(),
              let host = parts.host?.lowercased(), !host.isEmpty,
              parts.user == nil, parts.password == nil, parts.query == nil, parts.fragment == nil else {
            return nil
        }
        #if DEBUG
        let labels = host.split(separator: ".", omittingEmptySubsequences: false)
        let octets = labels.compactMap { UInt8($0) }
        let privateIP = labels.count == 4 && octets.count == 4 && (octets[0] == 127 || octets[0] == 10 ||
            (octets[0] == 192 && octets[1] == 168) || (octets[0] == 172 && 16...31 ~= octets[1]))
        let allowsHTTP = host == "localhost" || host.hasSuffix(".local") || privateIP
        #else
        let allowsHTTP = false
        #endif
        guard scheme == "https" || (scheme == "http" && allowsHTTP) else { return nil }
        parts.scheme = scheme
        parts.host = host
        var path = parts.percentEncodedPath
        while path.hasSuffix("/") { path.removeLast() }
        parts.percentEncodedPath = path
        if format == .anthropic && path.isEmpty { parts.percentEncodedPath = "/v1" }
        return parts.url?.absoluteString
    }

    static func chatEndpoint(provider: LocalProviderRecord) throws -> URL {
        guard let normalized = normalize(provider.base, format: provider.format), let url = URL(string: normalized + provider.format.path) else {
            throw LocalModelError.address
        }
        return url
    }

    static func modelsURL(base: String, format: LocalAPIFormat) throws -> URL {
        guard let normalized = normalize(base, format: format), let url = URL(string: normalized + "/models") else {
            throw LocalModelError.address
        }
        return url
    }

    static func keyAccount(provider: LocalProviderRecord) throws -> TeamEndpoint {
        guard let normalized = normalize(provider.base, format: provider.format), var parts = URLComponents(string: normalized),
              let scheme = parts.scheme, let host = parts.host else {
            throw LocalModelError.address
        }
        parts.scheme = scheme
        parts.host = host
        parts.path = ""
        parts.query = nil
        parts.fragment = nil
        guard let origin = parts.url?.absoluteString else { throw LocalModelError.address }
        let username = provider.id == "default" ? "local-agent-model" : "local-agent-model." + provider.id
        return try TeamEndpoint(address: origin, username: username)
    }

    static func storedKey(provider: LocalProviderRecord, field: String = "") -> String? {
        if !field.isEmpty { return field }
        guard let account = try? keyAccount(provider: provider) else { return nil }
        return try? TeamKeychain.token(for: account)
    }

    static func parseModels(_ raw: String) -> [String] {
        var seen = Set<String>()
        return raw.split { $0 == "," || $0 == ";" || $0.isWhitespace }
            .map { $0.trimmingCharacters(in: .whitespacesAndNewlines) }
            .filter { !$0.isEmpty && seen.insert($0).inserted }
    }

    static func mergedModels(configured: [String], fetched: [String]) -> [String] {
        var seen = Set<String>()
        return (configured + fetched).filter { !$0.isEmpty && seen.insert($0).inserted }
    }

    static func mergedModels(configured: String, fetched: [String]) -> [String] {
        mergedModels(configured: parseModels(configured), fetched: fetched)
    }
}

enum LocalModelError: LocalizedError {
    case address, http(Int), invalidResponse, noModels

    var errorDescription: String? {
        switch self {
        case .address: return "请输入有效的 HTTPS API 根地址（Debug 构建也支持本机地址）。"
        case let .http(status): return "模型服务返回 HTTP \(status)。"
        case .invalidResponse: return "模型服务返回的数据不完整。"
        case .noModels: return "模型服务没有返回可用模型。"
        }
    }
}

enum LocalModelCatalog {
    static func fetch(base: String, key: String, format: LocalAPIFormat) async throws -> [String] {
        var request = URLRequest(url: try LocalProvider.modelsURL(base: base, format: format))
        request.timeoutInterval = 20
        format.authenticate(&request, key: key)
        let configuration = URLSessionConfiguration.ephemeral
        configuration.httpShouldSetCookies = false
        configuration.httpCookieStorage = nil
        configuration.urlCredentialStorage = nil
        configuration.urlCache = nil
        configuration.timeoutIntervalForRequest = 20
        configuration.timeoutIntervalForResource = 25
        let session = URLSession(configuration: configuration, delegate: DirectRequests(), delegateQueue: nil)
        defer { session.invalidateAndCancel() }
        let (data, raw) = try await session.data(for: request)
        guard let http = raw as? HTTPURLResponse else { throw LocalModelError.invalidResponse }
        guard (200..<300).contains(http.statusCode) else { throw LocalModelError.http(http.statusCode) }
        guard let value = try? JSONDecoder().decode(JSONValue.self, from: data) else {
            throw LocalModelError.invalidResponse
        }
        var rows: [JSONValue] = []
        if !value["data"].items.isEmpty { rows = value["data"].items }
        else if !value["models"].items.isEmpty { rows = value["models"].items }
        else if case .array(let items) = value { rows = items }
        var seen = Set<String>()
        let ids = rows.compactMap { $0["id"].string ?? $0.string }
            .filter { !$0.isEmpty && seen.insert($0).inserted }
        guard !ids.isEmpty else { throw LocalModelError.noModels }
        return ids
    }
}

struct LocalAgentSettingsView: View {
    enum SectionFocus: String, Identifiable {
        case all, context, providers
        var id: String { rawValue }
    }

    var focus: SectionFocus = .all
    @Environment(\.dismiss) private var dismiss
    @Environment(\.localDefaults) private var defaults
    @AppStorage("localModelID") private var modelID = LocalProvider.defaultModel
    @AppStorage("localAgentMaxSteps") private var maxSteps = 12
    @AppStorage("localAgentUnlimitedSteps") private var unlimitedSteps = false
    @State private var registry = LocalProviderRegistry()
    @State private var editor: ProviderEditor?
    @State private var choosingProvider = false
    @State private var pendingRemoval: LocalProviderRecord?
    @State private var error: String?

    private struct ProviderEditor: Identifiable {
        let id = UUID()
        let provider: LocalProviderRecord?
    }

    var body: some View {
        NavigationStack {
            Form {
                if focus != .context {
                    Section {
                        if registry.providers.isEmpty {
                            Text("还没有模型服务。添加后即可选择模型。")
                        }
                        ForEach(registry.providers) { provider in
                            let codex = provider.api == "codex"
                            let signedIn = !codex || CodexAuth.isSignedIn()
                            HStack(alignment: .top, spacing: 10) {
                                VStack(alignment: .leading, spacing: 3) {
                                    Text(provider.name)
                                    Text(codex
                                         ? (signedIn ? "ChatGPT 订阅 · 已登录" : "ChatGPT 订阅 · 未登录")
                                         : provider.base)
                                        .font(.caption).foregroundStyle(.secondary).lineLimit(1)
                                }
                                Spacer(minLength: 8)
                                if provider.id == registry.active {
                                    Image(systemName: "checkmark").foregroundStyle(WorkspaceDesign.accent)
                                }
                                Button(provider.id == registry.active ? "当前" : codex && !signedIn ? "登录" : "使用") {
                                    use(provider)
                                }
                                .buttonStyle(.borderless)
                                .disabled(provider.id == registry.active)
                                .accessibilityIdentifier("local-provider-use-\(provider.name)")
                                Button {
                                    editor = ProviderEditor(provider: provider)
                                } label: {
                                    Image(systemName: "pencil")
                                }
                                .buttonStyle(.borderless)
                                .accessibilityLabel("编辑 \(provider.name)")
                                .accessibilityIdentifier("local-provider-edit-\(provider.name)")
                                if !codex {
                                    Button(role: .destructive) { pendingRemoval = provider } label: {
                                        Image(systemName: "trash")
                                    }
                                    .buttonStyle(.borderless)
                                    .accessibilityLabel("删除 \(provider.name)")
                                    .accessibilityIdentifier("local-provider-delete-\(provider.name)")
                                }
                            }
                        }
                        Button("添加模型服务") { choosingProvider = true }
                            .accessibilityIdentifier("local-provider-add")
                        if let error { Text(error).foregroundStyle(.red) }
                    } header: {
                        Text("模型提供商")
                    } footer: {
                        Text("可通过 Codex 登录，或配置 OpenAI、Anthropic 兼容 API。")
                    }
                }
                if focus != .providers {
                    Section("模型与上下文") {
                        LabeledContent("模型", value: modelID.isEmpty ? "未选择" : modelID)
                        Toggle("Agent 步数无限制", isOn: $unlimitedSteps)
                            .accessibilityIdentifier("local-unlimited-agent-steps")
                        if !unlimitedSteps {
                            Stepper("每轮 Agent 步数：\(maxSteps)", value: $maxSteps, in: 1...512)
                        }
                    }
                }
                if focus == .all {
                    Section("关于与数据") {
                        Text("API 密钥按模型服务保存在此设备的 Keychain；模型请求直接从设备发出，不经过 Codex.cpp 服务器。")
                    }
                }
            }
            .navigationTitle(focus == .context ? "模型与上下文" : focus == .providers ? "模型提供商" : "设置")
            .toolbar {
                ToolbarItem(placement: .confirmationAction) {
                    Button("完成") { dismiss() }
                }
            }
            .onAppear(perform: load)
            .confirmationDialog("添加模型服务", isPresented: $choosingProvider, titleVisibility: .visible) {
                Button("Codex") {
                    if let codex = registry.providers.first(where: { $0.id == "codex" }) {
                        editor = ProviderEditor(provider: codex)
                    }
                }
                Button("API") { editor = ProviderEditor(provider: nil) }
                Button("取消", role: .cancel) {}
            }
            .alert("删除模型服务？", isPresented: Binding(
                get: { pendingRemoval != nil },
                set: { if !$0 { pendingRemoval = nil } }
            ), presenting: pendingRemoval) { provider in
                Button("删除", role: .destructive) {
                    do {
                        registry = try LocalProviderStore.remove(provider, from: defaults)
                        modelID = defaults.string(forKey: "localModelID") ?? ""
                        error = nil
                    } catch { self.error = error.localizedDescription }
                }
                Button("取消", role: .cancel) {}
            } message: { provider in
                Text("将从本机移除 \(provider.name) 及其已保存的 API 密钥。")
            }
            .sheet(item: $editor, onDismiss: { load() }) { item in
                if item.provider?.api == "codex" {
                    LocalCodexProviderView()
                        .defaultAppStorage(defaults)
                        .environment(\.localDefaults, defaults)
                } else {
                    LocalProviderFormView(provider: item.provider) { load() }
                        .defaultAppStorage(defaults)
                        .environment(\.localDefaults, defaults)
                }
            }
        }
    }

    private func load() {
        registry = LocalProviderStore.load(defaults)
        if let active = registry.activeProvider, !active.models.contains(modelID),
           let first = active.models.first {
            modelID = first
        }
    }

    private func use(_ provider: LocalProviderRecord) {
        if provider.api == "codex", !CodexAuth.isSignedIn() {
            editor = ProviderEditor(provider: provider)
            return
        }
        error = nil
        var next = registry
        next.active = provider.id
        do {
            try LocalProviderStore.save(next, defaults)
            registry = next
            if provider.models.isEmpty {
                if provider.api == "codex" { modelID = "" }
            } else if !provider.models.contains(modelID), let first = provider.models.first {
                modelID = first
            }
        } catch { self.error = error.localizedDescription }
    }
}

struct LocalProviderFormView: View {
    @Environment(\.dismiss) private var dismiss
    @Environment(\.localDefaults) private var defaults
    @AppStorage("localModelID") private var modelID = LocalProvider.defaultModel
    let provider: LocalProviderRecord?
    let onSave: () -> Void
    @State private var format: LocalAPIFormat = .chat
    @State private var name = ""
    @State private var base = ""
    @State private var models = ""
    @State private var key = ""
    @State private var hasKey = false
    @State private var status = ""
    @State private var error: String?
    @State private var busy = false
    @State private var confirmDelete = false

    private var editing: Bool { provider != nil }

    var body: some View {
        NavigationStack {
            Form {
                Section {
                    TextField("名称", text: $name)
                        .textInputAutocapitalization(.never).autocorrectionDisabled()
                        .accessibilityIdentifier("local-provider-name")
                    VStack(alignment: .leading, spacing: 8) {
                        LabeledContent("API 格式", value: format == .anthropic ? "Messages" : "Chat Completions")
                            .font(.subheadline)
                        Picker("API 格式", selection: $format) {
                            ForEach(LocalAPIFormat.allCases) { option in
                                Text(option.title).tag(option)
                            }
                        }
                        .pickerStyle(.segmented)
                        .accessibilityIdentifier("local-provider-format")
                    }
                    TextField("API 根地址", text: $base)
                        .textInputAutocapitalization(.never).keyboardType(.URL).autocorrectionDisabled()
                        .accessibilityIdentifier("local-provider-base")
                    TextField("模型 ID（逗号分隔）", text: $models)
                        .textInputAutocapitalization(.never).autocorrectionDisabled()
                        .accessibilityIdentifier("local-provider-models")
                    SecureField(hasKey ? "API 密钥（已保存，留空保持不变）" : "API 密钥（可留空）", text: $key)
                        .textInputAutocapitalization(.never)
                        .accessibilityIdentifier("local-provider-key")
                    Button("获取模型列表") { Task { await fetchModels() } }
                        .disabled(busy)
                    if busy { ProgressView() }
                    if let error { Text(error).foregroundStyle(.red) }
                    if !status.isEmpty { Text(status).foregroundStyle(.secondary) }
                } header: {
                    Text(editing ? "编辑模型服务" : "添加模型服务")
                } footer: {
                    Text(format == .anthropic ? "Messages API，例如 https://api.anthropic.com/v1。" : "Chat Completions API，例如 https://api.openai.com/v1。")
                }
                if editing {
                    Section {
                        Button("清除已保存密钥", role: .destructive) { clearKey() }
                            .disabled(!hasKey || busy)
                        Button("删除模型服务", role: .destructive) { confirmDelete = true }
                            .disabled(busy)
                    } footer: {
                        Text("删除只移除本机配置和对应密钥，不影响服务提供方。")
                    }
                }
            }
            .scrollDismissesKeyboard(.immediately)
            .navigationTitle(editing ? "编辑模型服务" : "添加模型服务")
            .interactiveDismissDisabled(busy)
            .toolbar {
                ToolbarItem(placement: .cancellationAction) {
                    Button("取消") { dismiss() }.disabled(busy)
                }
                ToolbarItem(placement: .confirmationAction) {
                        Button("保存模型服务") { save() }
                        .disabled(busy)
                        .accessibilityIdentifier("local-provider-save")
                }
            }
            .onAppear(perform: load)
            .onChange(of: base) { _, _ in refreshKeyState() }
            .onChange(of: format) { _, _ in refreshKeyState() }
            .confirmationDialog("删除 \(provider?.name ?? name)?", isPresented: $confirmDelete, titleVisibility: .visible) {
                Button("删除模型服务", role: .destructive) { remove() }
                Button("取消", role: .cancel) {}
            }
        }
    }

    private func load() {
        if let provider {
            format = provider.format
            name = provider.name
            base = provider.base
            models = provider.models.joined(separator: ", ")
        }
        refreshKeyState()
    }

    private func refreshKeyState() {
        guard let provider else { hasKey = false; return }
        let record = LocalProviderRecord(id: provider.id, name: provider.name, base: base, models: provider.models, api: format.rawValue)
        hasKey = !(LocalProvider.storedKey(provider: record) ?? "").isEmpty
    }

    private func save() {
        error = nil
        status = ""
        let trimmed = name.trimmingCharacters(in: .whitespacesAndNewlines)
        guard !trimmed.isEmpty else {
            error = "请填写模型服务名称。"
            return
        }
        guard let normalized = LocalProvider.normalize(base, format: format) else {
            error = LocalModelError.address.localizedDescription
            return
        }
        let parsed = LocalProvider.parseModels(models)
        guard !parsed.isEmpty else {
            error = "请至少填写一个模型 ID。"
            return
        }
        busy = true
        defer { busy = false }
        do {
            var registry = LocalProviderStore.load(defaults)
            let record: LocalProviderRecord
            if let provider {
                record = LocalProviderRecord(id: provider.id, name: trimmed, base: normalized, models: parsed, api: format.rawValue)
                if let index = registry.providers.firstIndex(where: { $0.id == provider.id }) {
                    registry.providers[index] = record
                } else {
                    registry.providers.append(record)
                }
            } else {
                record = LocalProviderRecord(id: UUID().uuidString.lowercased(), name: trimmed,
                                             base: normalized, models: parsed, api: format.rawValue)
                registry.providers.append(record)
                if registry.active.isEmpty { registry.active = record.id }
            }
            if !key.isEmpty {
                try TeamKeychain.save(key, for: LocalProvider.keyAccount(provider: record))
            }
            try LocalProviderStore.save(registry, defaults)
            if let active = registry.activeProvider, !active.models.contains(modelID),
               let first = active.models.first {
                modelID = first
            }
            key = ""
            onSave()
            dismiss()
        } catch { self.error = error.localizedDescription }
    }

    private func clearKey() {
        guard let provider else { return }
        error = nil
        status = ""
        let record = LocalProviderRecord(id: provider.id, name: provider.name, base: base, models: provider.models, api: format.rawValue)
        guard let account = try? LocalProvider.keyAccount(provider: record) else {
            error = LocalModelError.address.localizedDescription
            return
        }
        do {
            try TeamKeychain.clear(account)
            hasKey = false
            key = ""
            status = "已清除密钥"
        } catch { self.error = error.localizedDescription }
    }

    private func remove() {
        guard let provider else { return }
        error = nil
        do {
            _ = try LocalProviderStore.remove(provider, from: defaults)
            modelID = defaults.string(forKey: "localModelID") ?? ""
            onSave()
            dismiss()
        } catch { self.error = error.localizedDescription }
    }

    private func fetchModels() async {
        error = nil
        status = ""
        guard let normalized = LocalProvider.normalize(base, format: format) else {
            error = LocalModelError.address.localizedDescription
            return
        }
        busy = true
        defer { busy = false }
        do {
            let record = LocalProviderRecord(id: provider?.id ?? "new", name: name, base: normalized, models: [], api: format.rawValue)
            let credential = LocalProvider.storedKey(provider: record, field: key) ?? ""
            let fetched = try await LocalModelCatalog.fetch(base: normalized, key: credential, format: format)
            let merged = LocalProvider.mergedModels(configured: models, fetched: fetched)
            models = merged.joined(separator: ", ")
            status = "已获取 \(fetched.count) 个模型"
        } catch { self.error = error.localizedDescription }
    }
}

struct LocalModelPicker: View {
    @Environment(\.dismiss) private var dismiss
    @Environment(\.localDefaults) private var defaults
    @AppStorage("localModelID") private var selected = LocalProvider.defaultModel
    @State private var provider: LocalProviderRecord?
    @State private var query = ""
    @State private var fetched: [String] = []
    @State private var loading = true
    @State private var error: String?
    @State private var note = ""
    @State private var showSettings = false
    @State private var showCodexLogin = false
    @State private var signedIn = true

    private var options: [String] {
        LocalProvider.mergedModels(configured: provider?.models ?? [], fetched: fetched)
    }

    var body: some View {
        VStack(spacing: 0) {
            HStack {
                Text("选择模型").font(WorkspaceDesign.text(23, weight: .semibold))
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
                    WorkspaceSearch(prompt: "搜索模型", query: $query)
                        .padding(.top, 16).padding(.bottom, 18)
                    if let provider {
                        WorkspaceCaption(title: provider.name).padding(.bottom, 4)
                        Text(provider.api == "codex"
                             ? (signedIn ? "ChatGPT 订阅 · 已登录" : "ChatGPT 订阅 · 未登录")
                             : (URL(string: provider.base)?.host ?? provider.base))
                            .font(WorkspaceDesign.text(12))
                            .foregroundStyle(WorkspaceDesign.muted).padding(.bottom, 12)
                    }
                    if loading { ProgressView("读取模型").frame(maxWidth: .infinity).padding(22) }
                    if let error {
                        Text(error).font(.footnote).foregroundStyle(WorkspaceDesign.red).padding(.vertical, 10)
                        Button("重试") { Task { await load() } }.disabled(loading)
                    }
                    if !note.isEmpty {
                        Text(note).font(WorkspaceDesign.text(12))
                            .foregroundStyle(WorkspaceDesign.muted).padding(.bottom, 8)
                    }
                    let matching = options.filter { query.isEmpty || $0.localizedCaseInsensitiveContains(query) }
                    ForEach(matching, id: \.self) { option in
                        Button { select(option) } label: {
                            HStack {
                                VStack(alignment: .leading, spacing: 5) {
                                    Text(option).font(WorkspaceDesign.text(16, weight: .semibold))
                                    Text(option == selected ? "Selected" : "Available")
                                        .font(WorkspaceDesign.text(12)).foregroundStyle(WorkspaceDesign.muted)
                                }
                                Spacer()
                                if option == selected { WorkspaceIcon(name: "Check", size: 17) }
                            }.padding(13).frame(minHeight: 63)
                                .background(option == selected ? WorkspaceDesign.selected : .clear,
                                            in: RoundedRectangle(cornerRadius: 11))
                        }.buttonStyle(.plain)
                            .accessibilityIdentifier("local-model-\(option)")
                        WorkspaceRule().padding(.vertical, 3)
                    }
                    if matching.isEmpty && !loading && error == nil {
                        Text(provider == nil ? "还没有模型服务" : query.isEmpty ? "没有可用模型" : "没有匹配的模型")
                            .foregroundStyle(WorkspaceDesign.muted)
                    }
                    if provider?.api == "codex" && !signedIn && !loading {
                        Button("登录 ChatGPT") { showCodexLogin = true }
                            .buttonStyle(WorkspaceActionStyle(prominent: true))
                            .padding(.top, 16)
                    }
                    if provider == nil && !loading {
                        Button("添加模型服务") { showSettings = true }
                            .buttonStyle(WorkspaceActionStyle(prominent: true))
                            .padding(.top, 16)
                    }
                    WorkspaceCaption(title: "模型服务").padding(.top, 35).padding(.bottom, 12)
                    Button { showSettings = true } label: {
                        HStack(spacing: 10) {
                            WorkspaceIcon(name: "Settings")
                            VStack(alignment: .leading, spacing: 5) {
                                Text("管理模型服务")
                                Text("添加、切换或编辑本机模型服务")
                                    .font(WorkspaceDesign.text(12)).foregroundStyle(WorkspaceDesign.muted)
                            }
                            Spacer()
                            WorkspaceIcon(name: "Right", size: 15)
                        }.padding(13)
                    }.buttonStyle(WorkspaceActionStyle())
                }.padding(.horizontal, 24)
            }
        }
        .background(WorkspaceDesign.paper.ignoresSafeArea())
        .foregroundStyle(WorkspaceDesign.ink)
        .task { await load() }
        .sheet(isPresented: $showSettings, onDismiss: { Task { await load() } }) {
            LocalAgentSettingsView()
                .defaultAppStorage(defaults)
                .environment(\.localDefaults, defaults)
        }
        .sheet(isPresented: $showCodexLogin, onDismiss: { Task { await load() } }) {
            LocalCodexLoginView()
                .defaultAppStorage(defaults)
                .environment(\.localDefaults, defaults)
        }
    }

    private func load() async {
        loading = true
        error = nil
        note = ""
        defer { loading = false }
        let registry = LocalProviderStore.load(defaults)
        guard let provider = registry.activeProvider else {
            self.provider = nil
            fetched = []
            return
        }
        self.provider = provider
        if !provider.models.contains(selected), let first = provider.models.first {
            selected = first
        }
        if provider.api == "codex" {
            signedIn = CodexAuth.isSignedIn()
            guard signedIn else {
                note = "登录 ChatGPT 后可读取模型。"
                return
            }
            do {
                fetched = try await LocalCodexCatalog.fetch()
            } catch {
                if provider.models.isEmpty {
                    self.error = error.localizedDescription
                } else {
                    note = "在线模型列表不可用，显示设置中保存的模型。"
                }
            }
            return
        }
        signedIn = true
        let key = LocalProvider.storedKey(provider: provider) ?? ""
        do {
            fetched = try await LocalModelCatalog.fetch(base: provider.base, key: key, format: provider.format)
        } catch {
            if provider.models.isEmpty {
                self.error = error.localizedDescription
            } else {
                note = "在线模型列表不可用，显示设置中保存的模型。"
            }
        }
    }

    private func select(_ option: String) {
        selected = option
        if let provider {
            var registry = LocalProviderStore.load(defaults)
            if let index = registry.providers.firstIndex(where: { $0.id == provider.id }),
               !registry.providers[index].models.contains(option) {
                registry.providers[index].models.append(option)
                try? LocalProviderStore.save(registry, defaults)
            }
        }
        dismiss()
    }
}
